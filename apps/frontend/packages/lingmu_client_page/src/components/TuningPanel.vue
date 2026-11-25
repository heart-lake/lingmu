<script setup>
defineProps({ panel: { type: Object, required: true } });

const axes = [
  { key: "pan", label: "pan（水平）" },
  { key: "tilt", label: "tilt（俯仰）" }
];
const fields = [
  { key: "kp", heading: "Kp（° / s / px）", label: "Kp" },
  { key: "deadzone_pixels", heading: "死区（px）", label: "死区（px）" },
  { key: "max_speed_deg_s", heading: "速度上限（° / s）", label: "速度上限（° / s）" }
];
</script>

<template>
  <section class="console-card tuning-panel" aria-labelledby="tuning-heading">
    <h2 id="tuning-heading">在线调参</h2>
    <p class="tuning-help">填写完整的两轴参数后发送。此处不读取设备当前参数，也不显示执行确认。</p>

    <div class="tuning-axes">
      <fieldset v-for="axis in axes" :key="axis.key" class="tuning-axis">
        <legend>{{ axis.label }}</legend>
        <div class="tuning-fields">
          <div v-for="field in fields" :key="field.key" class="tuning-field">
            <label :for="`${axis.key}-${field.key}`">{{ field.heading }}</label>
            <input
              :id="`${axis.key}-${field.key}`"
              type="number"
              step="any"
              required
              :value="panel.state.draft[axis.key][field.key]"
              :disabled="panel.state.applyDisabled"
              :min="panel.state.limits[field.key].min"
              :max="panel.state.limits[field.key].max"
              :aria-label="`${axis.key} ${field.label}`"
              :aria-invalid="Boolean(panel.state.errors[axis.key][field.key])"
              :aria-describedby="panel.state.errors[axis.key][field.key] ? `${axis.key}-${field.key}-error` : undefined"
              @input="panel.editParameter(axis.key, field.key, $event.target.value)"
            >
            <span
              v-if="panel.state.errors[axis.key][field.key]"
              :id="`${axis.key}-${field.key}-error`"
              class="tuning-error"
            >{{ panel.state.errors[axis.key][field.key] }}</span>
          </div>
        </div>
      </fieldset>
    </div>

    <div class="tuning-actions">
      <button
        id="apply-parameters"
        class="tuning-submit"
        type="button"
        :disabled="panel.state.applyDisabled"
        @click="panel.submitParameters()"
      >发送参数</button>
      <p id="tuning-status" role="status" aria-live="polite">{{ panel.state.status }}</p>
    </div>
  </section>
</template>

<style scoped>
.tuning-panel { container-type: inline-size; }
.tuning-panel h2 { margin: 0; font-size: 1.25rem; }
.tuning-help, #tuning-status { color: var(--console-secondary); }
.tuning-help { margin: 8px 0 20px; }

.tuning-axes { display: grid; gap: 16px; }
.tuning-axis {
  min-inline-size: 0;
  margin: 0;
  padding: 12px 16px 16px;
  border: 1px solid var(--console-border);
  border-radius: 8px;
}
.tuning-axis legend, .tuning-field label { font-weight: 600; }
.tuning-axis legend { padding: 0 6px; }
.tuning-fields {
  display: grid;
  grid-template-columns: repeat(3, minmax(0, 1fr));
  gap: 16px;
}
.tuning-field { display: grid; align-content: start; gap: 6px; }
.tuning-field label { color: var(--console-secondary); }
.tuning-field input {
  box-sizing: border-box;
  width: 100%;
  min-height: 40px;
  padding: 6px 10px;
  border: 1px solid var(--console-border);
  border-radius: 6px;
  background: var(--console-surface);
  color: var(--console-ink);
  font: inherit;
  font-variant-numeric: tabular-nums;
}
.tuning-field input[aria-invalid="true"] { border-color: var(--console-danger); }
.tuning-error { color: var(--console-error-ink); font-size: 0.875rem; }

.tuning-actions {
  display: flex;
  flex-wrap: wrap;
  align-items: center;
  gap: 10px 16px;
  margin-top: 20px;
}
.tuning-submit {
  min-height: 40px;
  padding: 6px 16px;
  border: 1px solid transparent;
  border-radius: 7px;
  background: var(--console-accent);
  color: white;
  font: inherit;
  font-weight: 600;
}
.tuning-field input:disabled, .tuning-submit:disabled {
  border-color: var(--console-border);
  background: var(--console-subtle);
  color: var(--console-secondary);
}
#tuning-status { margin: 0; }

@container (max-width: 460px) {
  .tuning-fields { grid-template-columns: minmax(0, 1fr); }
}
</style>
