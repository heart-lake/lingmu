<script setup>
const props = defineProps({
  panel: { type: Object, required: true }
});

const directions = [
  { name: "up", label: "▲ 上" },
  { name: "left", label: "◀ 左" },
  { name: "down", label: "▼ 下" },
  { name: "right", label: "▶ 右" }
];

function pointerDown(direction, event) {
  if (!props.panel.state.padEnabled || event.button !== 0)
    return;

  event.currentTarget.setPointerCapture(event.pointerId);
  props.panel.press(direction);
}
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
  <div class="pad">
    <button v-for="direction in directions" :id="`move-${direction.name}`" :key="direction.name"
      type="button" :disabled="!panel.state.padEnabled"
      @pointerdown.prevent="pointerDown(direction.name, $event)"
      @pointerup="panel.release(direction.name)"
      @pointercancel="panel.release(direction.name)"
      @lostpointercapture="panel.release(direction.name)"
      @contextmenu.prevent>{{ direction.label }}</button>
  </div>
</template>

<style scoped>
.pad {
  display: grid; gap: 6px; width: max-content; margin-top: 8px;
  grid-template-columns: repeat(3, 76px); grid-template-rows: repeat(2, 56px);
}
.pad button { font-size: 16px; touch-action: none; user-select: none; }
#move-up { grid-column: 2; grid-row: 1; }
#move-left { grid-column: 1; grid-row: 2; }
#move-down { grid-column: 2; grid-row: 2; }
#move-right { grid-column: 3; grid-row: 2; }
.active { background: #2f6fde; color: #fff; }
.stop { background: #c62828; color: #fff; }
</style>
