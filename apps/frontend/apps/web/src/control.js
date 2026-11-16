import { reactive } from "vue";

export const MANUAL_SPEED_DEG_S = 20;
export const MANUAL_MAX_SPEED_DEG_S = 90;

const MANUAL_REFRESH_MS = 50;
const DIRECTIONS = new Set(["up", "down", "left", "right"]);
const DIRECTION_KEYS = new Map([
  ["ArrowUp", "up"],
  ["ArrowDown", "down"],
  ["ArrowLeft", "left"],
  ["ArrowRight", "right"]
]);

export function createControlPanel({ send, timers = globalThis }) {
  const state = reactive({
    connected: false,
    mode: "",
    gimbalReady: null,
    stopActive: false,
    panVelocity: 0,
    tiltVelocity: 0,
    controlRate: 0,
    detectionsReceived: 0,
    detectionsAccepted: 0,
    joystickX: 0,
    joystickY: 0,
    joystickActive: false,
    get padEnabled() {
      return this.connected && this.mode === "MANUAL";
    }
  });
  const pressed = new Set();
  let refreshTimer = null;
  let eventTarget = null;
  let disposed = false;

  function stopRefresh() {
    if (refreshTimer !== null) {
      timers.clearInterval(refreshTimer);
      refreshTimer = null;
    }
  }

  function clearInput() {
    stopRefresh();
    pressed.clear();
    state.joystickX = 0;
    state.joystickY = 0;
    state.joystickActive = false;
  }

  function sendManual() {
    if (!state.padEnabled || disposed)
      return;

    const speed = direction => pressed.has(direction) ? MANUAL_SPEED_DEG_S : 0;
    send(JSON.stringify({
      type: "manual",
      pan_deg_s: state.joystickActive ? state.joystickX * MANUAL_MAX_SPEED_DEG_S : speed("right") - speed("left"),
      tilt_deg_s: state.joystickActive ? state.joystickY * MANUAL_MAX_SPEED_DEG_S : speed("up") - speed("down")
    }));
  }

  function manualInputChanged() {
    stopRefresh();
    sendManual();
    // 按住期间周期重发，满足板端 manual_timeout 的输入时效要求。
    if ((pressed.size || state.joystickActive) && state.padEnabled && !disposed)
      refreshTimer = timers.setInterval(sendManual, MANUAL_REFRESH_MS);
  }

  function setJoystick(x, y) {
    if (!state.padEnabled || disposed || !Number.isFinite(x) || !Number.isFinite(y))
      return;

    const scale = Math.max(1, Math.abs(x), Math.abs(y));
    const scaledX = x / scale;
    const scaledY = y / scale;
    const length = Math.max(1, Math.hypot(scaledX, scaledY));
    const nextX = scaledX / length;
    const nextY = scaledY / length;
    if (state.joystickActive && state.joystickX === nextX && state.joystickY === nextY)
      return;

    pressed.clear();
    state.joystickX = nextX;
    state.joystickY = nextY;
    state.joystickActive = true;
    manualInputChanged();
  }

  function releaseJoystick() {
    if (state.joystickActive)
      releaseAll();
  }

  function press(direction) {
    if (!state.padEnabled || disposed || state.joystickActive ||
        !DIRECTIONS.has(direction) || pressed.has(direction))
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
    if (!pressed.size && !state.joystickActive)
      return;

    clearInput();
    manualInputChanged();
  }

  function requestMode(mode) {
    if (!state.connected || disposed || !["auto", "manual"].includes(mode))
      return;

    releaseAll();
    send(JSON.stringify({ type: "mode", mode }));
  }

  function stop() {
    if (!state.connected || disposed)
      return;

    releaseAll();
    send(JSON.stringify({ type: "stop" }));
  }

  function applyStatus(status) {
    if (!state.connected || disposed || !status || typeof status !== "object")
      return;

    if (["AUTO", "MANUAL"].includes(status.mode) && status.mode !== state.mode) {
      clearInput();
      state.mode = status.mode;
    }
    if (status.stop_active === true)
      clearInput();

    const number = value => Number.isFinite(value) ? value : 0;
    state.gimbalReady = status.gimbal_ready === true;
    state.stopActive = status.stop_active === true;
    state.panVelocity = number(status.pan_deg_s);
    state.tiltVelocity = number(status.tilt_deg_s);
    state.controlRate = number(status.control_rate_hz);
    state.detectionsReceived = number(status.detections_received);
    state.detectionsAccepted = number(status.detections_accepted);
  }

  function setConnected(value) {
    if (disposed && value)
      return;

    state.connected = value;
    if (!value) {
      clearInput();
      state.mode = "";
      state.gimbalReady = null;
      state.stopActive = false;
      state.panVelocity = 0;
      state.tiltVelocity = 0;
      state.controlRate = 0;
      state.detectionsReceived = 0;
      state.detectionsAccepted = 0;
    }
  }

  function keydown(event) {
    if (!DIRECTION_KEYS.has(event.key) || event.repeat ||
        event.target?.closest?.("input, textarea, select, [contenteditable]:not([contenteditable='false'])"))
      return;

    if (state.padEnabled)
      event.preventDefault?.();
    press(DIRECTION_KEYS.get(event.key));
  }

  function keyup(event) {
    if (DIRECTION_KEYS.has(event.key))
      release(DIRECTION_KEYS.get(event.key));
  }

  function unmount() {
    if (!eventTarget)
      return;

    eventTarget.removeEventListener("keydown", keydown);
    eventTarget.removeEventListener("keyup", keyup);
    eventTarget.removeEventListener("blur", releaseAll);
    eventTarget = null;
  }

  function mount(target = window) {
    if (disposed || eventTarget === target)
      return;

    releaseAll();
    unmount();
    eventTarget = target;
    eventTarget.addEventListener("keydown", keydown);
    eventTarget.addEventListener("keyup", keyup);
    eventTarget.addEventListener("blur", releaseAll);
  }

  function dispose() {
    if (disposed)
      return;

    try {
      releaseAll();
    } finally {
      setConnected(false);
      unmount();
      disposed = true;
    }
  }

  return { state, applyStatus, setConnected, mount, dispose,
    press, release, releaseAll, setJoystick, releaseJoystick, requestMode, stop };
}
