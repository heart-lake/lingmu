import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import test from "node:test";
import vm from "node:vm";

const mainSource = await readFile(new URL("../src/main.js", import.meta.url), "utf8");
const signalingSource = await readFile(new URL("../src/signaling.js", import.meta.url), "utf8");

class Events {
  listeners = new Map();
  addEventListener(type, listener) {
    if (!this.listeners.has(type))
      this.listeners.set(type, new Set());
    this.listeners.get(type).add(listener);
  }
  removeEventListener(type, listener) {
    this.listeners.get(type)?.delete(listener);
  }
  emit(type, event = {}) {
    return Promise.all([...this.listeners.get(type) || []].map((listener) => listener(event)));
  }
}

async function page() {
  const elements = new Map();
  const peers = [];
  const sockets = [];
  const window = new Events();
  const element = (id) => {
    if (!elements.has(id)) {
      const node = new Events();
      Object.assign(node, { disabled: true, textContent: "", srcObject: null, pause() {} });
      elements.set(id, node);
    }
    return elements.get(id);
  };

  class Socket extends Events {
    static OPEN = 1;
    readyState = 0;
    sent = [];
    constructor() {
      super();
      sockets.push(this);
    }
    send(text) { this.sent.push(JSON.parse(text)); }
    async open() {
      this.readyState = Socket.OPEN;
      await this.emit("open");
    }
    message(value) { return this.emit("message", { data: JSON.stringify(value) }); }
    close() {
      this.readyState = 3;
      return this.emit("close");
    }
  }

  class Peer extends Events {
    connectionState = "new";
    iceGatheringState = "new";
    constructor() {
      super();
      peers.push(this);
    }
    async setRemoteDescription(description) {
      this.remoteDescription = description;
      if (description.sdp === "broken")
        throw new Error("invalid SDP");
    }
    async createAnswer() {
      return { type: "answer", sdp: "answer:" + this.remoteDescription.sdp };
    }
    async setLocalDescription(description) {
      this.localDescription = description;
      this.iceGatheringState = this.remoteDescription.sdp.startsWith("gather-") ? "gathering" : "complete";
    }
    async state(value) {
      this.connectionState = value;
      this.onconnectionstatechange?.();
      await this.emit("connectionstatechange");
    }
    async completeIce() {
      this.iceGatheringState = "complete";
      await this.emit("icegatheringstatechange");
    }
    close() { this.connectionState = "closed"; }
  }

  const context = vm.createContext({
    document: { getElementById: element }, window,
    location: { protocol: "http:", host: "localhost" },
    WebSocket: Socket, RTCPeerConnection: Peer,
    setTimeout, clearTimeout, setInterval, clearInterval
  });
  const signaling = new vm.SourceTextModule(signalingSource, { context });
  const main = new vm.SourceTextModule(mainSource, { context });
  await main.link(() => signaling);
  await main.evaluate();
  const socket = sockets[0];
  await socket.open();
  assert.deepEqual(socket.sent, [{ type: "register", role: "browser" }]);
  await socket.message({ type: "registered", role: "browser" });
  return {
    socket, peers, element, window,
    request: (role) => element(role === "video" ? "start-preview" : "connect-tracker").emit("click"),
    offer: (role, sdp = role) => socket.message({
      type: "signal", src: role, dest: "browser", payload: { type: "offer", sdp }
    })
  };
}

test("two manual requests negotiate independently and tracker only reports channel readiness", async () => {
  const app = await page();
  assert.equal(app.element("start-preview").disabled, false);
  assert.equal(app.element("connect-tracker").disabled, false);
  assert.equal(app.socket.sent.length, 1);
  await app.request("video");
  await app.request("tracker");
  await app.request("video");
  await app.request("tracker");
  assert.deepEqual(app.socket.sent.slice(1).map((message) => message.dest), ["video", "tracker"]);
  await Promise.all([app.offer("video"), app.offer("tracker")]);
  const answers = app.socket.sent.filter((message) => message.payload?.type === "answer");
  assert.deepEqual(answers.map((message) => [message.dest, message.payload.sdp]),
    [["video", "answer:video"], ["tracker", "answer:tracker"]]);
  await app.peers[0].state("connected");
  await app.peers[1].state("connected");
  const channel = { label: "control", readyState: "connecting", close() { this.readyState = "closed"; } };
  app.peers[1].ondatachannel({ channel });
  assert.equal(app.element("control-state").textContent, "connecting");
  channel.readyState = "open";
  channel.onopen();
  assert.equal(app.element("control-state").textContent, "open");
  assert.equal(channel.onmessage, undefined);
  await app.socket.close();
  assert.equal(channel.readyState, "closed");
  assert.ok(app.peers.every((peer) => peer.connectionState === "closed"));
});

test("tracker negotiation errors keep a connected video", async () => {
  const app = await page();
  await app.request("video");
  await app.offer("video");
  await app.peers[0].state("connected");
  await app.request("tracker");
  await app.offer("tracker", "broken");
  assert.equal(app.peers[0].connectionState, "connected");
  assert.equal(app.peers[1].connectionState, "closed");
  assert.equal(app.element("tracker-connection-state").textContent, "failed");
  await app.socket.close();
});

test("unattributed server errors stop pending tracker and reject its late offer", async () => {
  const app = await page();
  await app.request("video");
  await app.offer("video");
  await app.peers[0].state("connected");
  await app.request("tracker");
  await app.socket.message({ type: "error", message: "目标未连接：tracker" });
  assert.equal(app.peers[0].connectionState, "connected");
  assert.equal(app.element("tracker-connection-state").textContent, "failed");
  await app.offer("tracker");
  assert.equal(app.peers.length, 1);
  await app.socket.close();
});

test("cancelling video ICE does not cancel tracker ICE or send a stale answer", async () => {
  const app = await page();
  await app.request("video");
  await app.request("tracker");
  const videoOffer = app.offer("video", "gather-video");
  const trackerOffer = app.offer("tracker", "gather-tracker");
  // Let both offer handlers reach their independent ICE waits.
  await new Promise((resolve) => setImmediate(resolve));
  assert.ok(app.peers.every((peer) => peer.iceGatheringState === "gathering"));
  await app.peers[0].state("failed");
  await app.peers[1].completeIce();
  await Promise.all([videoOffer, trackerOffer]);
  const answers = app.socket.sent.filter((message) => message.payload?.type === "answer");
  assert.deepEqual(answers.map((message) => message.dest), ["tracker"]);
  await app.window.emit("pagehide");
  assert.ok(app.peers.every((peer) => peer.connectionState === "closed"));
});
