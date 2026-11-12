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

export function createTuningPanel({ send, root = document, timers = globalThis,
  timeoutMs = 5000 }) {
  const version = root.getElementById("parameter-version");
  const status = root.getElementById("tuning-status");
  const readButton = root.getElementById("read-parameters");
  const applyButton = root.getElementById("apply-parameters");
  const inputs = {};
  const actual = {};
  for (const axis of AXES) {
    inputs[axis] = {};
    actual[axis] = {};
    for (const field of FIELDS) {
      inputs[axis][field] = root.getElementById(`${axis}-${field}`);
      actual[axis][field] = root.getElementById(`${axis}-${field}-actual`);
    }
  }

  const requestPrefix = `tuning.${Date.now().toString(36)}.${Math.random().toString(36).slice(2, 10)}`;
  let connected = false;
  let generation = 0;
  let sequence = 0;
  let confirmed = null;
  let pending = null;
  let allowSnapshot = false;

  function refreshEnabled() {
    readButton.disabled = !connected || pending !== null;
    applyButton.disabled = !connected || pending !== null || confirmed === null;
    for (const axis of AXES)
      for (const field of FIELDS)
        inputs[axis][field].disabled = applyButton.disabled;
  }

  function clearConfirmed() {
    confirmed = null;
    version.textContent = "未确认";
    for (const axis of AXES) {
      for (const field of FIELDS) {
        inputs[axis][field].value = "";
        inputs[axis][field].setCustomValidity("");
        actual[axis][field].textContent = "—";
      }
    }
  }

  function finishRequest() {
    if (pending)
      timers.clearTimeout(pending.timer);
    pending = null;
  }

  function confirm(message) {
    confirmed = message;
    version.textContent = String(message.version);
    for (const axis of AXES) {
      for (const field of FIELDS) {
        const input = inputs[axis][field];
        const value = message.parameters[axis][field];
        input.min = String(message.limits[field].min);
        input.max = String(message.limits[field].max);
        input.value = String(value);
        input.setCustomValidity("");
        actual[axis][field].textContent = String(value);
      }
    }
  }

  function synchronize(request, reason) {
    finishRequest();
    allowSnapshot = false;
    clearConfirmed();
    if (request.recovery) {
      status.textContent = `${reason}，当前参数未知，请点击“读取当前参数”重试`;
      refreshEnabled();
      return;
    }

    requestParameters(`${reason}，正在重新读取当前参数…`, true,
      `${reason}；已重新读取当前参数，请核对后应用`);
  }

  function startRequest(type, body, text, recovery = false, notice = "") {
    if (!connected || pending)
      return;

    const request = {
      id: `${requestPrefix}.${generation}.${++sequence}`,
      type, recovery, notice, timer: null
    };
    pending = request;
    status.textContent = text;
    refreshEnabled();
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
      status.textContent = "发送失败，请检查连接后重新读取当前参数";
      refreshEnabled();
    }
  }

  function requestParameters(text = "正在读取当前参数…", recovery = false, notice = "") {
    startRequest("get_parameters", {}, text, recovery, notice);
  }

  function readForm() {
    const parameters = { pan: {}, tilt: {} };
    for (const axis of AXES) {
      for (const field of FIELDS) {
        const input = inputs[axis][field];
        const value = input.valueAsNumber;
        const limit = confirmed.limits[field];
        if (input.value.trim() === "" || !Number.isFinite(value) ||
            value < limit.min || value > limit.max) {
          const message = `${axis} ${FIELD_LABELS[field]} 必须填写 ${limit.min} 到 ${limit.max} 之间的数值`;
          input.setCustomValidity(message);
          input.reportValidity();
          status.textContent = message;
          return null;
        }

        parameters[axis][field] = value;
      }
    }

    return parameters;
  }

  function applyParameters(message) {
    if (!connected || !isObject(message) || message.type !== "parameters" || !pending)
      return false;

    const automatic = message.request_id === null && allowSnapshot &&
      pending.type === "get_parameters";
    if (!automatic && message.request_id !== pending.id)
      return false;

    const request = pending;
    if (!validSnapshot(message) || (automatic && !message.ok) ||
        (confirmed && message.version < confirmed.version)) {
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

      status.textContent = `${reason}；显示当前有效参数`;
    } else if (request.notice)
      status.textContent = `${request.notice}（版本 ${message.version}）`;
    else if (request.type === "set_parameters")
      status.textContent = `已应用并保存（版本 ${message.version}）`;
    else
      status.textContent = `已读取当前参数（版本 ${message.version}）`;

    refreshEnabled();
    return true;
  }

  function setConnected(value) {
    if (connected === value)
      return;

    connected = value;
    generation++;
    finishRequest();
    clearConfirmed();
    allowSnapshot = value;
    status.textContent = value ? "正在读取当前参数…" : "未连接 controller";
    refreshEnabled();
    if (value)
      requestParameters();
  }

  readButton.addEventListener("click", () => requestParameters());
  applyButton.addEventListener("click", () => {
    if (!connected || pending || !confirmed)
      return;

    const parameters = readForm();
    if (parameters)
      startRequest("set_parameters", { version: confirmed.version, parameters },
        "等待板端应用并保存，请勿重复提交…");
  });
  for (const axis of AXES) {
    for (const field of FIELDS) {
      inputs[axis][field].addEventListener("input", () => {
        inputs[axis][field].setCustomValidity("");
        if (connected && confirmed && !pending)
          status.textContent = "参数尚未应用";
      });
    }
  }

  clearConfirmed();
  status.textContent = "未连接 controller";
  refreshEnabled();
  return { applyParameters, setConnected };
}
