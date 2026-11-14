import { reactive } from "vue";

const AXES = ["pan", "tilt"];
const FIELDS = ["kp", "deadzone_pixels", "max_speed_deg_s"];
const FIELD_LABELS = {
  kp: "Kp",
  deadzone_pixels: "死区",
  max_speed_deg_s: "速度上限"
};
const ERROR_MESSAGES = {
  invalid_request: "请求格式无效",
  unsupported_version: "调参协议版本不兼容",
  invalid_parameters: "参数不符合板端要求",
  version_conflict: "参数版本已变化",
  busy: "板端正在处理另一组参数",
  save_failed: "板端保存失败",
  not_ready: "板端尚未准备好"
};

function isObject(value) {
  return value !== null && typeof value === "object" && !Array.isArray(value);
}

function validSnapshot(message) {
  if (message.protocol_version !== 1 || typeof message.ok !== "boolean" ||
      !Number.isSafeInteger(message.version) || message.version < 1 ||
      !isObject(message.parameters) || !isObject(message.limits))
    return false;

  for (const field of FIELDS) {
    const limit = message.limits[field];
    if (!isObject(limit) || !Number.isFinite(limit.min) ||
        !Number.isFinite(limit.max) || limit.min > limit.max)
      return false;

    for (const axis of AXES) {
      const value = message.parameters[axis]?.[field];
      if (!isObject(message.parameters[axis]) || !Number.isFinite(value) ||
          value < limit.min || value > limit.max)
        return false;
    }
  }

  return true;
}

function emptyFields() {
  return Object.fromEntries(AXES.map(axis => [axis,
    Object.fromEntries(FIELDS.map(field => [field, ""]))]));
}

export function createTuningPanel({ send, timers = globalThis, timeoutMs = 5000 }) {
  const state = reactive({
    connected: false,
    busy: false,
    confirmed: null,
    draft: emptyFields(),
    errors: emptyFields(),
    status: "未连接 controller",
    get readDisabled() {
      return !this.connected || this.busy;
    },
    get applyDisabled() {
      return this.readDisabled || this.confirmed === null;
    }
  });

  const requestPrefix = `tuning.${Date.now().toString(36)}.${Math.random().toString(36).slice(2, 10)}`;
  let disposed = false;
  let generation = 0;
  let sequence = 0;
  let pending = null;
  let allowSnapshot = false;

  function clearConfirmed() {
    state.confirmed = null;
    state.draft = emptyFields();
    state.errors = emptyFields();
  }

  function finishRequest() {
    if (pending)
      timers.clearTimeout(pending.timer);
    pending = null;
    state.busy = false;
  }

  function confirm(message) {
    state.confirmed = {
      version: message.version,
      parameters: Object.fromEntries(AXES.map(axis => [axis, { ...message.parameters[axis] }])),
      limits: Object.fromEntries(FIELDS.map(field => [field, { ...message.limits[field] }]))
    };
    for (const axis of AXES)
      for (const field of FIELDS)
        state.draft[axis][field] = String(message.parameters[axis][field]);
    state.errors = emptyFields();
  }

  function synchronize(request, reason) {
    finishRequest();
    allowSnapshot = false;
    clearConfirmed();
    if (request.recovery) {
      state.status = `${reason}，当前参数未知，请点击“读取当前参数”重试`;
      return;
    }

    requestParameters(`${reason}，正在重新读取当前参数…`, true,
      `${reason}；已重新读取当前参数，请核对后应用`);
  }

  function startRequest(type, body, text, recovery = false, notice = "") {
    if (disposed || !state.connected || pending)
      return;

    const request = {
      id: `${requestPrefix}.${generation}.${++sequence}`,
      type, recovery, notice, timer: null
    };
    pending = request;
    state.busy = true;
    state.status = text;
    request.timer = timers.setTimeout(() => {
      if (pending === request)
        synchronize(request, type === "set_parameters" ? "应用确认超时" : "读取超时");
    }, timeoutMs);

    let sent = false;
    try {
      sent = send(JSON.stringify({ type, protocol_version: 1,
        request_id: request.id, ...body })) === true;
    } catch {
      sent = false;
    }

    if (!sent && pending === request) {
      finishRequest();
      allowSnapshot = false;
      clearConfirmed();
      state.status = "发送失败，请检查连接后重新读取当前参数";
    }
  }

  function requestParameters(text = "正在读取当前参数…", recovery = false, notice = "") {
    startRequest("get_parameters", {}, text, recovery, notice);
  }

  function readForm() {
    const parameters = { pan: {}, tilt: {} };
    state.errors = emptyFields();
    for (const axis of AXES) {
      for (const field of FIELDS) {
        const draft = state.draft[axis][field];
        const value = Number(draft);
        const limit = state.confirmed.limits[field];
        if (draft.trim() === "" || !Number.isFinite(value) ||
            value < limit.min || value > limit.max) {
          const message = `${axis} ${FIELD_LABELS[field]} 必须填写 ${limit.min} 到 ${limit.max} 之间的数值`;
          state.errors[axis][field] = message;
          state.status = message;
          return null;
        }

        parameters[axis][field] = value;
      }
    }

    return parameters;
  }

  function applyParameters(message) {
    if (disposed || !state.connected || !isObject(message) || message.type !== "parameters" || !pending)
      return false;

    const automatic = message.request_id === null && allowSnapshot &&
      pending.type === "get_parameters";
    if (!automatic && message.request_id !== pending.id)
      return false;

    const request = pending;
    if (!validSnapshot(message) || (automatic && !message.ok) ||
        (state.confirmed && message.version < state.confirmed.version)) {
      synchronize(request, "参数回复无效");
      return false;
    }

    finishRequest();
    allowSnapshot = false;
    confirm(message);
    if (!message.ok) {
      const reason = ERROR_MESSAGES[message.error] ||
        (typeof message.message === "string" && message.message) || "板端拒绝请求";
      if (message.error === "version_conflict") {
        requestParameters(`${reason}，正在重新读取当前参数…`, true,
          `${reason}；已重新读取当前参数，请核对后应用`);
        return true;
      }

      state.status = `${reason}；显示当前有效参数`;
    } else if (request.notice)
      state.status = `${request.notice}（版本 ${message.version}）`;
    else if (request.type === "set_parameters")
      state.status = `已应用并保存（版本 ${message.version}）`;
    else
      state.status = `已读取当前参数（版本 ${message.version}）`;

    return true;
  }

  function setConnected(value) {
    if (disposed || state.connected === value)
      return;

    state.connected = value;
    generation++;
    finishRequest();
    clearConfirmed();
    allowSnapshot = value;
    state.status = value ? "正在读取当前参数…" : "未连接 controller";
    if (value)
      requestParameters();
  }

  function submitParameters() {
    if (disposed || state.applyDisabled)
      return;

    const parameters = readForm();
    if (parameters)
      startRequest("set_parameters", { version: state.confirmed.version, parameters },
        "等待板端应用并保存，请勿重复提交…");
  }

  function editParameter(axis, field, value) {
    if (disposed || state.applyDisabled || !AXES.includes(axis) || !FIELDS.includes(field))
      return;

    state.draft[axis][field] = String(value);
    state.errors[axis][field] = "";
    state.status = "参数尚未应用";
  }

  function dispose() {
    if (disposed)
      return;

    setConnected(false);
    disposed = true;
  }

  return { state, requestParameters, submitParameters, editParameter,
    applyParameters, setConnected, dispose };
}
