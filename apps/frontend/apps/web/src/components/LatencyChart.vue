<script setup>
import { computed } from "vue";

const props = defineProps({
  series: { type: Object, required: true },
  title: { type: String, required: true },
  description: { type: String, required: true },
  metricId: { type: String, required: true },
  nowMs: { type: Number, required: true },
  windowMs: { type: Number, required: true }
});
const plot = { left: 48, top: 24, width: 256, height: 76 };
const visiblePoints = computed(() => props.series.points.filter(point =>
  Number.isFinite(point.at) && point.at >= props.nowMs - props.windowMs &&
  point.at <= props.nowMs));
const validPoints = computed(() => visiblePoints.value.filter(point =>
  Number.isFinite(point.value) && point.value >= 0));
const scale = computed(() => {
  const maximum = Math.max(20, ...validPoints.value.map(point => point.value * 1.1));
  const magnitude = 10 ** Math.floor(Math.log10(maximum / 4));
  const step = [1, 2, 5, 10].find(value => value * magnitude >= maximum / 4) * magnitude;
  return { step, maximum: Math.ceil(maximum / step) * step };
});
const yTicks = computed(() => Array.from(
  { length: Math.round(scale.value.maximum / scale.value.step) + 1 },
  (_, index) => index * scale.value.step
));
const xTicks = computed(() => [1, 0.8, 0.6, 0.4, 0.2, 0].map(fraction => ({
  x: plot.left + (1 - fraction) * plot.width,
  label: fraction === 0 ? "现在" : `−${Math.round(props.windowMs * fraction / 1000)} s`
})));

function x(at) {
  return plot.left + (at - props.nowMs + props.windowMs) / props.windowMs * plot.width;
}

function y(value) {
  return plot.top + plot.height * (1 - value / scale.value.maximum);
}

const path = computed(() => {
  const commands = [];
  let previous = null;
  for (const point of visiblePoints.value) {
    if (!Number.isFinite(point.value) || point.value < 0) {
      previous = null;
      continue;
    }

    const command = previous && point.at > previous.at && point.at - previous.at <= 500 ? "L" : "M";
    commands.push(`${command}${x(point.at).toFixed(2)},${y(point.value).toFixed(2)}`);
    previous = point;
  }
  return commands.join(" ");
});
const lastPoint = computed(() => validPoints.value.at(-1));
const latestLabel = computed(() => Number.isFinite(props.series.latestMs) && props.series.latestMs >= 0 ?
  `${props.series.latestMs.toFixed(1)} ms` : "—");
</script>

<template>
  <section class="latency-panel" :aria-labelledby="`${metricId}-heading`">
    <div class="latency-heading-row">
      <h3 :id="`${metricId}-heading`">{{ title }}</h3>
      <strong :id="`video-${metricId}`" :aria-label="`最新${title} ${latestLabel}`">{{ latestLabel }}</strong>
    </div>
    <svg :id="`${metricId}-chart`" viewBox="0 0 320 128" role="img"
      :aria-labelledby="`${metricId}-chart-title`" :aria-describedby="`${metricId}-chart-description`">
      <title :id="`${metricId}-chart-title`">最近 {{ windowMs / 1000 }} 秒的{{ title }}</title>
      <desc :id="`${metricId}-chart-description`">
        横轴为距现在的秒数，纵轴为延迟毫秒。最新延迟：{{ latestLabel }}。无有效样本时曲线留空。
      </desc>
      <text x="8" y="16" class="axis-label">ms</text>
      <g v-for="tick in yTicks" :key="tick">
        <line :x1="plot.left" :y1="y(tick)" :x2="plot.left + plot.width" :y2="y(tick)"
          class="grid-line" />
        <text :x="plot.left - 8" :y="y(tick) + 4" text-anchor="end" class="axis-label">{{ tick }}</text>
      </g>
      <g v-for="tick in xTicks" :key="tick.label">
        <line :x1="tick.x" :y1="plot.top" :x2="tick.x" :y2="plot.top + plot.height"
          class="grid-line" />
        <text :x="tick.x" :y="plot.top + plot.height + 18"
          :text-anchor="tick.label === '现在' ? 'end' : 'middle'" class="axis-label">{{ tick.label }}</text>
      </g>
      <path :d="path" class="latency-line" />
      <circle v-if="lastPoint" :cx="x(lastPoint.at)" :cy="y(lastPoint.value)" r="3"
        class="latency-dot">
        <title>{{ lastPoint.value.toFixed(1) }} ms</title>
      </circle>
      <text v-if="validPoints.length === 0" :x="plot.left + plot.width / 2"
        :y="plot.top + plot.height / 2" text-anchor="middle" class="empty-label">等待有效延迟样本</text>
    </svg>
    <p :id="`video-${metricId}-state`" class="latency-state" role="status">{{ series.status }}</p>
    <p class="latency-note">{{ description }}</p>
  </section>
</template>

<style scoped>
.latency-panel { container-type: inline-size; }
.latency-heading-row { display: flex; align-items: baseline; justify-content: space-between; gap: 4px 8px; flex-wrap: wrap; margin-bottom: 4px; }
.latency-heading-row h3 { margin: 0; font-size: 1rem; }
.latency-heading-row strong { font-size: 1.05rem; color: #1763a6; font-variant-numeric: tabular-nums; }
.latency-state { margin: 4px 0; color: #555; font-size: 0.9rem; }
svg { display: block; width: 100%; background: #fafbfc; border: 1px solid #ddd; box-sizing: border-box; }
.grid-line { stroke: #e2e6ea; stroke-width: 1; }
.axis-label { font-size: 13px; fill: #555; }
.latency-line { fill: none; stroke: #1763a6; stroke-width: 2; stroke-linejoin: round; stroke-linecap: round; }
.latency-dot { fill: #1763a6; }
.empty-label { font-size: 14px; fill: #666; }
.latency-note { color: #666; font-size: 0.8rem; line-height: 1.4; margin: 4px 0 0; }
@container (max-width: 240px) {
  .axis-label { font-size: 16px; }
  .empty-label { font-size: 18px; }
}
</style>
