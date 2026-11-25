import { computed, reactive } from "vue";

export const BUFFER_TYPES = Object.freeze([
  Object.freeze({ key: "frames", title: "帧缓冲区" }),
  Object.freeze({ key: "rtp_packets", title: "RTP 包缓冲区" }),
  Object.freeze({ key: "detections", title: "Detection 结果缓冲区" }),
  Object.freeze({ key: "manual_commands", title: "手动控制命令缓冲区" })
]);
const [FRAME_BUFFER, ...FIXED_BUFFERS] = BUFFER_TYPES;
const FRAME_CONSUMER_PREFIX = "frames-";
export const MONITOR_STALE_MS = 500;
const SAMPLE_GAP_US = 150000;
const MAX_POINTS = 601;
const MAX_MESSAGE_LENGTH = 4096;

function isObject(value) {
  return value !== null && typeof value === "object" && !Array.isArray(value);
}

function parseSnapshot(text) {
  if (typeof text !== "string" || text.length > MAX_MESSAGE_LENGTH)
    return null;
  let message;
  try {
    message = JSON.parse(text);
  } catch {
    return null;
  }
  if (!isObject(message) || message.type !== "buffer_levels" || message.version !== 1 ||
      !Number.isSafeInteger(message.timestamp_us) || message.timestamp_us < 0 ||
      !isObject(message.buffers) || Object.keys(message.buffers).length !== BUFFER_TYPES.length)
    return null;
  for (const { key } of BUFFER_TYPES) {
    const buffer = message.buffers[key];
    if (!isObject(buffer) || !Number.isSafeInteger(buffer.capacity) || buffer.capacity <= 0 ||
        !Number.isSafeInteger(buffer.size) || buffer.size < 0 || buffer.size > buffer.capacity)
      return null;
  }

  const count = message.frame_counts?.inference;
  const inferenceCount = Number.isSafeInteger(count) && count >= 0 ? count : null;
  const { frames, ...buffers } = message.buffers;
  if (!Object.hasOwn(frames, "consumers"))
    return { timestamp_us: message.timestamp_us, buffers: message.buffers, inferenceCount };
  if (!Array.isArray(frames.consumers))
    return null;

  for (const consumer of frames.consumers) {
    if (!isObject(consumer) || !Number.isSafeInteger(consumer.id) || consumer.id < 0 ||
        !Number.isSafeInteger(consumer.size) || consumer.size < 0 || consumer.size > frames.capacity)
      return null;
    const key = `${FRAME_CONSUMER_PREFIX}${consumer.id}`;
    if (Object.hasOwn(buffers, key))
      return null;
    buffers[key] = { size: consumer.size, capacity: frames.capacity };
  }
  return { timestamp_us: message.timestamp_us, buffers, inferenceCount };
}

function createSeries() {
  return { capacity: null, latestSize: null, latestAt: null, points: [] };
}

// 横轴只用浏览器接收时间；板端时间仅用于拒绝重复、乱序和标记缺样。
export function createPerformanceMonitor({ now = () => performance.now(),
  onInferenceSample, onSuspend } = {}) {
  const state = reactive({
    connected: false,
    status: "等待性能监控信道",
    windowMs: 10000,
    nowMs: now(),
    buffers: Object.fromEntries(BUFFER_TYPES.map(({ key }) => [key, createSeries()]))
  });
  const chartTypes = computed(() => {
    if (FRAME_BUFFER.key in state.buffers)
      return BUFFER_TYPES;
    const consumers = Object.keys(state.buffers)
      .filter(key => key.startsWith(FRAME_CONSUMER_PREFIX))
      .map(key => Number(key.slice(FRAME_CONSUMER_PREFIX.length)))
      .sort((left, right) => left - right);
    return [...consumers.map(id => ({
      key: `${FRAME_CONSUMER_PREFIX}${id}`, title: `帧缓冲区 · 消费者 ${id}`
    })), ...FIXED_BUFFERS];
  });
  let transportAvailable = true;
  let lastTimestampUs = null;
  let lastReceivedAt = null;
  let disposed = false;

  function append(series, point) {
    series.points.push(point);
    if (series.points.length > MAX_POINTS)
      series.points.splice(0, series.points.length - MAX_POINTS);
  }

  function advance(at) {
    if (!Number.isFinite(at) || at < state.nowMs || at < 0)
      return false;
    state.nowMs = at;
    const cutoff = at - state.windowMs;
    for (const series of Object.values(state.buffers)) {
      let remove = 0;
      while (remove < series.points.length && series.points[remove].at < cutoff)
        ++remove;
      if (remove)
        series.points.splice(0, remove);
    }
    return true;
  }

  function suspend(status, at = now()) {
    if (disposed)
      return;
    advance(at);
    state.status = status;
    onSuspend?.(state.nowMs);
    for (const series of Object.values(state.buffers)) {
      series.latestSize = null;
      series.latestAt = null;
      if (series.points.length && series.points.at(-1).value !== null)
        append(series, { at: state.nowMs, value: null });
    }
  }

  function tick(at = now()) {
    if (disposed || !advance(at))
      return;
    if (state.connected && transportAvailable && lastReceivedAt !== null &&
        at - lastReceivedAt >= MONITOR_STALE_MS)
      suspend("性能监控样本超时", at);
  }

  function accept(text, at = now()) {
    if (disposed || !state.connected || !transportAvailable ||
        !Number.isFinite(at) || at < state.nowMs || at < 0)
      return false;
    tick(at);
    const message = parseSnapshot(text);
    if (!message || (lastTimestampUs !== null && message.timestamp_us <= lastTimestampUs))
      return false;

    const missing = lastTimestampUs !== null &&
      (message.timestamp_us - lastTimestampUs > SAMPLE_GAP_US ||
       at - lastReceivedAt >= MONITOR_STALE_MS);
    for (const key of Object.keys(state.buffers)) {
      if (!Object.hasOwn(message.buffers, key))
        delete state.buffers[key];
    }
    for (const [key, buffer] of Object.entries(message.buffers)) {
      if (!Object.hasOwn(state.buffers, key))
        state.buffers[key] = createSeries();
      const series = state.buffers[key];
      if (series.capacity !== buffer.capacity) {
        series.capacity = buffer.capacity;
        series.points = [];
      } else if (missing && series.points.length && series.points.at(-1).value !== null)
        append(series, { at, value: null });
      series.latestSize = buffer.size;
      series.latestAt = at;
      append(series, { at, value: buffer.size });
    }
    lastTimestampUs = message.timestamp_us;
    lastReceivedAt = at;
    state.status = "正在接收性能监控样本";
    onInferenceSample?.(message.inferenceCount, message.timestamp_us, at);
    return true;
  }

  function setConnected(connected, at = now()) {
    if (disposed || state.connected === connected)
      return;
    state.connected = connected;
    suspend(connected ? "等待性能监控样本" : "性能监控信道已断开", at);
  }

  function setTransportAvailable(available, at = now()) {
    if (disposed || transportAvailable === available)
      return;
    transportAvailable = available;
    suspend(available ? "等待新的性能监控样本" : "性能监控连接已中断", at);
  }

  function dispose() {
    if (disposed)
      return;
    state.connected = false;
    state.status = "性能监控已关闭";
    for (const series of Object.values(state.buffers)) {
      series.latestSize = null;
      series.latestAt = null;
      series.capacity = null;
      series.points = [];
    }
    lastTimestampUs = null;
    lastReceivedAt = null;
    disposed = true;
  }

  return { state, chartTypes, accept, tick, setConnected, setTransportAvailable, dispose };
}
