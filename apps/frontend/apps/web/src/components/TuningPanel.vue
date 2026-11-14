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
    <p>两轴参数一起应用并保存。下方“已确认”数值仅在收到板端确认后更新。</p>
    <p>已确认版本：<span id="parameter-version">{{ panel.state.confirmed?.version ?? "未确认" }}</span></p>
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
                :min="panel.state.confirmed?.limits[field.key].min"
                :max="panel.state.confirmed?.limits[field.key].max"
                :aria-label="`${axis.key} ${field.label}`"
                :aria-invalid="Boolean(panel.state.errors[axis.key][field.key])"
                :aria-describedby="panel.state.errors[axis.key][field.key] ? `${axis.key}-${field.key}-error` : undefined"
                @input="panel.editParameter(axis.key, field.key, $event.target.value)"
              >
              <span class="tuning-actual">
                已确认：<span :id="`${axis.key}-${field.key}-actual`">{{ panel.state.confirmed?.parameters[axis.key][field.key] ?? "—" }}</span>
              </span>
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
        id="read-parameters"
        type="button"
        :disabled="panel.state.readDisabled"
        @click="panel.requestParameters()"
      >读取当前参数</button>
      <button
        id="apply-parameters"
        type="button"
        :disabled="panel.state.applyDisabled"
        @click="panel.submitParameters()"
      >应用并保存</button>
    </p>
    <p id="tuning-status" role="status" aria-live="polite">{{ panel.state.status }}</p>
  </section>
</template>

<style scoped>
.tuning-panel { margin-top: 24px; max-width: 760px; }
.tuning-table { width: 100%; border-collapse: collapse; }
.tuning-table th, .tuning-table td { padding: 8px; text-align: left; border-bottom: 1px solid #ddd; }
.tuning-table input { box-sizing: border-box; width: 100%; min-width: 80px; max-width: 150px; }
.tuning-actual { display: block; margin-top: 4px; color: #555; font-size: 0.85em; }
.tuning-error { display: block; margin-top: 4px; color: #c62828; font-size: 0.85em; }
.tuning-scroll { overflow-x: auto; }
#tuning-status { min-height: 1.5em; }
</style>
