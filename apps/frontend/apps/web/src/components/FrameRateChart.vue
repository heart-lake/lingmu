<script setup>
import { computed } from "vue";

const props = defineProps({
  series: { type: Object, required: true },
  title: { type: String, required: true },
  chartId: { type: String, required: true },
  description: { type: String, required: true },
  nowMs: { type: Number, required: true },
  windowMs: { type: Number, required: true }
});
const plot = { left: 48, top: 24, width: 256, height: 76 };

function hasRate(value) {
  return Number.isFinite(value) && value >= 0;
}

function formatRate(value) {
  return `${value.toFixed(1)} FPS`;
}

const visiblePoints = computed(() => props.series.points.filter(point =>
  point.at >= props.nowMs - props.windowMs && point.at <= props.nowMs));
const validPoints = computed(() => visiblePoints.value.filter(point => hasRate(point.value)));
const yTicks = computed(() => {
  const top = Math.max(4, ...validPoints.value.map(point => point.value * 1.1));
  const magnitude = 10 ** Math.floor(Math.log10(top / 4));
  const step = [1, 2, 5, 10].find(value => value * magnitude >= top / 4) * magnitude;
  return Array.from({ length: Math.ceil(top / step) + 1 }, (_, index) => index * step);
});
const xTicks = computed(() => [1, 0.8, 0.6, 0.4, 0.2, 0].map(fraction => ({
  x: plot.left + (1 - fraction) * plot.width,
  label: fraction === 0 ? "现在" : `−${Math.round(props.windowMs * fraction / 1000)} s`
})));
const latest = computed(() => hasRate(props.series.latestValue) ? formatRate(props.series.latestValue) : "—");

function x(at) {
  return plot.left + (at - props.nowMs + props.windowMs) / props.windowMs * plot.width;
}

function y(value) {
  return plot.top + plot.height * (1 - value / yTicks.value.at(-1));
}

const path = computed(() => {
  const commands = [];
  let command = "M";
  for (const point of visiblePoints.value) {
    if (hasRate(point.value)) {
      commands.push(`${command}${x(point.at).toFixed(2)},${y(point.value).toFixed(2)}`);
      command = "L";
    } else {
      command = "M";
    }
  }
  return commands.join(" ");
});
</script>

<template>
  <section class="frame-rate-panel" :aria-labelledby="`${chartId}-heading`">
    <div class="frame-rate-heading">
      <h3 :id="`${chartId}-heading`">{{ title }}</h3>
      <strong :id="`${chartId}-latest`" :aria-label="`最新${title} ${latest}`">{{ latest }}</strong>
    </div>
    <svg :id="chartId" viewBox="0 0 320 128" role="img"
      :aria-labelledby="`${chartId}-title`" :aria-describedby="`${chartId}-description`">
      <title :id="`${chartId}-title`">最近 {{ windowMs / 1000 }} 秒的{{ title }}</title>
      <desc :id="`${chartId}-description`">{{ description }} 横轴为距现在的秒数，纵轴为每秒帧数。</desc>
      <text x="8" y="16" class="axis-label">FPS</text>
      <g v-for="tick in yTicks" :key="tick">
        <line :x1="plot.left" :y1="y(tick)" :x2="plot.left + plot.width" :y2="y(tick)" class="grid-line" />
        <text :x="plot.left - 8" :y="y(tick) + 4" text-anchor="end" class="axis-label">{{ tick }}</text>
      </g>
      <g v-for="tick in xTicks" :key="tick.label">
        <line :x1="tick.x" :y1="plot.top" :x2="tick.x" :y2="plot.top + plot.height" class="grid-line" />
        <text :x="tick.x" :y="plot.top + plot.height + 18"
          :text-anchor="tick.label === '现在' ? 'end' : 'middle'" class="axis-label">{{ tick.label }}</text>
      </g>
      <path :d="path" class="frame-rate-line" />
      <circle v-for="point in validPoints" :key="point.at" :cx="x(point.at)" :cy="y(point.value)"
        r="2" class="frame-rate-dot"><title>{{ formatRate(point.value) }}</title></circle>
      <text v-if="validPoints.length === 0" :x="plot.left + plot.width / 2"
        :y="plot.top + plot.height / 2" text-anchor="middle" class="empty-label">等待帧率样本</text>
    </svg>
  </section>
</template>

<style scoped>
.frame-rate-panel { container-type: inline-size; }
.frame-rate-heading { display: flex; align-items: baseline; justify-content: space-between; gap: 4px 8px; flex-wrap: wrap; margin-bottom: 4px; }
.frame-rate-heading h3 { margin: 0; font-size: 1rem; }
.frame-rate-heading strong { color: #1763a6; font-size: 1.05rem; font-variant-numeric: tabular-nums; }
svg { display: block; width: 100%; background: #fafbfc; border: 1px solid #ddd; box-sizing: border-box; }
.grid-line { stroke: #e2e6ea; stroke-width: 1; }
.axis-label { font-size: 13px; fill: #555; }
.frame-rate-line { fill: none; stroke: #1763a6; stroke-width: 2; stroke-linejoin: round; stroke-linecap: round; }
.frame-rate-dot { fill: #1763a6; }
.empty-label { font-size: 14px; fill: #666; }
@container (max-width: 240px) {
  .axis-label { font-size: 16px; }
  .empty-label { font-size: 18px; }
}
</style>
