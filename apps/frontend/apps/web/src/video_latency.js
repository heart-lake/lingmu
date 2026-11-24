import { reactive } from "vue";

const RTP_MODULUS = 2 ** 32;
const RTP_HALF_PERIOD_MS = RTP_MODULUS / 90 / 2;
const MAX_TIMESTAMP_US = BigInt(Number.MAX_SAFE_INTEGER);
const POINT_INTERVAL_MS = 100;
const STALE_MS = 1000;
const MAX_POINTS = 301;
const UNSUPPORTED_STATUS = "当前浏览器不支持逐帧延迟测量";
const WAITING_ANCHOR = "等待视频采集时间基准";
const WAITING_FRAME = "等待可测量的视频帧";

function createSeries(status) {
  return { status, latestMs: null, latestAt: null, points: [] };
}

// time_sync type=5 的固定锚点将该视频连接的采集单调时钟映射到 RTP 时间轴。
// 这里只采集单帧延迟和绘图点，不对样本计算均值或分位数。
export function createVideoLatency({ toEdgeTime, now = () => performance.now() } = {}) {
  const state = reactive({
    ...createSeries(WAITING_ANCHOR),
    client: createSeries(WAITING_FRAME),
    display: createSeries(WAITING_FRAME),
    anchorReady: false, windowMs: 30000, nowMs: now()
  });
  const seriesList = [state, state.client, state.display];
  let anchor = null;
  let lastRtp = null;
  let elapsedTicks = 0;
  let lastFrameAt = null;
  let ambiguous = false;
  let unsupported = false;
  let disposed = false;

  function advance(at) {
    if (!Number.isFinite(at) || at < 0)
      return false;
    state.nowMs = Math.max(state.nowMs, at);
    const cutoff = state.nowMs - state.windowMs;
    for (const series of seriesList) {
      let remove = 0;
      while (remove < series.points.length && series.points[remove].at < cutoff)
        ++remove;
      if (remove)
        series.points.splice(0, remove);
    }
    return true;
  }

  function append(series, at, value) {
    series.points.push({ at, value });
    if (series.points.length > MAX_POINTS)
      series.points.splice(0, series.points.length - MAX_POINTS);
  }

  function suspendSeries(series, status, at) {
    series.latestMs = null;
    series.latestAt = null;
    series.status = status;
    if (Number.isFinite(at) && series.points.length && series.points.at(-1).value !== null)
      append(series, at, null);
  }

  function suspend(status = "等待新的视频帧", at = now()) {
    if (disposed)
      return;
    const validTime = advance(at);
    for (const series of seriesList)
      suspendSeries(series, unsupported ? UNSUPPORTED_STATUS : status, validTime ? state.nowMs : null);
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
      state.status = WAITING_FRAME;
    return true;
  }

  function record(series, status, latency, at) {
    series.latestMs = latency;
    series.latestAt = at;
    series.status = status;
    const previous = series.points.at(-1);
    if (!previous || previous.value === null || at - previous.at >= POINT_INTERVAL_MS)
      append(series, at, latency);
  }

  function sample(at, metadata) {
    if (disposed)
      return;
    if (!advance(at)) {
      suspend("逐帧回调时间无效");
      return;
    }
    if (unsupported)
      return;
    const submittedAt = metadata?.presentationTime;
    if (!Number.isFinite(submittedAt) || submittedAt < 0) {
      suspend("当前帧缺少有效的提交合成时间", at);
      return;
    }
    const receivedAt = metadata.receiveTime;
    if (!Number.isFinite(receivedAt) || receivedAt < 0)
      suspendSeries(state.client, "当前帧缺少有效的收包时间", at);
    else if (submittedAt < receivedAt)
      suspendSeries(state.client, "当前帧的提交合成时间早于收包时间", at);
    else
      record(state.client, "正在测量客户端内延迟", submittedAt - receivedAt, at);

    const expectedAt = metadata.expectedDisplayTime;
    if (!Number.isFinite(expectedAt) || expectedAt < 0)
      suspendSeries(state.display, "当前帧缺少有效的预计显示时间", at);
    else if (expectedAt < submittedAt)
      suspendSeries(state.display, "当前帧的预计显示时间早于提交合成时间", at);
    else
      record(state.display, "正在测量提交合成到预计显示的延迟", expectedAt - submittedAt, at);

    if (!anchor) {
      suspendSeries(state, WAITING_ANCHOR, at);
      return;
    }
    if (ambiguous) {
      suspendSeries(state, "视频时间跨度过长，请重新建立连接", at);
      return;
    }
    const rtp = metadata?.rtpTimestamp;
    if (!Number.isInteger(rtp) || rtp < 0 || rtp >= RTP_MODULUS) {
      suspendSeries(state, "当前帧缺少有效的 RTP 时间戳", at);
      return;
    }
    const edgeAt = toEdgeTime?.(at);
    const edgeSubmittedAt = toEdgeTime?.(submittedAt);
    if (!Number.isFinite(edgeAt) || !Number.isFinite(edgeSubmittedAt)) {
      suspendSeries(state, "等待有效的启动校时结果", at);
      return;
    }

    // 初次观察必须能唯一落在原点后的半周期内；后续逐帧展开 32 位回绕。
    // 长时间没有帧时无法区分丢失的回绕次数，保留缺失而不是猜测。
    const gap = lastFrameAt === null ? edgeAt - anchor.originMs : at - lastFrameAt;
    if (gap >= RTP_HALF_PERIOD_MS) {
      ambiguous = true;
      suspendSeries(state, "视频时间跨度过长，请重新建立连接", at);
      return;
    }
    if (gap < 0) {
      suspendSeries(state, "视频时间顺序异常，暂不可测量", at);
      return;
    }
    const delta = (rtp - (lastRtp ?? anchor.rtp) + RTP_MODULUS) % RTP_MODULUS;
    if (delta >= RTP_MODULUS / 2) {
      suspendSeries(state, "视频时间戳顺序异常，暂不可测量", at);
      return;
    }
    if (lastRtp !== null && delta === 0)
      return;

    elapsedTicks += delta;
    lastRtp = rtp;
    lastFrameAt = at;
    const captureAt = anchor.originMs + elapsedTicks / 90;
    const latency = edgeSubmittedAt - captureAt;
    if (!Number.isFinite(latency) || latency < 0)
      suspendSeries(state, "延迟估计无效，请检查启动校时精度", at);
    else
      record(state, "正在测量采集到提交合成的延迟", latency, at);
  }

  function tick(at = now()) {
    if (disposed || !advance(at))
      return;
    for (const series of seriesList) {
      if (series.latestAt !== null && at - series.latestAt >= STALE_MS)
        suspendSeries(series, "暂无新的视频帧", at);
    }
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
    ambiguous = false;
    unsupported = false;
    state.anchorReady = false;
    state.nowMs = now();
    Object.assign(state, createSeries(WAITING_ANCHOR));
    Object.assign(state.client, createSeries(WAITING_FRAME));
    Object.assign(state.display, createSeries(WAITING_FRAME));
  }

  function dispose() {
    reset();
    disposed = true;
  }

  return { state, acceptAnchor, sample, tick, suspend, setUnsupported, reset, dispose };
}
