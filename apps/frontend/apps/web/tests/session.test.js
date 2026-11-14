import assert from "node:assert/strict";
import test from "node:test";
import { createConsoleSession } from "../src/session.js";

function fixture(t, { remoteDescription, iceState = "complete" } = {}) {
  const sockets = [];
  const peers = [];
  class Socket {
    static OPEN = 1;
    static CONNECTING = 0;
    readyState = 0;
    sent = [];

    constructor(url) {
      this.url = url;
      sockets.push(this);
    }

    open() {
      this.readyState = 1;
      this.onopen();
    }

    send(text) {
      assert.equal(this.readyState, 1);
      this.sent.push(JSON.parse(text));
    }

    close() {
      this.readyState = 3;
    }
  }

  class PeerConnection extends EventTarget {
    connectionState = "connected";
    iceGatheringState = iceState;
    localDescription = { type: "answer", sdp: "test answer" };

    constructor() {
      super();
      peers.push(this);
    }

    async setRemoteDescription() {
      await remoteDescription?.();
    }

    async createAnswer() {
      return this.localDescription;
    }

    async setLocalDescription() {}

    close() {
      this.connectionState = "closed";
    }
  }

  const originals = Object.fromEntries(["location", "WebSocket", "RTCPeerConnection"]
    .map(name => [name, Object.getOwnPropertyDescriptor(globalThis, name)]));
  Object.assign(globalThis, {
    location: { protocol: "http:", hostname: "board.test" },
    WebSocket: Socket,
    RTCPeerConnection: PeerConnection
  });
  t.after(() => {
    for (const [name, descriptor] of Object.entries(originals)) {
      if (descriptor)
        Object.defineProperty(globalThis, name, descriptor);
      else
        delete globalThis[name];
    }
  });

  const listeners = new Map();
  const target = {
    addEventListener(type, listener) {
      if (!listeners.has(type))
        listeners.set(type, new Set());
      listeners.get(type).add(listener);
    },
    removeEventListener(type, listener) {
      listeners.get(type)?.delete(listener);
    },
    emit(type, event = {}) {
      for (const listener of listeners.get(type) || [])
        listener(event);
    }
  };
  const frames = new Map();
  let frameSequence = 0;
  const video = {
    videoWidth: 640, videoHeight: 480, srcObject: null,
    pause() {},
    async play() {},
    requestVideoFrameCallback(callback) {
      frames.set(++frameSequence, callback);
      return frameSequence;
    },
    cancelVideoFrameCallback(id) {
      frames.delete(id);
    }
  };
  const rectangles = [];
  const canvas = {
    width: 640, height: 480,
    getContext: () => ({
      clearRect() {},
      strokeRect: (...args) => rectangles.push(args),
      fillText() {}
    })
  };
  const session = createConsoleSession();
  session.mount(video, canvas, target);
  t.after(() => session.dispose());

  async function connect(role) {
    session.connect(role);
    const socket = sockets.at(-1);
    socket.open();
    await socket.onmessage({ data: JSON.stringify({ type: "offer", sdp: "test offer" }) });
    return { socket, pc: peers.at(-1) };
  }

  return { session, sockets, peers, target, listeners, video, frames, rectangles, connect };
}

function channel(label = "control") {
  return {
    label, readyState: "open", sent: [], sendFailed: false,
    send(text) {
      if (this.sendFailed)
        throw new Error("closed during send");
      this.sent.push(JSON.parse(text));
    },
    close() {
      this.readyState = "closed";
    },
    receive(message) {
      this.onmessage({ data: JSON.stringify(message) });
    }
  };
}

function snapshot(request) {
  return {
    type: "parameters", protocol_version: 1, request_id: request.request_id,
    ok: true, version: 4,
    parameters: {
      pan: { kp: 0.1, deadzone_pixels: 5, max_speed_deg_s: 20 },
      tilt: { kp: -0.2, deadzone_pixels: 6, max_speed_deg_s: 25 }
    },
    limits: {
      kp: { min: -100, max: 100 }, deadzone_pixels: { min: 0, max: 4096 },
      max_speed_deg_s: { min: 0, max: 87.89 }
    }
  };
}

test("control channel routes state, detection and ACKs, and invalidates parameters on failure", async t => {
  const { session, rectangles, connect, target } = fixture(t);
  const { pc } = await connect("controller");
  const control = channel();
  pc.ondatachannel({ channel: control });
  assert.equal(control.sent.length, 1);
  assert.equal(control.sent[0].type, "get_parameters");
  control.receive(snapshot(control.sent[0]));
  assert.equal(session.tuningPanel.state.confirmed.version, 4);
  assert.equal(session.tuningPanel.state.applyDisabled, false);

  control.receive({ type: "status", mode: "MANUAL", gimbal_ready: true });
  assert.equal(session.controlPanel.state.mode, "MANUAL");
  assert.equal(session.controlPanel.state.padEnabled, true);
  control.receive({ type: "detection", image_width: 640, image_height: 480,
    boxes: [{ left: 10, top: 20, right: 50, bottom: 80, score: 0.9 }] });
  assert.deepEqual(rectangles, [[10, 20, 40, 60]]);

  control.sendFailed = true;
  session.tuningPanel.submitParameters();
  assert.match(session.tuningPanel.state.status, /发送失败/);
  assert.equal(session.tuningPanel.state.applyDisabled, true);
  control.sendFailed = false;
  session.tuningPanel.requestParameters();
  control.receive(snapshot(control.sent.at(-1)));
  control.onerror();
  assert.equal(session.tuningPanel.state.confirmed, null);
  assert.equal(session.controlPanel.state.connected, false);
  control.receive(snapshot(control.sent.at(-1)));
  assert.equal(session.tuningPanel.state.confirmed, null);

  control.onopen();
  control.receive(snapshot(control.sent.at(-1)));
  control.readyState = "closed";
  control.onclose();
  assert.equal(session.tuningPanel.state.confirmed, null);
  assert.equal(session.tuningPanel.state.draft.pan.kp, "");
  const staleMessage = control.onmessage;
  target.emit("pagehide");
  assert.equal(control.onmessage, null);
  staleMessage({ data: JSON.stringify(snapshot(control.sent.at(-1))) });
  assert.equal(session.tuningPanel.state.confirmed, null);
});

test("video and controller negotiate separately, reject duplicate channels, and dispose all resources", async t => {
  const { session, sockets, connect, video, frames, listeners } = fixture(t);
  const preview = await connect("video");
  const controller = await connect("controller");
  assert.deepEqual(sockets.map(socket => socket.url), ["ws://board.test:8081", "ws://board.test:8082"]);
  session.connect("controller");
  assert.equal(sockets.length, 2);
  assert.deepEqual(preview.socket.sent, [{ type: "request" }, { type: "answer", sdp: "test answer" }]);
  await preview.socket.onmessage({ data: JSON.stringify({ type: "offer", sdp: "duplicate" }) });
  assert.equal(preview.socket.sent.length, 2);

  const control = channel();
  controller.pc.ondatachannel({ channel: control });
  const duplicate = channel();
  const unexpected = channel("unexpected");
  controller.pc.ondatachannel({ channel: duplicate });
  controller.pc.ondatachannel({ channel: unexpected });
  assert.equal(duplicate.readyState, "closed");
  assert.equal(unexpected.readyState, "closed");

  const stream = {};
  const track = { kind: "video" };
  preview.pc.ontrack({ track, streams: [stream] });
  assert.equal(video.srcObject, stream);
  video.onplaying();
  assert.equal(session.state.videoState, "正在播放");
  const [id, callback] = frames.entries().next().value;
  frames.delete(id);
  callback(1000, { presentedFrames: 1 });
  assert.match(session.state.videoStats, /640×480.*1 帧/);

  controller.pc.connectionState = "failed";
  controller.pc.onconnectionstatechange();
  assert.equal(preview.pc.connectionState, "connected");
  assert.equal(video.srcObject, stream);
  session.dispose();
  session.dispose();
  assert.equal(preview.pc.connectionState, "closed");
  assert.equal(video.srcObject, null);
  assert.equal(track.onended, null);
  assert.equal(frames.size, 0);
  assert.ok([...listeners.values()].every(set => set.size === 0));
  assert.ok(sockets.every(socket => socket.readyState === 3));
  session.connect("video");
  assert.equal(sockets.length, 2);
});

test("disposing during asynchronous negotiation never sends an answer or revives state", async t => {
  let resolveRemote;
  const remote = new Promise(resolve => { resolveRemote = resolve; });
  const { session, sockets } = fixture(t, { remoteDescription: () => remote });
  session.connect("controller");
  const socket = sockets[0];
  socket.open();
  const pending = socket.onmessage({ data: JSON.stringify({ type: "offer", sdp: "test offer" }) });
  session.dispose();
  const output = session.state.output;
  resolveRemote();
  await pending;
  assert.deepEqual(socket.sent, [{ type: "request" }]);
  assert.equal(session.state.controller.status, "closed");
  assert.equal(session.state.output, output);
});

test("disposing cancels pending ICE gathering without waiting for its timeout", async t => {
  const { session, sockets } = fixture(t, { iceState: "gathering" });
  session.connect("video");
  const socket = sockets[0];
  socket.open();
  const pending = socket.onmessage({ data: JSON.stringify({ type: "offer", sdp: "test offer" }) });
  await new Promise(resolve => setImmediate(resolve));
  session.dispose();
  await pending;
  assert.deepEqual(socket.sent, [{ type: "request" }]);
  assert.equal(session.state.video.status, "closed");
});
