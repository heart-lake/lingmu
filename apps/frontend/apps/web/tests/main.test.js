import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import test from "node:test";

class Element {
  value = "";
  textContent = "";
  listeners = new Map();
  classList = { toggle() {} };

  get valueAsNumber() {
    return this.value === "" ? NaN : Number(this.value);
  }

  addEventListener(type, listener) {
    this.listeners.set(type, listener);
  }

  emit(type) {
    return this.listeners.get(type)?.();
  }

  setCustomValidity() {}
  reportValidity() {}
  pause() {}

  getContext() {
    return { clearRect() {} };
  }
}

class Socket {
  static OPEN = 1;
  static CONNECTING = 0;
  static instances = [];
  readyState = 1;

  constructor() {
    Socket.instances.push(this);
  }

  send() {}
  close() {}
}

class PeerConnection {
  static instances = [];
  connectionState = "connected";
  iceGatheringState = "complete";
  localDescription = { type: "answer", sdp: "test answer" };

  constructor() {
    PeerConnection.instances.push(this);
  }

  async setRemoteDescription() {}
  async createAnswer() {}
  async setLocalDescription() {}
  addEventListener() {}
  removeEventListener() {}
  close() {}
}

test("main reads on channel open, routes ACKs and invalidates state on errors and close", async () => {
  const previous = Object.fromEntries(["document", "window", "location", "WebSocket", "RTCPeerConnection"]
    .map(name => [name, globalThis[name]]));
  const html = readFileSync(new URL("../index.html", import.meta.url), "utf8");
  const elements = new Map([...html.matchAll(/\bid="([^"]+)"/g)]
    .map(match => [match[1], new Element()]));
  const listeners = new Map();
  globalThis.document = { getElementById: id => elements.get(id) };
  globalThis.window = {
    addEventListener: (type, listener) => listeners.set(type, listener)
  };
  globalThis.location = { protocol: "http:", hostname: "localhost" };
  globalThis.WebSocket = Socket;
  globalThis.RTCPeerConnection = PeerConnection;

  const sent = [];
  const channel = {
    label: "control", readyState: "open", sendFailed: false,
    send(text) {
      if (this.sendFailed)
        throw new Error("closed during send");
      sent.push(JSON.parse(text));
    },
    close() {
      this.readyState = "closed";
    }
  };

  try {
    await import("../src/main.js");
    elements.get("connect-controller").emit("click");
    const socket = Socket.instances[0];
    socket.onopen();
    await socket.onmessage({ data: JSON.stringify({ type: "offer", sdp: "test offer" }) });
    const pc = PeerConnection.instances[0];
    pc.ondatachannel({ channel });
    assert.equal(sent.length, 1);
    assert.equal(sent[0].type, "get_parameters");
    const reply = {
      type: "parameters", protocol_version: 1, request_id: sent[0].request_id,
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
    channel.onmessage({ data: JSON.stringify(reply) });
    assert.equal(elements.get("parameter-version").textContent, "4");
    assert.equal(elements.get("apply-parameters").disabled, false);

    channel.sendFailed = true;
    elements.get("apply-parameters").emit("click");
    assert.match(elements.get("tuning-status").textContent, /发送失败/);
    assert.equal(elements.get("apply-parameters").disabled, true);
    channel.sendFailed = false;
    elements.get("read-parameters").emit("click");
    reply.request_id = sent.at(-1).request_id;
    channel.onmessage({ data: JSON.stringify(reply) });

    channel.onerror();
    assert.equal(elements.get("parameter-version").textContent, "未确认");
    assert.equal(elements.get("read-parameters").disabled, true);
    channel.onmessage({ data: JSON.stringify(reply) });
    assert.equal(elements.get("parameter-version").textContent, "未确认");

    channel.onopen();
    assert.equal(sent.at(-1).type, "get_parameters");
    reply.request_id = sent.at(-1).request_id;
    channel.onmessage({ data: JSON.stringify(reply) });
    channel.readyState = "closed";
    channel.onclose();
    assert.equal(elements.get("parameter-version").textContent, "未确认");
    assert.equal(elements.get("pan-kp").value, "");

    const staleMessage = channel.onmessage;
    listeners.get("pagehide")();
    assert.equal(channel.onmessage, null);
    staleMessage({ data: JSON.stringify(reply) });
    assert.equal(elements.get("parameter-version").textContent, "未确认");
  } finally {
    listeners.get("pagehide")?.();
    Object.assign(globalThis, previous);
  }
});
