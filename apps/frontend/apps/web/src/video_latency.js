import { reactive } from "vue";

const RTP_MODULUS = 2 ** 32;
const RTP_HALF_PERIOD_MS = RTP_MODULUS / 90 / 2;
const MAX_TIMESTAMP_US = BigInt(Number.MAX_SAFE_INTEGER);
const POINT_INTERVAL_MS = 100;
const STALE_MS = 1000;
const MAX_POINTS = 301;
const UNSUPPORTED_STATUS = "当前浏览器不支持逐帧延迟测量";

// time_sync type=5 的固定锚点将该视频连接的采集单调时钟映射到 RTP 时间轴。
// 这里只采集单帧延迟和绘图点，不对样本计算均值或分位数。
export function createVideoLatency({ toEdgeTime, now = () => performance.now() } = {}) {
  const state = reactive({
    status: "等待视频采集时间基准", anchorReady: false,
    latestMs: null, latestAt: null, points: [], windowMs: 30000, nowMs: now()
  });
  let anchor = null;
  let lastRtp = null;
  let elapsedTicks = 0;
  let lastFrameAt = null;
  let lastPointAt = null;
  let ambiguous = false;
  let unsupported = false;
  let disposed = false;

  function advance(at) {
    if (!Number.isFinite(at) || at < 0)
      return false;
    state.nowMs = Math.max(state.nowMs, at);
    const cutoff = state.nowMs - state.windowMs;
    let remove = 0;
    while (remove < state.points.length && state.points[remove].at < cutoff)
      ++remove;
    if (remove)
      state.points.splice(0, remove);
    return true;
  }

  function append(at, value) {
    state.points.push({ at, value });
    if (state.points.length > MAX_POINTS)
      state.points.splice(0, state.points.length - MAX_POINTS);
    lastPointAt = at;
  }

  function suspend(status = "等待新的视频帧", at = now()) {
    if (disposed)
      return;
    const validTime = advance(at);
    state.latestMs = null;
    state.latestAt = null;
    state.status = unsupported ? UNSUPPORTED_STATUS : status;
    if (validTime && state.points.length && state.points.at(-1).value !== null)
      append(state.nowMs, null);
  }

  function acceptAnchor(data) {
    if (disposed || !(data instanceof ArrayBuffer) || data.byteLength !== 24)
      return false;
    const view = new DataView(data);
    if (view.getUint8(0) !== 1 || view.getUint8(1) !== 5 || view.getUint16(2) !== 0 ||
        view.getUint32(20) !== 90000)
      return false;
    const captureUs = view.getBigUint64(8);
    if (captureUs > MAX_TIMESTAMP_US)
      return false;

    const next = {
      ssrc: view.getUint32(4), captureUs, originMs: Number(captureUs) / 1000,
      rtp: view.getUint32(16)
    };
    if (anchor)
      return anchor.ssrc === next.ssrc && anchor.captureUs === next.captureUs &&
        anchor.rtp === next.rtp;

    anchor = next;
    state.anchorReady = true;
    if (!unsupported)
      state.status = "等待可测量的视频帧";
    return true;
  }

  function sample(at, metadata) {
    if (disposed)
      return;
    if (!advance(at)) {
      suspend("视频呈现时间无效");
      return;
    }
    if (unsupported)
      return;
    if (!anchor) {
      suspend("等待视频采集时间基准", at);
      return;
    }
    if (ambiguous) {
      suspend("视频时间跨度过长，请重新建立连接", at);
      return;
    }
    const rtp = metadata?.rtpTimestamp;
    const displayAt = metadata?.expectedDisplayTime;
    if (!Number.isInteger(rtp) || rtp < 0 || rtp >= RTP_MODULUS ||
        !Number.isFinite(displayAt) || displayAt < 0) {
      suspend("当前帧缺少有效的呈现时间或 RTP 时间戳", at);
      return;
    }
    const edgeAt = toEdgeTime?.(at);
    const edgeDisplayAt = toEdgeTime?.(displayAt);
    if (!Number.isFinite(edgeAt) || !Number.isFinite(edgeDisplayAt)) {
      suspend("等待有效的启动校时结果", at);
      return;
    }

    // 初次观察必须能唯一落在原点后的半周期内；后续逐帧展开 32 位回绕。
    // 长时间没有帧时无法区分丢失的回绕次数，保留缺失而不是猜测。
    const gap = lastFrameAt === null ? edgeAt - anchor.originMs : at - lastFrameAt;
    if (gap >= RTP_HALF_PERIOD_MS) {
      ambiguous = true;
      suspend("视频时间跨度过长，请重新建立连接", at);
      return;
    }
    if (gap < 0) {
      suspend("视频时间顺序异常，暂不可测量", at);
      return;
    }
    const delta = (rtp - (lastRtp ?? anchor.rtp) + RTP_MODULUS) % RTP_MODULUS;
    if (delta >= RTP_MODULUS / 2) {
      suspend("视频时间戳顺序异常，暂不可测量", at);
      return;
    }
    if (lastRtp !== null && delta === 0)
      return;

    elapsedTicks += delta;
    lastRtp = rtp;
    lastFrameAt = at;
    const captureAt = anchor.originMs + elapsedTicks / 90;
    const latency = edgeDisplayAt - captureAt;
    if (!Number.isFinite(latency) || latency < 0) {
      suspend("延迟估计无效，请检查启动校时精度", at);
      return;
    }

    state.latestMs = latency;
    state.latestAt = at;
    state.status = "正在测量采集到预计呈现的延迟";
    if (lastPointAt === null || at - lastPointAt >= POINT_INTERVAL_MS ||
        state.points.at(-1)?.value === null)
      append(at, latency);
  }

  function tick(at = now()) {
    if (disposed || !advance(at))
      return;
    if (state.latestAt !== null && at - state.latestAt >= STALE_MS)
      suspend("暂无新的视频帧", at);
  }

  function setUnsupported() {
    if (disposed)
      return;
    unsupported = true;
    suspend(UNSUPPORTED_STATUS);
  }

  function reset() {
    if (disposed)
      return;
    anchor = null;
    lastRtp = null;
    elapsedTicks = 0;
    lastFrameAt = null;
    lastPointAt = null;
    ambiguous = false;
    unsupported = false;
    state.anchorReady = false;
    state.latestMs = null;
    state.latestAt = null;
    state.points = [];
    state.nowMs = now();
    state.status = "等待视频采集时间基准";
  }

  function dispose() {
    reset();
    disposed = true;
  }

  return { state, acceptAnchor, sample, tick, suspend, setUnsupported, reset, dispose };
}
