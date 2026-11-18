import { reactive } from "vue";

const AXES = ["pan", "tilt"];
const FIELDS = ["kp", "deadzone_pixels", "max_speed_deg_s"];
const FIELD_LABELS = { kp: "Kp", deadzone_pixels: "死区", max_speed_deg_s: "速度上限" };
export const PARAMETER_LIMITS = Object.freeze({
  kp: Object.freeze({ min: -100, max: 100 }),
  deadzone_pixels: Object.freeze({ min: 0, max: 4096 }),
  max_speed_deg_s: Object.freeze({ min: 0, max: 87.89 })
});

function emptyFields() {
  return Object.fromEntries(AXES.map(axis => [axis,
    Object.fromEntries(FIELDS.map(field => [field, ""]))]));
}

export function createTuningPanel({ send }) {
  const state = reactive({
    connected: false,
    draft: emptyFields(),
    errors: emptyFields(),
    limits: PARAMETER_LIMITS,
    status: "控制通道未连接",
    get applyDisabled() {
      return !this.connected;
    }
  });
  const prefix = `tuning.${Date.now().toString(36)}.${Math.random().toString(36).slice(2, 10)}`;
  let sequence = 0;
  let disposed = false;

  function readForm() {
    const parameters = { pan: {}, tilt: {} };
    state.errors = emptyFields();
    let valid = true;
    for (const axis of AXES) {
      for (const field of FIELDS) {
        const draft = state.draft[axis][field];
        const value = Number(draft);
        const limit = PARAMETER_LIMITS[field];
        if (draft.trim() === "" || !Number.isFinite(value) ||
            value < limit.min || value > limit.max) {
          state.errors[axis][field] = `${FIELD_LABELS[field]} 必须填写 ${limit.min} 到 ${limit.max} 之间的数值`;
          valid = false;
        } else
          parameters[axis][field] = value;
      }
    }
    if (!valid)
      state.status = "请完整填写两轴参数并修正标出的数值";
    return valid ? parameters : null;
  }

  function setConnected(value) {
    if (disposed || state.connected === value)
      return;
    state.connected = value;
    state.status = value ? "请填写要发送的完整参数" : "控制通道未连接";
  }

  function submitParameters() {
    if (disposed || state.applyDisabled)
      return;
    const parameters = readForm();
    if (!parameters)
      return;
    let sent = false;
    try {
      sent = send(JSON.stringify({
        type: "set_parameters", protocol_version: 1,
        request_id: `${prefix}.${++sequence}`, parameters
      })) === true;
    } catch {
      sent = false;
    }
    state.status = sent ? "参数已发送；设备不返回执行确认" : "发送失败，请检查连接";
  }

  function editParameter(axis, field, value) {
    if (disposed || state.applyDisabled || !AXES.includes(axis) || !FIELDS.includes(field))
      return;
    state.draft[axis][field] = String(value);
    state.errors[axis][field] = "";
    state.status = "参数尚未发送";
  }

  function dispose() {
    if (disposed)
      return;
    setConnected(false);
    disposed = true;
  }

  return { state, submitParameters, editParameter, setConnected, dispose };
}
