import { reactive } from "vue";

const SAMPLE_INTERVAL_MS = 1000;
const VIDEO_STALE_MS = 2000;
const MAX_POINTS = 61;

function createSeries() {
  return { latestValue: null, latestAt: null, points: [] };
}

export function createFrameRates({ now = () => performance.now() } = {}) {
  const state = reactive({
    windowMs: 30000, nowMs: now(),
    series: { video: createSeries(), inference: createSeries() }
  });
  const sources = {
    video: { baseline: null, last: null },
    inference: { baseline: null, last: null }
  };
  let disposed = false;

  function advance(at) {
    state.nowMs = Math.max(state.nowMs, at);
    const cutoff = state.nowMs - state.windowMs;
    for (const series of Object.values(state.series)) {
      let remove = 0;
      while (remove < series.points.length && series.points[remove].at < cutoff)
        ++remove;
      if (remove)
        series.points.splice(0, remove);
    }
  }

  function append(series, value) {
    series.points.push({ at: state.nowMs, value });
    if (series.points.length > MAX_POINTS)
      series.points.shift();
  }

  function suspend(key, at) {
    if (disposed)
      return;
    const source = sources[key];
    const series = state.series[key];
    source.baseline = null;
    source.last = null;
    series.latestValue = null;
    series.latestAt = null;
    if (series.points.length && series.points.at(-1).value !== null) {
      advance(at);
      if (series.points.length)
        append(series, null);
    }
  }

  function observe(key, count, timeMs, at) {
    if (disposed)
      return;
    if (!Number.isSafeInteger(count) || count < 0) {
      suspend(key, at);
      return;
    }
    const source = sources[key];
    if (source.last && (count < source.last.count || timeMs < source.last.timeMs))
      suspend(key, at);
    source.last = { count, timeMs, at };
    source.baseline ??= source.last;

    const elapsed = timeMs - source.baseline.timeMs;
    if (elapsed < SAMPLE_INTERVAL_MS)
      return;
    const fps = (count - source.baseline.count) * 1000 / elapsed;
    source.baseline = source.last;
    advance(at);
    const series = state.series[key];
    series.latestValue = fps;
    series.latestAt = state.nowMs;
    append(series, fps);
  }

  function tick(at = now()) {
    if (disposed)
      return;
    advance(at);
    if (sources.video.last && at - sources.video.last.at >= VIDEO_STALE_MS)
      suspend("video", at);
  }

  function observeVideo(count, at = now()) {
    if (sources.video.last && at - sources.video.last.at >= VIDEO_STALE_MS)
      suspend("video", at);
    observe("video", count, at, at);
  }

  function observeInference(count, timestampUs, at) {
    observe("inference", count, timestampUs / 1000, at);
  }

  function dispose() {
    state.series.video = createSeries();
    state.series.inference = createSeries();
    disposed = true;
  }

  return {
    state, tick, observeVideo, observeInference, dispose,
    suspendVideo: (at = now()) => suspend("video", at),
    suspendInference: (at = now()) => suspend("inference", at)
  };
}
