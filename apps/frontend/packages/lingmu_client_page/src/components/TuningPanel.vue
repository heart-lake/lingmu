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
  <section class="tuning-panel" aria-labelledby="tuning-heading">
    <h2 id="tuning-heading">在线调参</h2>
    <p>填写完整的两轴参数后发送。此处不读取设备当前参数，也不显示执行确认。</p>
    <div class="tuning-scroll">
      <table class="tuning-table">
        <thead>
          <tr>
            <th scope="col">轴</th>
            <th v-for="field in fields" :key="field.key" scope="col">{{ field.heading }}</th>
          </tr>
        </thead>
        <tbody>
          <tr v-for="axis in axes" :key="axis.key">
            <th scope="row">{{ axis.label }}</th>
            <td v-for="field in fields" :key="field.key">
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
            </td>
          </tr>
        </tbody>
      </table>
    </div>
    <p class="mode-row">
      <button
        id="apply-parameters"
        type="button"
        :disabled="panel.state.applyDisabled"
        @click="panel.submitParameters()"
      >发送参数</button>
    </p>
    <p id="tuning-status" role="status" aria-live="polite">{{ panel.state.status }}</p>
  </section>
</template>

<style scoped>
.tuning-panel { margin-top: 24px; max-width: 760px; }
.tuning-table { width: 100%; border-collapse: collapse; }
.tuning-table th, .tuning-table td { padding: 8px; text-align: left; border-bottom: 1px solid #ddd; }
.tuning-table input { box-sizing: border-box; width: 100%; min-width: 80px; max-width: 150px; }
.tuning-error { display: block; margin-top: 4px; color: #c62828; font-size: 0.85em; }
.tuning-scroll { overflow-x: auto; }
#tuning-status { min-height: 1.5em; }
</style>
