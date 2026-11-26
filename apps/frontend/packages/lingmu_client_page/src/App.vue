<script setup>
import { computed, onBeforeUnmount, onMounted, ref } from "vue";
import ControlPanel from "./components/ControlPanel.vue";
import TuningPanel from "./components/TuningPanel.vue";
import FrameRateChart from "./components/FrameRateChart.vue";
import LatencyChart from "./components/LatencyChart.vue";
import WatermarkChart from "./components/WatermarkChart.vue";
import { createConsoleSession } from "./session.js";

const sections = [
  { id: "live", label: "实时操控" },
  { id: "performance", label: "性能监控" },
  { id: "tuning", label: "在线调参" },
  { id: "diagnostics", label: "连接诊断" }
];
const connectionLabels = {
  new: "等待协商", connecting: "连接中", connected: "已连接",
  disconnected: "已断开", failed: "连接失败", closed: "已关闭"
};
const controlLabels = {
  connecting: "连接中", open: "已连接", closing: "关闭中", closed: "已关闭"
};
const clockLabels = {
  waiting: "等待同步", sampling: "同步中", confirming: "同步中",
  complete: "已同步", failed: "同步失败"
};

const activeSection = ref("live");
const video = ref(null);
const videoFrame = ref(null);
const videoSize = ref(null);
const videoFrameSize = ref(null);
let videoFrameObserver;

const session = createConsoleSession({ controlKeyboardEnabled: () => activeSection.value === "live" });
const { state, controlPanel, tuningPanel, clockSync, videoLatency, performanceMonitor, frameRates } = session;
const { chartTypes: watermarkChartTypes } = performanceMonitor;

const videoDimensions = computed(() => videoSize.value && `${videoSize.value.width} × ${videoSize.value.height}`);
const detectionLayerStyle = computed(() => {
  const source = videoSize.value;
  const frame = videoFrameSize.value;
  if (!source || !frame?.width || !frame.height)
    return null;

  const scale = Math.min(frame.width / source.width, frame.height / source.height);
  return { width: `${source.width * scale}px`, height: `${source.height * scale}px` };
});
const detectionBoxes = computed(() => {
  const detection = state.detection;
  if (!detection)
    return [];

  const { image_width: width, image_height: height, boxes } = detection;
  return boxes.map(({ left, top, right, bottom, score }) => ({
    style: {
      "--detection-left": `${left / width * 100}%`,
      "--detection-top": `${top / height * 100}%`,
      "--detection-width": `${(right - left) / width * 100}%`,
      "--detection-height": `${(bottom - top) / height * 100}%`
    },
    confidence: `${(score * 100).toFixed(1)}%`
  }));
});

const connectionText = computed(() => connectionLabels[state.connection.status] ?? state.connection.status);
const controlText = computed(() => controlLabels[state.controlState] ?? state.controlState);
const clockText = computed(() => clockLabels[clockSync.state.phase]);
const liveMetrics = computed(() => [
  { label: "视频帧率", unit: "FPS", value: frameRates.state.series.video.latestValue },
  { label: "推理帧率", unit: "FPS", value: frameRates.state.series.inference.latestValue },
  { label: "采集到提交合成", unit: "ms", value: videoLatency.state.latestMs }
]);

function selectSection(id) {
  if (activeSection.value === "live" && id !== "live")
    controlPanel.releaseAll();
  activeSection.value = id;
}

function navigateSections(event) {
  const index = sections.findIndex(section => section.id === activeSection.value);
  const last = sections.length - 1;
  let next;
  switch (event.key) {
    case "ArrowLeft":
      next = index === 0 ? last : index - 1;
      break;
    case "ArrowRight":
      next = index === last ? 0 : index + 1;
      break;
    case "Home":
      next = 0;
      break;
    case "End":
      next = last;
      break;
    default:
      return;
  }
  event.preventDefault();
  selectSection(sections[next].id);
  event.currentTarget.querySelectorAll('[role="tab"]')[next].focus();
}

function updateVideoDimensions(event) {
  const { videoWidth, videoHeight } = event.currentTarget;
  videoSize.value = videoWidth && videoHeight ? { width: videoWidth, height: videoHeight } : null;
}

onMounted(() => {
  videoFrameObserver = new ResizeObserver(([entry]) => {
    const { width, height } = entry.contentRect;
    videoFrameSize.value = { width, height };
  });
  videoFrameObserver.observe(videoFrame.value);
  session.mount(video.value);
});
onBeforeUnmount(() => {
  videoFrameObserver.disconnect();
  session.dispose();
});
</script>

<template>
  <header class="console-header">
    <div class="console-shell">
      <div class="console-toolbar">
        <div class="console-brand">
          <h1>灵目</h1>
          <span>设备控制台</span>
        </div>
        <div class="console-connection">
          <span id="connection-state" class="console-status" role="status"
            :class="{ online: state.connection.status === 'connected', failed: state.connection.status === 'failed' }">
            WebRTC {{ connectionText }}
          </span>
          <button id="start-preview" type="button" class="connect-button" :disabled="state.connection.disabled"
            @click="session.connect()">连接设备</button>
        </div>
      </div>
      <div class="console-tabs" role="tablist" aria-label="控制台" @keydown="navigateSections">
        <button v-for="section in sections" :id="`tab-${section.id}`" :key="section.id" type="button" role="tab"
          :aria-controls="`panel-${section.id}`" :aria-selected="activeSection === section.id"
          :tabindex="activeSection === section.id ? 0 : -1"
          @click="selectSection(section.id)">{{ section.label }}</button>
      </div>
    </div>
  </header>

  <main class="console-shell console-content">
    <section v-show="activeSection === 'live'" id="panel-live" class="console-layout" role="tabpanel"
      aria-labelledby="tab-live">
      <section class="console-card video-panel" aria-labelledby="video-heading">
        <div class="console-card-heading">
          <h2 id="video-heading">实时画面</h2>
          <span v-if="videoDimensions" class="console-muted">{{ videoDimensions }}</span>
        </div>
        <div ref="videoFrame" class="video-frame">
          <video id="video" ref="video" controls autoplay playsinline muted
            @loadedmetadata="updateVideoDimensions" @resize="updateVideoDimensions" @emptied="videoSize = null">
          </video>
          <div v-if="detectionLayerStyle && detectionBoxes.length" class="video-detection-layer"
            :style="detectionLayerStyle" aria-hidden="true">
            <div v-for="(box, index) in detectionBoxes" :key="index" :style="box.style">
              <div class="video-detection-box"></div>
              <span class="video-detection-confidence">{{ box.confidence }}</span>
            </div>
          </div>
          <p v-if="!videoDimensions" class="video-placeholder">{{ state.videoState }}</p>
        </div>
        <dl class="live-metrics">
          <div v-for="metric in liveMetrics" :key="metric.label">
            <dt>{{ metric.label }}</dt>
            <dd>
              <template v-if="metric.value !== null">
                {{ metric.value.toFixed(1) }} <span>{{ metric.unit }}</span>
              </template>
              <template v-else>—</template>
            </dd>
          </div>
        </dl>
      </section>

      <div class="control-column">
        <section class="console-card" aria-labelledby="control-heading">
          <div class="console-card-heading">
            <h2 id="control-heading">云台控制</h2>
            <span id="control-state" class="console-status" :class="{ online: controlPanel.state.connected }">
              控制通道{{ controlText }}
            </span>
          </div>
          <ControlPanel :panel="controlPanel" />
        </section>
        <section class="console-card sync-card" aria-labelledby="sync-heading">
          <h2 id="sync-heading">时钟同步</h2>
          <span class="console-status" :class="{ online: clockSync.state.valid, failed: clockSync.state.phase === 'failed' }">
            {{ clockText }}
          </span>
        </section>
      </div>
    </section>

    <section v-show="activeSection === 'performance'" id="panel-performance" class="performance-panel"
      role="tabpanel" aria-labelledby="tab-performance" tabindex="0">
      <template v-if="activeSection === 'performance'">
        <div class="page-heading">
          <h2>性能监控</h2>
          <p id="performance-state" role="status">{{ performanceMonitor.state.status }}</p>
          <p>曲线显示最近 10 秒，缺失样本处断线。</p>
        </div>

        <section class="performance-group" aria-labelledby="frame-rates-heading">
          <h3 id="frame-rates-heading">帧率</h3>
          <p id="video-stats" class="console-muted">{{ state.videoStats }}</p>
          <div class="chart-grid">
            <FrameRateChart class="console-card chart-card" :series="frameRates.state.series.video" title="视频帧率"
              chart-id="video-fps-chart" description="按浏览器呈现的帧计数。"
              :now-ms="frameRates.state.nowMs" :window-ms="frameRates.state.windowMs" />
            <FrameRateChart class="console-card chart-card" :series="frameRates.state.series.inference" title="推理帧率"
              chart-id="inference-fps-chart" description="按 Edge 完成推理的帧计数。"
              :now-ms="frameRates.state.nowMs" :window-ms="frameRates.state.windowMs" />
          </div>
        </section>

        <section class="performance-group" aria-labelledby="latencies-heading">
          <h3 id="latencies-heading">视频延迟</h3>
          <p v-if="clockSync.state.valid" class="console-muted">
            校时估计偏移 {{ clockSync.state.offsetMs.toFixed(3) }} ms，空包下行延迟
            {{ clockSync.state.emptyPacketDownlinkMs.toFixed(3) }} ms
          </p>
          <div class="chart-grid">
            <LatencyChart class="console-card chart-card" :series="videoLatency.state" title="采集到提交合成的延迟"
              metric-id="latency" description="延迟估计受启动校时误差影响。"
              :now-ms="videoLatency.state.nowMs" :window-ms="videoLatency.state.windowMs" />
            <LatencyChart class="console-card chart-card" :series="videoLatency.state.client" title="客户端内延迟"
              metric-id="client-latency" description="从客户端收到该帧最后一个 RTP 包到浏览器提交合成的时间。"
              :now-ms="videoLatency.state.nowMs" :window-ms="videoLatency.state.windowMs" />
            <LatencyChart class="console-card chart-card" :series="videoLatency.state.display"
              title="提交合成到预计显示的延迟" metric-id="display-latency"
              description="显示时刻取自当前浏览器对该帧可见时间的预测。"
              :now-ms="videoLatency.state.nowMs" :window-ms="videoLatency.state.windowMs" />
          </div>
        </section>

        <section class="performance-group" aria-labelledby="watermarks-heading">
          <h3 id="watermarks-heading">缓冲区水位</h3>
          <p class="console-muted">帧水位表示对应消费者尚未处理完的帧数，其他水位表示等待取出的条目数。</p>
          <div class="chart-grid">
            <WatermarkChart v-for="buffer in watermarkChartTypes" :key="buffer.key"
              class="console-card chart-card" :series="performanceMonitor.state.buffers[buffer.key]" :title="buffer.title"
              :chart-id="`watermark-${buffer.key}`" :now-ms="performanceMonitor.state.nowMs"
              :window-ms="performanceMonitor.state.windowMs" />
          </div>
        </section>
      </template>
    </section>

    <section v-show="activeSection === 'tuning'" id="panel-tuning" class="tuning-view" role="tabpanel"
      aria-labelledby="tab-tuning">
      <TuningPanel :panel="tuningPanel" />
    </section>

    <section v-show="activeSection === 'diagnostics'" id="panel-diagnostics" class="diagnostics-layout" role="tabpanel"
      aria-labelledby="tab-diagnostics">
      <section class="console-card" aria-labelledby="connection-heading">
        <h2 id="connection-heading">连接状态</h2>
        <dl class="diagnostic-states">
          <div><dt>WebRTC</dt><dd>{{ connectionText }}</dd></div>
          <div><dt>视频接收</dt><dd id="video-state">{{ state.videoState }}</dd></div>
          <div><dt>控制通道</dt><dd>{{ controlText }}</dd></div>
          <div><dt>时钟同步</dt><dd id="clock-sync-state">{{ clockSync.state.status }}</dd></div>
        </dl>
      </section>
      <section class="console-card" aria-labelledby="log-heading">
        <h2 id="log-heading">连接日志</h2>
        <pre id="output" tabindex="0" aria-labelledby="log-heading">{{ state.output || "暂无连接日志" }}</pre>
      </section>
    </section>
  </main>
</template>
