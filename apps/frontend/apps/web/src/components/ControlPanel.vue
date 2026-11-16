<script setup>
import { onBeforeUnmount, ref, watch } from "vue";
import { MANUAL_MAX_SPEED_DEG_S } from "../control.js";

const props = defineProps({
  panel: { type: Object, required: true }
});

const joystick = ref(null);
let pointerId = null;

function releaseCapture() {
  const capturedId = pointerId;
  pointerId = null;
  if (capturedId !== null && joystick.value?.hasPointerCapture(capturedId))
    joystick.value.releasePointerCapture(capturedId);
}

function updateJoystick(event) {
  const bounds = joystick.value.getBoundingClientRect();
  // 摇杆头宽度为圆盘的 20%，中心的最大行程为圆盘半径的 80%。
  const radius = Math.min(bounds.width, bounds.height) * 0.4;
  if (radius <= 0)
    return;

  props.panel.setJoystick(
    (event.clientX - bounds.left - bounds.width / 2) / radius,
    (bounds.top + bounds.height / 2 - event.clientY) / radius
  );
}

function pointerDown(event) {
  if (!props.panel.state.padEnabled || pointerId !== null || event.button !== 0 || event.isPrimary === false)
    return;

  pointerId = event.pointerId;
  event.currentTarget.focus({ preventScroll: true });
  event.currentTarget.setPointerCapture(event.pointerId);
  updateJoystick(event);
}

function pointerMove(event) {
  if (event.pointerId !== pointerId)
    return;

  if (event.pointerType === "mouse" && !(event.buttons & 1)) {
    pointerRelease(event);
    return;
  }

  updateJoystick(event);
}

function pointerRelease(event) {
  if (event.pointerId !== pointerId)
    return;

  props.panel.releaseJoystick();
  releaseCapture();
}

watch(() => props.panel.state.joystickActive, active => {
  if (!active)
    releaseCapture();
}, { flush: "sync" });

onBeforeUnmount(() => {
  props.panel.releaseJoystick();
  releaseCapture();
});
</script>

<template>
  <p>
    模式：<span id="mode-state">{{ panel.state.mode || "未知" }}</span>；
    云台：<span id="gimbal-state">{{ panel.state.gimbalReady === null ? "未知" : panel.state.gimbalReady ? "就绪" : "未就绪" }}</span>；
    停止：<span id="stop-state">{{ panel.state.stopActive ? "是" : "否" }}</span>
  </p>
  <p>
    pan <span id="pan-velocity">{{ panel.state.panVelocity.toFixed(1) }}</span>°/s；
    tilt <span id="tilt-velocity">{{ panel.state.tiltVelocity.toFixed(1) }}</span>°/s；
    控制频率 <span id="control-rate">{{ panel.state.controlRate.toFixed(1) }}</span>Hz；
    检测 <span id="detection-count">{{ panel.state.detectionsReceived }}/{{ panel.state.detectionsAccepted }}</span>（接收/接纳）
  </p>
  <div class="mode-row">
    <button id="mode-auto" type="button" :disabled="!panel.state.connected"
      :class="{ active: panel.state.mode === 'AUTO' }" @click="panel.requestMode('auto')">AUTO</button>
    <button id="mode-manual" type="button" :disabled="!panel.state.connected"
      :class="{ active: panel.state.mode === 'MANUAL' }" @click="panel.requestMode('manual')">MANUAL</button>
    <button id="control-stop" type="button" class="stop" :disabled="!panel.state.connected"
      @click="panel.stop">停止</button>
  </div>
  <div class="joystick-control">
    <p id="joystick-help">360° 摇杆：离中心越远，角速度越大；松开归零。方向键可微调。</p>
    <div id="manual-joystick" ref="joystick" class="joystick" role="group"
      aria-label="手动控制摇杆，向右为水平正向，向上为竖直正向" aria-describedby="joystick-help joystick-range"
      :aria-disabled="!panel.state.padEnabled" :tabindex="panel.state.padEnabled ? 0 : -1"
      :class="{ dragging: panel.state.joystickActive, disabled: !panel.state.padEnabled }"
      @pointerdown.prevent="pointerDown" @pointermove.prevent="pointerMove"
      @pointerup="pointerRelease" @pointercancel="pointerRelease" @lostpointercapture="pointerRelease"
      @blur="panel.releaseJoystick" @contextmenu.prevent>
      <span class="joystick-direction up" aria-hidden="true">上</span>
      <span class="joystick-direction right" aria-hidden="true">右</span>
      <span class="joystick-direction down" aria-hidden="true">下</span>
      <span class="joystick-direction left" aria-hidden="true">左</span>
      <span class="joystick-thumb" aria-hidden="true"
        :style="{ left: `${50 + panel.state.joystickX * 40}%`, top: `${50 - panel.state.joystickY * 40}%` }"></span>
    </div>
    <p class="joystick-values">
      摇杆指令：水平 <span id="joystick-pan-velocity">{{ (panel.state.joystickX * MANUAL_MAX_SPEED_DEG_S).toFixed(1) }}</span>°/s；
      竖直 <span id="joystick-tilt-velocity">{{ (panel.state.joystickY * MANUAL_MAX_SPEED_DEG_S).toFixed(1) }}</span>°/s
    </p>
    <p id="joystick-range">水平、竖直分量范围均为 ±{{ MANUAL_MAX_SPEED_DEG_S }}°/s。</p>
    <p v-if="!panel.state.padEnabled" class="joystick-hint">连接控制通道并切换到 MANUAL 后可操作。</p>
  </div>
</template>

<style scoped>
.joystick-control { margin-top: 16px; }
.joystick {
  position: relative; width: min(240px, 100%); aspect-ratio: 1; border-radius: 50%;
  background: radial-gradient(circle, #fff 0 29%, #e7eef9 30% 31%, #f3f6fc 32% 68%, #e7eef9 69%);
  box-shadow: inset 0 0 0 2px #bdcce3; cursor: grab; touch-action: none; user-select: none;
}
.joystick::before, .joystick::after { content: ""; position: absolute; background: #cdd8e9; pointer-events: none; }
.joystick::before { left: 50%; top: 10%; width: 1px; height: 80%; }
.joystick::after { top: 50%; left: 10%; height: 1px; width: 80%; }
.joystick:focus-visible { outline: 3px solid #2f6fde; outline-offset: 4px; }
.joystick.dragging { cursor: grabbing; }
.joystick.disabled { opacity: 0.45; cursor: not-allowed; }
.joystick-direction { position: absolute; color: #52627a; font-size: 13px; pointer-events: none; }
.joystick-direction.up { top: 8px; left: 50%; transform: translateX(-50%); }
.joystick-direction.right { right: 10px; top: 50%; transform: translateY(-50%); }
.joystick-direction.down { bottom: 8px; left: 50%; transform: translateX(-50%); }
.joystick-direction.left { left: 10px; top: 50%; transform: translateY(-50%); }
.joystick-thumb {
  position: absolute; z-index: 1; width: 20%; aspect-ratio: 1; border-radius: 50%;
  transform: translate(-50%, -50%); background: #2f6fde; box-shadow: 0 2px 8px #234c8955;
  pointer-events: none;
}
.joystick.dragging .joystick-thumb { background: #1e54b5; box-shadow: 0 3px 12px #234c8980; }
.joystick-values { font-variant-numeric: tabular-nums; }
#joystick-range, .joystick-hint { color: #555; font-size: 0.9em; }
.active { background: #2f6fde; color: #fff; }
.stop { background: #c62828; color: #fff; }
</style>
