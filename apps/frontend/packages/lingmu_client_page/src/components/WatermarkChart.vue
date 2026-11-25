<script setup>
import { computed } from "vue";
import { MONITOR_STALE_MS } from "../performance_monitor.js";

const props = defineProps({
  series: { type: Object, required: true },
  title: { type: String, required: true },
  chartId: { type: String, required: true },
  nowMs: { type: Number, required: true },
  windowMs: { type: Number, default: 10000 }
});
const plot = { left: 48, top: 24, width: 256, height: 76 };
const capacity = computed(() => props.series.capacity);
const visiblePoints = computed(() => props.series.points.filter(point =>
  point.at >= props.nowMs - props.windowMs && point.at <= props.nowMs));
const validPoints = computed(() => visiblePoints.value.filter(point =>
  Number.isInteger(point.value) && point.value >= 0));
const yTicks = computed(() => capacity.value === null ? [] :
  [...new Set([0, 1 / 4, 1 / 2, 3 / 4, 1].map(fraction => Math.floor(capacity.value * fraction)))]);
const xTicks = computed(() => [1, 0.8, 0.6, 0.4, 0.2, 0].map(fraction => ({
  x: plot.left + (1 - fraction) * plot.width,
  label: fraction === 0 ? "现在" : `−${Math.round(props.windowMs * fraction / 1000)} s`
})));

function x(at) {
  return plot.left + (at - props.nowMs + props.windowMs) / props.windowMs * plot.width;
}

function y(value) {
  return plot.top + plot.height * (1 - value / (capacity.value || 1));
}

const path = computed(() => {
  const commands = [];
  let previous = null;
  for (const point of visiblePoints.value) {
    if (!Number.isInteger(point.value) || point.value < 0) {
      previous = null;
      continue;
    }
    const command = previous && point.at >= previous.at &&
      point.at - previous.at < MONITOR_STALE_MS ? "L" : "M";
    commands.push(`${command}${x(point.at).toFixed(2)},${y(point.value).toFixed(2)}`);
    previous = point;
  }
  return commands.join(" ");
});
const latestLabel = computed(() => `${props.series.latestSize ?? "—"} / ${capacity.value ?? "—"}`);
</script>

<template>
  <section class="watermark-panel" :aria-labelledby="`${chartId}-heading`">
    <div class="watermark-heading-row">
      <h3 :id="`${chartId}-heading`">{{ title }}</h3>
      <strong :id="`${chartId}-latest`" :aria-label="`当前水位与容量：${latestLabel}`">{{ latestLabel }}</strong>
    </div>
    <svg :id="chartId" viewBox="0 0 320 128" role="img"
      :aria-labelledby="`${chartId}-title ${chartId}-description`">
      <title :id="`${chartId}-title`">最近 {{ windowMs / 1000 }} 秒的{{ title }}水位</title>
      <desc :id="`${chartId}-description`">
        横轴为距现在的秒数，纵轴从零到容量。当前水位与容量：{{ latestLabel }}。缺失样本处断线。
      </desc>
      <text x="8" y="16" class="axis-label">条目</text>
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
      <path :d="path" class="watermark-line" />
      <circle v-if="series.latestSize !== null" :cx="x(series.latestAt)" :cy="y(series.latestSize)"
        r="3" class="watermark-dot"><title>{{ latestLabel }}</title></circle>
      <text v-if="validPoints.length === 0" :x="plot.left + plot.width / 2"
        :y="plot.top + plot.height / 2" text-anchor="middle" class="empty-label">等待有效水位样本</text>
    </svg>
  </section>
</template>

<style scoped>
.watermark-panel { container-type: inline-size; }
.watermark-heading-row { display: flex; align-items: baseline; justify-content: space-between; gap: 4px 8px; flex-wrap: wrap; margin-bottom: 4px; }
.watermark-heading-row h3 { margin: 0; font-size: 1rem; }
.watermark-heading-row strong { color: #1763a6; font-size: 1.05rem; font-variant-numeric: tabular-nums; }
svg { display: block; width: 100%; background: #fafbfc; border: 1px solid #ddd; box-sizing: border-box; }
.grid-line { stroke: #e2e6ea; stroke-width: 1; }
.axis-label { font-size: 13px; fill: #555; }
.watermark-line { fill: none; stroke: #1763a6; stroke-width: 2; stroke-linejoin: round; stroke-linecap: round; }
.watermark-dot { fill: #1763a6; }
.empty-label { font-size: 14px; fill: #666; }
@container (max-width: 240px) {
  .axis-label { font-size: 16px; }
  .empty-label { font-size: 18px; }
}
</style>
