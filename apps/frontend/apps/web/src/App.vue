<script setup>
import { onBeforeUnmount, onMounted, ref } from "vue";
import ControlPanel from "./components/ControlPanel.vue";
import TuningPanel from "./components/TuningPanel.vue";
import LatencyChart from "./components/LatencyChart.vue";
import WatermarkChart from "./components/WatermarkChart.vue";
import { BUFFER_TYPES } from "./performance_monitor.js";
import { createConsoleSession } from "./session.js";

const video = ref(null);
const session = createConsoleSession();
const { state, controlPanel, tuningPanel, clockSync, videoLatency, performanceMonitor } = session;

onMounted(() => session.mount(video.value));
onBeforeUnmount(() => session.dispose());
</script>

<template>
  <main class="console-layout">
    <div>
      <button id="start-preview" type="button" :disabled="state.connection.disabled"
        @click="session.connect()">连接设备</button>
      <p>WebRTC 连接状态：<span id="connection-state">{{ state.connection.status }}</span></p>
      <p>画面状态：<span id="video-state">{{ state.videoState }}</span></p>
      <p>画面统计：<span id="video-stats">{{ state.videoStats }}</span></p>
      <p>校时状态：<span id="clock-sync-state">{{ clockSync.state.status }}</span>
        <span v-if="clockSync.state.valid">
          ，估计偏移 {{ clockSync.state.offsetMs.toFixed(3) }} ms，
          空包下行延迟 {{ clockSync.state.emptyPacketDownlinkMs.toFixed(3) }} ms
        </span>
      </p>
      <div class="video-frame">
        <video id="video" ref="video" controls autoplay playsinline muted width="640" height="480"></video>
      </div>

      <section class="control-panel">
        <h2>云台控制</h2>
        <p>control 通道状态：<span id="control-state">{{ state.controlState }}</span></p>
        <ControlPanel :panel="controlPanel" />
      </section>

      <TuningPanel :panel="tuningPanel" />

      <pre id="output">{{ state.output }}</pre>
      <details>
        <summary>收到的 SDP offer</summary>
        <pre id="offer">{{ state.connection.offer }}</pre>
      </details>
      <details>
        <summary>发送的 SDP answer</summary>
        <pre id="answer">{{ state.connection.answer }}</pre>
      </details>
    </div>

    <section class="performance-panel" aria-labelledby="performance-heading">
      <h2 id="performance-heading">性能监控</h2>
      <p id="performance-state" role="status">{{ performanceMonitor.state.status }}</p>
      <p>最近 30 秒的水位 / 容量；缺失样本处断线，超时或断开后不显示当前水位。</p>
      <p>帧水位包含任一消费者尚未处理完的帧；其他水位表示等待取出的条目数。</p>
      <div class="chart-grid">
        <LatencyChart :state="videoLatency.state" />
        <WatermarkChart v-for="buffer in BUFFER_TYPES" :key="buffer.key"
          :series="performanceMonitor.state.buffers[buffer.key]" :title="buffer.title"
          :chart-id="`watermark-${buffer.key}`" :now-ms="performanceMonitor.state.nowMs"
          :window-ms="performanceMonitor.state.windowMs" />
      </div>
    </section>
  </main>
</template>
