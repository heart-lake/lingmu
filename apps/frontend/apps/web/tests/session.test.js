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
  const session = createConsoleSession();
  session.mount(video, target);
  t.after(() => session.dispose());

  async function connect() {
    session.connect();
    const socket = sockets.at(-1);
    socket.open();
    await socket.onmessage({ data: JSON.stringify({ type: "offer", sdp: "test offer" }) });
    return { socket, pc: peers.at(-1) };
  }

  return { session, sockets, peers, target, listeners, video, frames, connect };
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

function videoAnchor(captureUs, start = 0xffffff00) {
  const message = new ArrayBuffer(24);
  const view = new DataView(message);
  view.setUint8(0, 1);
  view.setUint8(1, 5);
  view.setUint32(4, 1);
  view.setBigUint64(8, BigInt(captureUs));
  view.setUint32(16, start);
  view.setUint32(20, 90000);
  return message;
}

test("one socket and one peer negotiate video and all three data channels", async t => {
  const { session, sockets, peers, connect, video, frames, listeners } = fixture(t);
  const { socket, pc } = await connect();
  session.connect();
  assert.equal(sockets.length, 1);
  assert.equal(peers.length, 1);
  assert.equal(socket.url, "ws://board.test:8081");
  assert.deepEqual(socket.sent, [{ type: "request" }, { type: "answer", sdp: "test answer" }]);
  await socket.onmessage({ data: JSON.stringify({ type: "offer", sdp: "duplicate" }) });
  assert.equal(peers.length, 1);
  const control = channel();
  pc.ondatachannel({ channel: control });
  assert.equal(control.sent.length, 0);
  assert.equal(session.controlPanel.state.connected, true);
  assert.equal(session.tuningPanel.state.applyDisabled, false);
  assert.equal(session.controlPanel.state.padEnabled, false);
  session.controlPanel.requestMode("manual");
  assert.equal(session.controlPanel.state.padEnabled, true);
  assert.deepEqual(control.sent, [{ type: "mode", mode: "manual" }]);
  assert.equal(control.onmessage, undefined);

  const sync = channel("time_sync");
  pc.ondatachannel({ channel: sync });
  assert.equal(sync.binaryType, "arraybuffer");
  assert.equal(sync.sent[0].byteLength, 8);
  const monitor = channel("性能监控");
  pc.ondatachannel({ channel: monitor });
  assert.equal(session.performanceMonitor.state.connected, true);
  assert.equal(monitor.sent.length, 0);
  for (const label of ["control", "time_sync", "性能监控", "video_timing", "performance_monitor", "unexpected"]) {
    const rejected = channel(label);
    pc.ondatachannel({ channel: rejected });
    assert.equal(rejected.readyState, "closed");
  }
  const stream = {};
  const track = { kind: "video" };
  pc.ontrack({ track, streams: [stream] });
  assert.equal(video.srcObject, stream);
  video.onplaying();
  assert.equal(session.state.videoState, "正在播放");
  assert.equal(frames.size, 1);
  session.dispose();
  session.dispose();
  assert.equal(pc.connectionState, "closed");
  assert.equal(video.srcObject, null);
  assert.equal(track.onended, null);
  assert.equal(frames.size, 0);
  assert.ok([...listeners.values()].every(set => set.size === 0));
  assert.equal(socket.readyState, 3);
  assert.equal(control.readyState, "closed");
  assert.equal(sync.readyState, "closed");
  assert.equal(monitor.readyState, "closed");
  assert.equal(monitor.onmessage, null);
  session.connect();
  assert.equal(sockets.length, 1);
});

test("control send failure never enables manual input and channel error closes the shared connection", async t => {
  const { session, connect } = fixture(t);
  const { pc } = await connect();
  const control = channel();
  pc.ondatachannel({ channel: control });
  control.sendFailed = true;
  session.controlPanel.requestMode("manual");
  assert.equal(session.controlPanel.state.mode, "");
  assert.match(session.controlPanel.state.status, /发送失败/);
  control.onerror();
  assert.equal(pc.connectionState, "closed");
  assert.equal(session.controlPanel.state.connected, false);
  assert.equal(session.tuningPanel.state.applyDisabled, true);
});

test("disposing during asynchronous negotiation cannot send an answer or revive state", async t => {
  let resolveRemote;
  const remote = new Promise(resolve => { resolveRemote = resolve; });
  const { session, sockets } = fixture(t, { remoteDescription: () => remote });
  session.connect();
  const socket = sockets[0];
  socket.open();
  const pending = socket.onmessage({ data: JSON.stringify({ type: "offer", sdp: "test offer" }) });
  session.dispose();
  const output = session.state.output;
  resolveRemote();
  await pending;
  assert.deepEqual(socket.sent, [{ type: "request" }]);
  assert.equal(session.state.connection.status, "closed");
  assert.equal(session.state.output, output);
});

test("disposing cancels pending ICE gathering without waiting for its timeout", async t => {
  const { session, sockets } = fixture(t, { iceState: "gathering" });
  session.connect();
  const socket = sockets[0];
  socket.open();
  const pending = socket.onmessage({ data: JSON.stringify({ type: "offer", sdp: "test offer" }) });
  await new Promise(resolve => setImmediate(resolve));
  session.dispose();
  await pending;
  assert.deepEqual(socket.sent, [{ type: "request" }]);
  assert.equal(session.state.connection.status, "closed");
});

test("a video frame yields capture-to-composition and client-only latency", async t => {
  startupClock(t);
  const { session, connect, frames, video, target } = fixture(t);
  const { pc } = await connect();
  const sync = channel("time_sync");
  pc.ondatachannel({ channel: sync });
  answerStartupSamples(t, sync);
  const ack = sync.sent.at(-1).slice(0);
  new DataView(ack).setUint8(1, 4);
  sync.onmessage({ data: ack });
  assert.equal(session.clockSync.state.phase, "complete");
  assert.equal(session.clockSync.state.offsetMs, 5000);
  assert.equal(session.clockSync.state.emptyPacketDownlinkMs, 5);
  const anchor = videoAnchor((performance.now() + 5000 - 100) * 1000);
  sync.onmessage({ data: anchor });
  assert.equal(session.videoLatency.state.anchorReady, true);
  const track = { kind: "video" };
  pc.ontrack({ track, streams: [{}] });
  const [id, callback] = frames.entries().next().value;
  frames.delete(id);
  callback(performance.now(), {
    presentedFrames: 2, rtpTimestamp: (0xffffff00 + 4500) >>> 0,
    receiveTime: performance.now() - 18, presentationTime: performance.now() - 2,
    expectedDisplayTime: performance.now() + 10
  });
  assert.equal(session.videoLatency.state.client.latestMs, 16);
  assert.equal(session.videoLatency.state.client.points[0].value, 16);
  assert.equal(session.videoLatency.state.latestMs, 48);
  assert.equal(session.videoLatency.state.points[0].value, 48);
  video.paused = true;
  video.onpause();
  assert.equal(session.videoLatency.state.latestMs, null);
  assert.equal(session.videoLatency.state.client.latestMs, null);
  assert.equal(session.videoLatency.state.client.points.at(-1).value, null);
  target.document.visibilityState = "hidden";
  target.emit("visibilitychange");
  target.document.visibilityState = "visible";
  target.emit("visibilitychange");
  assert.equal(sync.sent.length, 21);
  const staleMessage = sync.onmessage;
  session.dispose();
  staleMessage({ data: anchor });
  assert.equal(session.videoLatency.state.anchorReady, false);
  assert.equal(session.videoLatency.state.points.length, 0);
  assert.equal(session.videoLatency.state.client.points.length, 0);
});

test("startup interruption closes the single peer and ignores stale callbacks", async t => {
  const { session, connect } = fixture(t);
  const { pc } = await connect();
  const sync = channel("time_sync");
  const control = channel();
  pc.ondatachannel({ channel: control });
  pc.ondatachannel({ channel: sync });
  const lateMessage = sync.onmessage;
  const lateOpen = sync.onopen;
  pc.connectionState = "disconnected";
  pc.onconnectionstatechange();
  assert.equal(pc.connectionState, "closed");
  assert.equal(session.state.connection.status, "failed");
  assert.equal(session.clockSync.state.phase, "failed");
  assert.equal(session.controlPanel.state.connected, false);
  lateOpen();
  lateMessage({ data: videoAnchor(1000000) });
  assert.equal(session.videoLatency.state.anchorReady, false);
  assert.equal(sync.sent.length, 1);
});

test("missing startup acknowledgement closes the peer without accepting a late ACK", async t => {
  startupClock(t);
  const { session, connect } = fixture(t);
  const { pc } = await connect();
  const sync = channel("time_sync");
  pc.ondatachannel({ channel: sync });
  answerStartupSamples(t, sync);
  const lateMessage = sync.onmessage;
  const ack = sync.sent.at(-1).slice(0);
  new DataView(ack).setUint8(1, 4);
  for (let i = 0; i < 10; ++i)
    t.mock.timers.tick(200);
  assert.equal(session.clockSync.state.phase, "failed");
  assert.equal(pc.connectionState, "closed");
  lateMessage({ data: ack });
  assert.equal(session.clockSync.state.valid, false);
});

test("a browser without frame callbacks keeps preview and reports latency unavailable", async t => {
  const { session, connect, video } = fixture(t);
  video.requestVideoFrameCallback = undefined;
  video.getVideoPlaybackQuality = () => ({ totalVideoFrames: 10 });
  const { pc } = await connect();
  const stream = {};
  pc.ontrack({ track: { kind: "video" }, streams: [stream] });
  assert.equal(video.srcObject, stream);
  assert.match(session.videoLatency.state.status, /不支持/);
  assert.match(session.videoLatency.state.client.status, /不支持/);
});

function presentFrame(frames, presentedFrames) {
  const [id, callback] = frames.entries().next().value;
  frames.delete(id);
  callback(performance.now(), { presentedFrames });
}

test("video frame rate uses presentation counters and resets when the page is hidden", async t => {
  startupClock(t);
  const { session, connect, frames, target } = fixture(t);
  const { pc } = await connect();
  pc.ontrack({ track: { kind: "video" }, streams: [{}] });
  const rates = session.frameRates.state.series.video;
  presentFrame(frames, 10);
  t.mock.timers.tick(1000);
  presentFrame(frames, 40);
  assert.equal(rates.latestValue, 30);
  assert.equal(session.clockSync.state.valid, false);
  assert.equal(session.performanceMonitor.state.connected, false);

  target.document.visibilityState = "hidden";
  target.emit("visibilitychange");
  assert.equal(rates.latestValue, null);
  presentFrame(frames, 50);
  target.document.visibilityState = "visible";
  target.emit("visibilitychange");
  presentFrame(frames, 70);
  t.mock.timers.tick(1000);
  presentFrame(frames, 90);
  assert.deepEqual(rates.points.map(({ value }) => value), [30, null, 20]);
  t.mock.timers.tick(13000);
  assert.equal(rates.latestValue, null);
  assert.deepEqual(rates.points, []);
});

test("video frame rate fallback excludes dropped frames and stops on pause", async t => {
  startupClock(t);
  const { session, connect, video } = fixture(t);
  video.requestVideoFrameCallback = undefined;
  let quality = { totalVideoFrames: 20, droppedVideoFrames: 2 };
  video.getVideoPlaybackQuality = () => quality;
  const { pc } = await connect();
  pc.ontrack({ track: { kind: "video" }, streams: [{}] });
  t.mock.timers.tick(1000);
  quality = { totalVideoFrames: 55, droppedVideoFrames: 7 };
  t.mock.timers.tick(1000);
  const rates = session.frameRates.state.series.video;
  assert.equal(rates.latestValue, 30);
  video.paused = true;
  video.onpause();
  assert.equal(rates.latestValue, null);
  t.mock.timers.tick(2000);
  assert.deepEqual(rates.points.map(({ value }) => value), [30, null]);
});

test("a different video track cannot reuse the fixed timeline of a connection", async t => {
  const { session, connect, video } = fixture(t);
  const { pc } = await connect();
  const sync = channel("time_sync");
  pc.ondatachannel({ channel: sync });
  sync.onmessage({ data: videoAnchor(1000000) });
  const track = { kind: "video" };
  pc.ontrack({ track, streams: [{}] });
  track.onended();
  pc.ontrack({ track: { kind: "video" }, streams: [{}] });
  assert.equal(pc.connectionState, "closed");
  assert.equal(video.srcObject, null);
  assert.equal(session.videoLatency.state.anchorReady, false);
});

function bufferLevels(timestamp = 1000000, size = 4) {
  return { type: "buffer_levels", version: 1, timestamp_us: timestamp,
    buffers: Object.fromEntries(["frames", "rtp_packets", "detections", "manual_commands"]
      .map(key => [key, { size, capacity: 16 }])) };
}

test("inference frame rate measures Edge counter deltas with the Edge clock", async t => {
  startupClock(t);
  const { session, connect } = fixture(t);
  const { pc } = await connect();
  const monitor = channel("性能监控");
  pc.ondatachannel({ channel: monitor });
  const rates = session.frameRates.state.series.inference;
  function report(timestamp, count) {
    monitor.receive({ ...bufferLevels(timestamp), frame_counts: { inference: count } });
    t.mock.timers.tick(90);
  }

  for (let index = 0; index <= 10; ++index)
    report(1000000 + index * 100000, 0);
  assert.equal(rates.latestValue, 0);
  for (let index = 1; index <= 10; ++index)
    report(2000000 + index * 100000, 2 * index);
  assert.equal(rates.latestValue, 20);
  assert.equal(session.frameRates.state.series.video.latestValue, null);

  monitor.receive(bufferLevels(3100000));
  assert.equal(rates.latestValue, null);
  assert.deepEqual(rates.points.map(({ value }) => value), [0, 20, null]);
  for (let index = 0; index <= 10; ++index)
    report(3200000 + index * 100000, 0);
  assert.equal(rates.latestValue, 0);
  t.mock.timers.tick(750);
  assert.equal(rates.latestValue, null);
  assert.deepEqual(rates.points.map(({ value }) => value), [0, 20, null, 0, null]);
});

test("performance monitoring runs before clock synchronization and without video playback", async t => {
  startupClock(t);
  const { session, connect, video, target } = fixture(t);
  const { pc } = await connect();
  const monitor = channel("性能监控");
  pc.ondatachannel({ channel: monitor });
  assert.equal(session.clockSync.state.valid, false);
  assert.equal(video.srcObject, null);
  monitor.receive(bufferLevels());
  assert.equal(session.performanceMonitor.state.buffers.frames.latestSize, 4);
  assert.equal(session.performanceMonitor.state.buffers.frames.latestAt, performance.now());
  target.document.visibilityState = "hidden";
  target.emit("visibilitychange");
  t.mock.timers.tick(500);
  assert.equal(session.performanceMonitor.state.buffers.frames.latestSize, null);
  assert.match(session.performanceMonitor.state.status, /超时/);
  monitor.receive(bufferLevels(1500000, 16));
  assert.equal(session.performanceMonitor.state.buffers.frames.latestSize, 16);
  assert.equal(session.clockSync.state.valid, false);
  assert.equal(video.srcObject, null);
  assert.equal(monitor.sent.length, 0);
});

test("performance channel closure clears readings and late handlers cannot revive a closed session", async t => {
  const { session, connect } = fixture(t);
  const { pc } = await connect();
  const monitor = channel("性能监控");
  pc.ondatachannel({ channel: monitor });
  monitor.receive(bufferLevels());
  const lateMessage = monitor.onmessage;
  const lateOpen = monitor.onopen;
  monitor.readyState = "closed";
  monitor.onclose();
  assert.equal(session.performanceMonitor.state.buffers.frames.latestSize, null);
  assert.equal(pc.connectionState, "connected");
  lateMessage({ data: JSON.stringify(bufferLevels(1100000, 9)) });
  assert.equal(session.performanceMonitor.state.buffers.frames.latestSize, null);
  pc.connectionState = "failed";
  pc.onconnectionstatechange();
  assert.equal(monitor.onmessage, null);
  monitor.readyState = "open";
  lateOpen();
  lateMessage({ data: JSON.stringify(bufferLevels(1200000, 9)) });
  assert.equal(session.performanceMonitor.state.connected, false);
  assert.equal(session.performanceMonitor.state.buffers.frames.latestSize, null);
  session.dispose();
  lateMessage({ data: JSON.stringify(bufferLevels(1300000, 9)) });
  assert.deepEqual(session.performanceMonitor.state.buffers.frames.points, []);
});

test("peer disconnection clears monitoring immediately and requires a new sample on recovery", async t => {
  const { session, connect } = fixture(t);
  const { pc } = await connect();
  const monitor = channel("性能监控");
  pc.ondatachannel({ channel: monitor });
  monitor.receive(bufferLevels());
  pc.connectionState = "disconnected";
  pc.onconnectionstatechange();
  assert.equal(session.performanceMonitor.state.buffers.frames.latestSize, null);
  monitor.receive(bufferLevels(1100000, 8));
  assert.equal(session.performanceMonitor.state.buffers.frames.latestSize, null);
  pc.connectionState = "connected";
  pc.onconnectionstatechange();
  assert.equal(session.performanceMonitor.state.buffers.frames.latestSize, null);
  monitor.receive(bufferLevels(1200000, 12));
  assert.equal(session.performanceMonitor.state.buffers.frames.latestSize, 12);
});
