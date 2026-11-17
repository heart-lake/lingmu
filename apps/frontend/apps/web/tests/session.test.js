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
  target.document = {
    visibilityState: "visible",
    addEventListener: target.addEventListener,
    removeEventListener: target.removeEventListener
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
    label, readyState: "open", bufferedAmount: 0, sent: [], sendFailed: false,
    send(text) {
      if (this.sendFailed)
        throw new Error("closed during send");
      this.sent.push(typeof text === "string" ? JSON.parse(text) : text);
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

test("video alone owns time_sync and a startup interruption closes it without restarting", async t => {
  const { session, connect, target } = fixture(t);
  const { pc } = await connect("video");
  assert.equal(typeof pc.ontrack, "function");
  const sync = channel("time_sync");
  pc.ondatachannel({ channel: sync });
  assert.equal(sync.binaryType, "arraybuffer");
  assert.equal(session.clockSync.state.connected, true);
  assert.equal(sync.sent[0].byteLength, 8);
  assert.equal(session.controlPanel.state.connected, false);
  for (const label of ["time_sync", "control", "unexpected"]) {
    const rejected = channel(label);
    pc.ondatachannel({ channel: rejected });
    assert.equal(rejected.readyState, "closed");
  }

  const controller = await connect("controller");
  controller.pc.connectionState = "failed";
  controller.pc.onconnectionstatechange();
  assert.equal(session.clockSync.state.connected, true);

  const staleMessage = sync.onmessage;
  const staleOpen = sync.onopen;
  const staleStateChange = pc.onconnectionstatechange;
  pc.connectionState = "disconnected";
  pc.onconnectionstatechange();
  assert.equal(pc.connectionState, "closed");
  assert.equal(session.state.video.status, "failed");
  assert.equal(session.clockSync.state.phase, "failed");
  assert.equal(session.clockSync.toEdgeTime(performance.now()), null);
  target.document.visibilityState = "hidden";
  target.emit("visibilitychange");
  pc.connectionState = "connected";
  staleStateChange();
  assert.equal(sync.sent.length, 1);
  target.document.visibilityState = "visible";
  target.emit("visibilitychange");
  assert.equal(sync.onmessage, null);
  assert.equal(sync.readyState, "closed");
  assert.equal(session.clockSync.state.connected, false);
  staleOpen();
  staleMessage({ data: new ArrayBuffer(24) });
  assert.equal(session.clockSync.state.valid, false);
  assert.equal(sync.sent.length, 1);
});

function startupClock(t) {
  const origin = 1700000000000;
  t.mock.timers.enable({ apis: ["setTimeout", "setInterval", "Date"], now: origin });
  t.mock.method(performance, "now", () => Date.now() - origin + 1000);
}

function answerStartupSamples(t, sync) {
  for (let i = 0; i < 20; ++i) {
    const request = sync.sent.at(-1);
    assert.equal(new DataView(request).getUint8(1), 1);
    const t2 = performance.now() + 5005;
    t.mock.timers.tick(10);
    const response = new ArrayBuffer(24);
    new Uint8Array(response).set(new Uint8Array(request));
    const view = new DataView(response);
    view.setUint8(1, 2);
    view.setBigUint64(8, BigInt(t2 * 1000));
    view.setBigUint64(16, BigInt(t2 * 1000));
    sync.onmessage({ data: response });
    t.mock.timers.tick(40);
  }
  assert.equal(sync.sent.length, 21);
  assert.equal(new DataView(sync.sent.at(-1)).getUint8(1), 3);
}

test("successful startup preserves its offset and sends nothing after visibility or transport recovery", async t => {
  startupClock(t);
  const { session, connect, target } = fixture(t);
  const { pc } = await connect("video");
  const sync = channel("time_sync");
  pc.ondatachannel({ channel: sync });
  answerStartupSamples(t, sync);
  assert.equal(session.clockSync.state.phase, "confirming");
  assert.equal(session.clockSync.state.valid, false);
  const ack = sync.sent.at(-1).slice(0);
  new DataView(ack).setUint8(1, 4);
  sync.onmessage({ data: ack });
  assert.equal(session.clockSync.state.phase, "complete");
  assert.equal(session.clockSync.state.offsetMs, 5000);
  target.document.visibilityState = "hidden";
  target.emit("visibilitychange");
  pc.connectionState = "disconnected";
  pc.onconnectionstatechange();
  t.mock.timers.tick(120000);
  pc.connectionState = "connected";
  pc.onconnectionstatechange();
  target.document.visibilityState = "visible";
  target.emit("visibilitychange");
  t.mock.timers.tick(120000);
  assert.equal(session.clockSync.toEdgeTime(performance.now()), performance.now() + 5000);
  assert.equal(sync.sent.length, 21);
  assert.equal(pc.connectionState, "connected");
});

test("missing startup acknowledgement closes the video connection and ignores a late acknowledgement", async t => {
  startupClock(t);
  const { session, connect } = fixture(t);
  const { pc } = await connect("video");
  const sync = channel("time_sync");
  pc.ondatachannel({ channel: sync });
  answerStartupSamples(t, sync);
  const lateMessage = sync.onmessage;
  const ack = sync.sent.at(-1).slice(0);
  new DataView(ack).setUint8(1, 4);
  for (let i = 0; i < 10; ++i)
    t.mock.timers.tick(200);
  assert.equal(session.clockSync.state.phase, "failed");
  assert.match(session.clockSync.state.status, /确认超时/);
  assert.equal(pc.connectionState, "closed");
  assert.equal(session.state.video.status, "failed");
  assert.equal(sync.sent.length, 30);
  lateMessage({ data: ack });
  t.mock.timers.tick(120000);
  assert.equal(session.clockSync.state.valid, false);
  assert.equal(sync.sent.length, 30);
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

function videoAnchor(captureUs, start = 0xffffff00) {
  const message = new ArrayBuffer(24);
  const view = new DataView(message);
  view.setUint8(0, 1);
  view.setUint8(1, 1);
  view.setUint32(4, 1);
  view.setBigUint64(8, BigInt(captureUs));
  view.setUint32(16, start);
  view.setUint32(20, 90000);
  return message;
}

test("video timing received before the track maps displayed RTP and survives temporary interruptions", async t => {
  startupClock(t);
  const { session, connect, frames, video, target } = fixture(t);
  const { pc } = await connect("video");
  const sync = channel("time_sync");
  pc.ondatachannel({ channel: sync });
  answerStartupSamples(t, sync);
  const ack = sync.sent.at(-1).slice(0);
  new DataView(ack).setUint8(1, 4);
  sync.onmessage({ data: ack });

  const timing = channel("video_timing");
  pc.ondatachannel({ channel: timing });
  assert.equal(timing.binaryType, "arraybuffer");
  const anchor = videoAnchor((performance.now() + 5000 - 100) * 1000);
  timing.onmessage({ data: anchor });
  const duplicate = channel("video_timing");
  pc.ondatachannel({ channel: duplicate });
  assert.equal(duplicate.readyState, "closed");
  const track = { kind: "video" };
  pc.ontrack({ track, streams: [{}] });
  assert.equal(session.videoLatency.state.anchorReady, true);

  function frame(deltaTicks) {
    const [id, callback] = frames.entries().next().value;
    frames.delete(id);
    callback(performance.now(), {
      presentedFrames: 2, rtpTimestamp: (0xffffff00 + deltaTicks) >>> 0,
      expectedDisplayTime: performance.now() + 10
    });
  }

  frame(4500);
  assert.equal(session.videoLatency.state.latestMs, 60);
  assert.equal(session.videoLatency.state.points[0].value, 60);
  timing.readyState = "closed";
  timing.onclose();
  assert.equal(session.videoLatency.state.anchorReady, true);
  assert.equal(session.videoLatency.state.latestMs, 60);

  video.paused = true;
  video.onpause();
  assert.equal(session.videoLatency.state.latestMs, null);
  assert.ok(session.videoLatency.state.points.some(point => point.value === null));
  frame(4500);
  assert.equal(session.videoLatency.state.latestMs, null);
  video.paused = false;
  target.document.visibilityState = "hidden";
  target.emit("visibilitychange");
  frame(4500);
  assert.equal(session.videoLatency.state.latestMs, null);
  target.document.visibilityState = "visible";
  target.emit("visibilitychange");
  pc.connectionState = "disconnected";
  pc.onconnectionstatechange();
  assert.equal(session.videoLatency.state.latestMs, null);
  t.mock.timers.tick(100);
  pc.connectionState = "connected";
  pc.onconnectionstatechange();
  frame(13500);
  assert.equal(session.videoLatency.state.latestMs, 60);
  assert.equal(sync.sent.length, 21);

  t.mock.timers.tick(1250);
  assert.equal(session.videoLatency.state.latestMs, null);
  track.onended();
  t.mock.timers.tick(31000);
  assert.equal(session.videoLatency.state.points.length, 0);
  const staleMessage = timing.onmessage;
  session.dispose();
  assert.equal(timing.onmessage, null);
  assert.equal(timing.readyState, "closed");
  assert.equal(session.videoLatency.state.points.length, 0);
  assert.equal(session.videoLatency.state.anchorReady, false);
  staleMessage({ data: anchor });
  assert.equal(session.videoLatency.state.anchorReady, false);
});

test("a browser without frame callbacks keeps preview and reports latency unavailable", async t => {
  const { session, connect, video } = fixture(t);
  video.requestVideoFrameCallback = undefined;
  video.getVideoPlaybackQuality = () => ({ totalVideoFrames: 10 });
  const { pc } = await connect("video");
  const stream = {};
  pc.ontrack({ track: { kind: "video" }, streams: [stream] });
  assert.equal(video.srcObject, stream);
  assert.equal(session.videoLatency.state.latestMs, null);
  assert.match(session.videoLatency.state.status, /不支持/);
  const timing = channel("video_timing");
  pc.ondatachannel({ channel: timing });
  timing.onmessage({ data: videoAnchor(1000000) });
  assert.match(session.videoLatency.state.status, /不支持/);
});

test("a different video source cannot reuse the fixed timeline of the same connection", async t => {
  const { session, connect, video } = fixture(t);
  const { pc } = await connect("video");
  const timing = channel("video_timing");
  pc.ondatachannel({ channel: timing });
  timing.onmessage({ data: videoAnchor(1000000) });
  const track = { kind: "video" };
  pc.ontrack({ track, streams: [{}] });
  track.onended();
  pc.ontrack({ track: { kind: "video" }, streams: [{}] });
  assert.equal(pc.connectionState, "closed");
  assert.equal(video.srcObject, null);
  assert.equal(session.videoLatency.state.anchorReady, false);
  assert.match(session.state.videoState, /视频源已变化/);
});
