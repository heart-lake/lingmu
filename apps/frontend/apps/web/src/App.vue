<script setup>
import { onBeforeUnmount, onMounted, ref } from "vue";
import ControlPanel from "./components/ControlPanel.vue";
import TuningPanel from "./components/TuningPanel.vue";
import LatencyChart from "./components/LatencyChart.vue";
import { createConsoleSession } from "./session.js";

const video = ref(null);
const canvas = ref(null);
const session = createConsoleSession();
const { state, controlPanel, tuningPanel, clockSync, videoLatency } = session;

onMounted(() => session.mount(video.value, canvas.value));
onBeforeUnmount(() => session.dispose());
</script>

<template>
  <button id="start-preview" type="button" :disabled="state.video.disabled"
    @click="session.connect('video')">开始预览</button>
  <p>WebRTC 连接状态：<span id="connection-state">{{ state.video.status }}</span></p>
  <p>画面状态：<span id="video-state">{{ state.videoState }}</span></p>
  <p>画面统计：<span id="video-stats">{{ state.videoStats }}</span></p>
  <p>校时状态：<span id="clock-sync-state">{{ clockSync.state.status }}</span>
    <span v-if="clockSync.state.valid">
      ，估计偏移 {{ clockSync.state.offsetMs.toFixed(3) }} ms，
      采样 RTT {{ clockSync.state.roundTripMs.toFixed(3) }} ms
    </span>
  </p>
  <div class="video-frame">
    <video id="video" ref="video" controls autoplay playsinline muted width="640" height="480"></video>
    <canvas id="detection-overlay" ref="canvas" width="640" height="480"></canvas>
  </div>

  <LatencyChart :state="videoLatency.state" />

  <section class="control-panel">
    <h2>云台控制</h2>
    <p>
      <button id="connect-controller" type="button" :disabled="state.controller.disabled"
        @click="session.connect('controller')">连接 controller</button>
      controller WebRTC 连接状态：
      <span id="controller-connection-state">{{ state.controller.status }}</span>
    </p>
    <p>control 通道状态：<span id="control-state">{{ state.controlState }}</span></p>
    <ControlPanel :panel="controlPanel" />
  </section>

  <TuningPanel :panel="tuningPanel" />

  <pre id="output">{{ state.output }}</pre>
  <details>
    <summary>收到的 SDP offer</summary>
    <pre id="offer">{{ state.video.offer }}</pre>
  </details>
  <details>
    <summary>发送的 SDP answer</summary>
    <pre id="answer">{{ state.video.answer }}</pre>
  </details>
  <details>
    <summary>controller 的 SDP offer / answer</summary>
    <pre id="controller-offer">{{ state.controller.offer }}</pre>
    <pre id="controller-answer">{{ state.controller.answer }}</pre>
  </details>
</template>
