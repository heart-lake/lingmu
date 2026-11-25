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
  <div class="control-actions">
    <div class="control-modes" role="group" aria-label="云台模式">
      <button id="mode-auto" type="button" :disabled="!panel.state.connected"
        :aria-pressed="panel.state.mode === 'AUTO'" @click="panel.requestMode('auto')">AUTO</button>
      <button id="mode-manual" type="button" :disabled="!panel.state.connected"
        :aria-pressed="panel.state.mode === 'MANUAL'" @click="panel.requestMode('manual')">MANUAL</button>
    </div>
    <button id="control-stop" type="button" class="control-stop" :disabled="!panel.state.connected"
      @click="panel.stop">停止</button>
  </div>
  <div class="joystick-control">
    <h3>手动摇杆</h3>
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
    <p id="joystick-help">
      {{ panel.state.padEnabled ? "松开归零，方向键可微调。" : "切换到 MANUAL 后可操作。" }}
    </p>
    <dl class="joystick-values">
      <div>
        <dt>水平指令</dt>
        <dd>
          <span id="joystick-pan-velocity">{{ (panel.state.joystickX * MANUAL_MAX_SPEED_DEG_S).toFixed(1) }}</span>
          <span class="velocity-unit">°/s</span>
        </dd>
      </div>
      <div>
        <dt>俯仰指令</dt>
        <dd>
          <span id="joystick-tilt-velocity">{{ (panel.state.joystickY * MANUAL_MAX_SPEED_DEG_S).toFixed(1) }}</span>
          <span class="velocity-unit">°/s</span>
        </dd>
      </div>
    </dl>
    <p id="joystick-range">指令范围 ±{{ MANUAL_MAX_SPEED_DEG_S }}°/s</p>
  </div>
  <p v-show="panel.state.connected" id="control-command-status" role="status">{{ panel.state.status }}</p>
</template>

<style scoped>
.control-actions,
.control-modes {
  display: grid;
}

.control-actions {
  grid-template-columns: minmax(0, 1fr) minmax(3.25rem, 4.5rem);
  gap: 12px;
}

.control-modes {
  grid-template-columns: repeat(2, minmax(0, 1fr));
  padding: 2px;
  border: 1px solid var(--console-border);
  border-radius: 8px;
  background: var(--console-subtle);
}

.control-actions button {
  min-height: 42px;
  border: 0;
  border-radius: 6px;
  padding: 4px;
  color: var(--console-ink);
  background: transparent;
  font: inherit;
  font-size: 0.875rem;
  font-weight: 650;
}

.control-actions button:disabled {
  opacity: 0.55;
}

.control-modes button {
  min-height: 36px;
}

.control-modes button[aria-pressed="true"] {
  color: var(--console-accent-ink);
  background: var(--console-accent-soft);
}

.control-actions .control-stop {
  color: #fff;
  background: var(--console-danger);
}

.joystick-control {
  margin-top: 20px;
  padding-top: 14px;
  border-top: 1px solid var(--console-border);
}

.joystick-control h3 {
  margin: 0 0 12px;
  font-size: 1rem;
  font-weight: 650;
}

.joystick {
  position: relative;
  width: min(172px, 100%);
  aspect-ratio: 1;
  margin-inline: auto;
  border-radius: 50%;
  background: radial-gradient(circle, var(--console-surface) 0%, var(--console-subtle) 70%, var(--console-accent-soft) 100%);
  box-shadow: inset 0 0 0 1px var(--console-border);
  cursor: grab;
  touch-action: none;
  user-select: none;
}

.joystick::before,
.joystick::after {
  content: "";
  position: absolute;
  pointer-events: none;
}

.joystick::before {
  inset: 14%;
  border: 1px solid var(--console-border);
  border-radius: 50%;
}

.joystick::after {
  inset: 14%;
  background:
    linear-gradient(var(--console-border), var(--console-border)) center / 1px 100% no-repeat,
    linear-gradient(var(--console-border), var(--console-border)) center / 100% 1px no-repeat;
}

.joystick:focus-visible {
  outline: 3px solid var(--console-accent);
  outline-offset: 4px;
}

.joystick.dragging {
  cursor: grabbing;
}

.joystick.disabled {
  opacity: 0.55;
  cursor: not-allowed;
}

.joystick-direction {
  position: absolute;
  color: var(--console-secondary);
  font-size: 0.8125rem;
  line-height: 1;
  pointer-events: none;
}

.joystick-direction.up {
  top: 7%;
  left: 50%;
  transform: translateX(-50%);
}

.joystick-direction.right {
  top: 50%;
  right: 6%;
  transform: translateY(-50%);
}

.joystick-direction.down {
  bottom: 7%;
  left: 50%;
  transform: translateX(-50%);
}

.joystick-direction.left {
  top: 50%;
  left: 6%;
  transform: translateY(-50%);
}

.joystick-thumb {
  position: absolute;
  z-index: 1;
  width: 20%;
  aspect-ratio: 1;
  border-radius: 50%;
  transform: translate(-50%, -50%);
  background: var(--console-accent);
  box-shadow: inset 0 0 0 5px var(--console-accent), inset 0 0 0 6px #ffffff66;
  pointer-events: none;
}

.joystick.dragging .joystick-thumb {
  background: var(--console-accent-ink);
}

#joystick-help,
#joystick-range,
#control-command-status,
.joystick-values dt,
.velocity-unit {
  color: var(--console-secondary);
  font-size: 0.875rem;
}

#joystick-help {
  margin: 10px 0 0;
  text-align: center;
}

.joystick-values {
  display: grid;
  grid-template-columns: repeat(2, minmax(0, 1fr));
  gap: 16px;
  margin: 16px 0 0;
  padding-top: 12px;
  border-top: 1px solid var(--console-border);
  font-variant-numeric: tabular-nums;
}

.joystick-values dd {
  margin: 2px 0 0;
  font-size: 1.625rem;
  font-weight: 700;
  line-height: 1.2;
}

.velocity-unit {
  margin-inline-start: 5px;
  font-weight: 500;
}

#joystick-range,
#control-command-status {
  margin: 10px 0 0;
}
</style>
