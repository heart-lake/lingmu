import { reactive } from "vue";

const MAX_TIMESTAMP_US = BigInt(Number.MAX_SAFE_INTEGER);
const CLOCK_GAP_MS = 5000;

// time_sync 为大端二进制，格式见 apps/edge/src/peer_connection.cpp 中的 PeerConnection::receive_time_calculation。
// 每个视频连接只校时一轮；成功后 type=3 通知 Edge 放行视频，type=4 确认。
// 完成通知的重发不重新采样。映射为 edge_ms = performance_ms + offsetMs。
export function createClockSync({
  now = () => performance.now(), wallNow = () => Date.now(), timers = globalThis,
  sampleCount = 20, sampleIntervalMs = 50, sampleTimeoutMs = 1000,
  completionIntervalMs = 200, completionAttempts = 10, onFailure = () => {},
  onAnchor = () => {}
} = {}) {
  const state = reactive({
    connected: false, valid: false, phase: "waiting", status: "等待视频校时通道",
    offsetMs: null, emptyPacketDownlinkMs: null, sampleCount: 0
  });
  const pending = new Map();
  let channel = null;
  let timer = null;
  let timerGeneration = 0;
  let disposed = false;
  let visible = true;
  let transportAvailable = true;
  let nextRequestId = 0;
  let samples = [];
  let attempts = 0;
  let nextSendAt = 0;
  let completion = null;
  let completionId = null;
  let notifications = 0;
  let nextNotificationAt = 0;
  let lastObservedAt = null;
  let lastWallAt = null;

  function cancelTimer() {
    ++timerGeneration;
    if (timer !== null)
      timers.clearTimeout(timer);
    timer = null;
  }

  function clearMapping() {
    state.valid = false;
    state.offsetMs = null;
    state.emptyPacketDownlinkMs = null;
    state.sampleCount = 0;
  }

  function clearWork() {
    cancelTimer();
    pending.clear();
    samples = [];
    completion = null;
    completionId = null;
    lastObservedAt = null;
    lastWallAt = null;
  }

  function running() {
    return !disposed && visible && transportAvailable && state.connected && channel?.readyState === "open";
  }

  function starting() {
    return state.phase === "sampling" || state.phase === "confirming";
  }

  function fail(message) {
    if (state.phase === "failed" || disposed)
      return;
    clearWork();
    clearMapping();
    state.phase = "failed";
    state.status = message;
    // 宿主关闭视频连接，避免迟到的完成通知在失败后开启画面。
    onFailure(message);
  }

  function observeTime(at) {
    const wall = wallNow();
    // 仅在启动期间检测休眠/跳变；墙钟不参与 offset 计算。
    const continuous = Number.isFinite(at) && (lastObservedAt === null ||
      (at >= lastObservedAt && at - lastObservedAt <= CLOCK_GAP_MS &&
       Math.abs((wall - lastWallAt) - (at - lastObservedAt)) <= CLOCK_GAP_MS));
    lastObservedAt = at;
    lastWallAt = wall;
    return continuous;
  }

  function header(type) {
    nextRequestId = (nextRequestId + 1) >>> 0;
    const payload = new ArrayBuffer(8);
    const view = new DataView(payload);
    view.setUint8(0, 1);
    view.setUint8(1, type);
    view.setUint32(4, nextRequestId);
    return payload;
  }

  function sendProbe(at) {
    ++attempts;
    nextSendAt = at + sampleIntervalMs;

    // 已收到回包时浏览器 bufferedAmount 仍可能非零，不能据此跳过后续请求。
    // 单轮最多 sampleCount 个 8 字节请求，积压样本由超时和延迟筛选处理。
    const payload = header(1);
    const id = nextRequestId;
    const t1 = now();
    pending.set(id, t1);
    try {
      channel.send(payload);
    } catch {
      pending.delete(id);
    }
  }

  function sendCompletion(at) {
    if (notifications >= completionAttempts) {
      fail("视频启动确认超时，请重新建立连接");
      return;
    }
    ++notifications;
    nextNotificationAt = at + completionIntervalMs;
    try {
      channel.send(completion);
    } catch {
      // 同编号通知可以重试，绝不重新采样或重新计算 offset。
    }
  }

  function finishBatch(at) {
    if (samples.length < 3) {
      fail("启动校时样本不足，未启动视频，请重新建立连接");
      return;
    }

    const best = samples.sort((a, b) => a.downlinkMs - b.downlinkMs).slice(0, 5);
    state.offsetMs = best.reduce((sum, sample) => sum + sample.offset, 0) / best.length;
    state.emptyPacketDownlinkMs = best.reduce((sum, sample) => sum + sample.downlinkMs, 0) / best.length;
    state.sampleCount = best.length;
    samples = [];
    state.phase = "confirming";
    state.status = "启动校时成功，正在通知开始视频";
    completion = header(3);
    completionId = nextRequestId;
    notifications = 0;
    sendCompletion(at);
  }

  function schedule(at) {
    cancelTimer();
    if (!running() || !starting())
      return;

    const deadlines = [at + 1000];
    if (state.phase === "sampling") {
      if (attempts < sampleCount)
        deadlines.push(nextSendAt);
      for (const t1 of pending.values())
        deadlines.push(t1 + sampleTimeoutMs);
    } else
      deadlines.push(nextNotificationAt);
    const generation = timerGeneration;
    timer = timers.setTimeout(() => {
      if (generation !== timerGeneration)
        return;
      timer = null;
      tick();
    }, Math.max(1, Math.min(...deadlines) - at));
  }

  function tick() {
    if (!running() || !starting())
      return;
    const at = now();
    if (!observeTime(at)) {
      fail("启动校时期间时间异常，未启动视频，请重新建立连接");
      return;
    }
    if (state.phase === "sampling") {
      for (const [id, t1] of pending) {
        if (at - t1 >= sampleTimeoutMs)
          pending.delete(id);
      }
      if (attempts < sampleCount && at >= nextSendAt)
        sendProbe(at);
      if (state.phase === "sampling" && attempts >= sampleCount && pending.size === 0)
        finishBatch(at);
    } else if (at >= nextNotificationAt)
      sendCompletion(at);
    schedule(at);
  }

  function receive(data, t4) {
    if (!running() || !starting())
      return;
    if (!observeTime(t4)) {
      fail("启动校时期间时间异常，未启动视频，请重新建立连接");
      return;
    }
    if (!(data instanceof ArrayBuffer) || data.byteLength < 8)
      return;
    const view = new DataView(data);
    if (view.getUint8(0) !== 1 || view.getUint16(2) !== 0)
      return;
    const type = view.getUint8(1);
    const id = view.getUint32(4);
    if (state.phase === "confirming") {
      if (data.byteLength !== 8 || type !== 4 || id !== completionId)
        return;
      clearWork();
      state.phase = "complete";
      state.valid = true;
      state.status = "启动校时完成，本次连接使用固定偏移";
      return;
    }
    if (data.byteLength !== 24 || type !== 2)
      return;
    const t1 = pending.get(id);
    if (t1 === undefined)
      return;
    const elapsedMs = t4 - t1;
    if (!Number.isFinite(elapsedMs) || elapsedMs < 0 || elapsedMs >= sampleTimeoutMs) {
      pending.delete(id);
      return;
    }

    const t2us = view.getBigUint64(8);
    const t3us = view.getBigUint64(16);
    if (t2us > MAX_TIMESTAMP_US || t3us > MAX_TIMESTAMP_US || t3us < t2us)
      return;
    const t2 = Number(t2us) / 1000;
    const t3 = Number(t3us) / 1000;
    if (t3 - t2 > elapsedMs)
      return;

    pending.delete(id);
    samples.push({ downlinkMs: elapsedMs / 2, offset: ((t2 - t1) + (t3 - t4)) / 2 });
    if (attempts >= sampleCount && pending.size === 0)
      finishBatch(t4);
    schedule(t4);
  }

  function startIfReady() {
    if (!running() || state.phase !== "waiting")
      return;
    attempts = 0;
    state.phase = "sampling";
    state.status = "正在进行启动校时，等待传输画面";
    nextSendAt = now();
    tick();
  }

  function detach() {
    if (channel) {
      channel.onopen = null;
      channel.onclose = null;
      channel.onerror = null;
      channel.onmessage = null;
      channel = null;
    }
    state.connected = false;
    clearWork();
    clearMapping();
    if (state.phase !== "failed") {
      state.phase = "waiting";
      state.status = "等待视频校时通道";
    }
  }

  function attach(nextChannel) {
    if (disposed)
      return;
    detach();
    state.phase = "waiting";
    state.status = "等待启动校时";
    channel = nextChannel;
    channel.binaryType = "arraybuffer";
    const active = () => !disposed && channel === nextChannel;
    const opened = () => {
      if (!active() || channel.readyState !== "open")
        return;
      state.connected = true;
      startIfReady();
    };
    const closed = () => {
      if (!active())
        return;
      state.connected = false;
      if (state.phase !== "complete")
        fail("启动校时通道中断，请重新建立连接");
    };
    channel.onopen = opened;
    channel.onclose = closed;
    channel.onerror = closed;
    channel.onmessage = (event) => {
      const t4 = now();
      if (!active())
        return;
      if (event.data instanceof ArrayBuffer && event.data.byteLength >= 2 &&
          new DataView(event.data).getUint8(1) === 5)
        onAnchor(event.data);
      else
        receive(event.data, t4);
    };
    opened();
  }

  function setVisible(nextVisible) {
    if (disposed || visible === nextVisible)
      return;
    visible = nextVisible;
    if (!visible && starting())
      fail("启动校时被页面隐藏中断，请重新建立连接");
    else
      startIfReady();
  }

  function setTransportAvailable(available) {
    if (disposed || transportAvailable === available)
      return;
    transportAvailable = available;
    if (!available && starting())
      fail("启动校时被连接中断，请重新建立连接");
    else
      startIfReady();
  }

  function toEdgeTime(clientPerformanceMs) {
    if (disposed || !transportAvailable || !state.valid || !Number.isFinite(clientPerformanceMs))
      return null;
    return clientPerformanceMs + state.offsetMs;
  }

  function dispose() {
    detach();
    disposed = true;
  }

  return { state, attach, detach, setVisible, setTransportAvailable, toEdgeTime, dispose };
}
