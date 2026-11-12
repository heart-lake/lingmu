// 云台控制面板：模式、停止与四向手动按钮；仅通过 send 回调发送消息。
export const MANUAL_SPEED_DEG_S = 20;

const MANUAL_REFRESH_MS = 50;

const BUTTON_DIRECTION = new Map([
  ["move-up", "up"],
  ["move-down", "down"],
  ["move-left", "left"],
  ["move-right", "right"]
]);

const DIRECTION_KEYS = new Map([
  ["ArrowUp", "up"],
  ["ArrowDown", "down"],
  ["ArrowLeft", "left"],
  ["ArrowRight", "right"]
]);

export function createControlPanel({ send }) {
  const modeState = document.getElementById("mode-state");
  const gimbalState = document.getElementById("gimbal-state");
  const stopState = document.getElementById("stop-state");
  const panVelocity = document.getElementById("pan-velocity");
  const tiltVelocity = document.getElementById("tilt-velocity");
  const controlRate = document.getElementById("control-rate");
  const detectionCount = document.getElementById("detection-count");
  const modeAuto = document.getElementById("mode-auto");
  const modeManual = document.getElementById("mode-manual");
  const stopButton = document.getElementById("control-stop");
  const moveButtons = new Map();
  for (const [id, direction] of BUTTON_DIRECTION)
    moveButtons.set(direction, document.getElementById(id));

  let connected = false;
  let mode = "";
  const pressed = new Set();
  let refreshTimer = null;

  function padEnabled() {
    return connected && mode === "MANUAL";
  }

  function refreshEnabled() {
    for (const button of moveButtons.values())
      button.disabled = !padEnabled();
    modeAuto.disabled = !connected;
    modeManual.disabled = !connected;
    stopButton.disabled = !connected;
    modeAuto.classList.toggle("active", mode === "AUTO");
    modeManual.classList.toggle("active", mode === "MANUAL");
  }

  function vector() {
    const speed = direction => pressed.has(direction) ? MANUAL_SPEED_DEG_S : 0;
    return {
      pan_deg_s: speed("right") - speed("left"),
      tilt_deg_s: speed("up") - speed("down")
    };
  }

  function stopRefresh() {
    if (refreshTimer !== null) {
      clearInterval(refreshTimer);
      refreshTimer = null;
    }
  }

  function sendManual() {
    if (!padEnabled())
      return;
    send(JSON.stringify({ type: "manual", ...vector() }));
  }

  // 按住期间周期重发，满足板端 manual_timeout 的输入时效要求。
  function manualInputChanged() {
    stopRefresh();
    sendManual();
    if (pressed.size)
      refreshTimer = setInterval(sendManual, MANUAL_REFRESH_MS);
  }

  function press(direction) {
    if (!padEnabled() || pressed.has(direction))
      return;
    pressed.add(direction);
    manualInputChanged();
  }

  function release(direction) {
    if (!pressed.delete(direction))
      return;
    manualInputChanged();
  }

  function releaseAll() {
    if (!pressed.size)
      return;
    pressed.clear();
    manualInputChanged();
  }

  for (const [direction, button] of moveButtons) {
    button.addEventListener("pointerdown", event => {
      event.preventDefault();
      button.setPointerCapture(event.pointerId);
      press(direction);
    });
    button.addEventListener("pointerup", () => release(direction));
    button.addEventListener("pointercancel", () => release(direction));
    button.addEventListener("contextmenu", event => event.preventDefault());
  }

  window.addEventListener("keydown", event => {
    if (!DIRECTION_KEYS.has(event.key) || event.repeat ||
        event.target?.closest?.("input, textarea, select, [contenteditable]:not([contenteditable='false'])"))
      return;
    press(DIRECTION_KEYS.get(event.key));
  });
  window.addEventListener("keyup", event => {
    if (DIRECTION_KEYS.has(event.key))
      release(DIRECTION_KEYS.get(event.key));
  });
  window.addEventListener("blur", releaseAll);

  modeAuto.addEventListener("click", () =>
    send(JSON.stringify({ type: "mode", mode: "auto" })));
  modeManual.addEventListener("click", () =>
    send(JSON.stringify({ type: "mode", mode: "manual" })));
  stopButton.addEventListener("click", () => {
    releaseAll();
    send(JSON.stringify({ type: "stop" }));
  });

  function applyStatus(status) {
    if (typeof status.mode === "string")
      mode = status.mode;
    modeState.textContent = mode || "未知";
    gimbalState.textContent = status.gimbal_ready ? "就绪" : "未就绪";
    stopState.textContent = status.stop_active ? "是" : "否";
    panVelocity.textContent = (status.pan_deg_s ?? 0).toFixed(1);
    tiltVelocity.textContent = (status.tilt_deg_s ?? 0).toFixed(1);
    controlRate.textContent = (status.control_rate_hz ?? 0).toFixed(1);
    detectionCount.textContent =
      `${status.detections_received ?? 0}/${status.detections_accepted ?? 0}`;
    refreshEnabled();
  }

  function setConnected(value) {
    connected = value;
    if (!value) {
      stopRefresh();
      pressed.clear();
    }
    refreshEnabled();
  }

  return { applyStatus, setConnected };
}
