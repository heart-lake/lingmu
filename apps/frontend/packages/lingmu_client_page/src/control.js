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

export function createControlPanel({ send, timers = globalThis, keyboardEnabled = () => true }) {
  const state = reactive({
    connected: false,
    mode: "",
    status: "连接后请选择模式",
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
    if (send(JSON.stringify({ type: "mode", mode })) === true) {
      state.mode = mode.toUpperCase();
      state.status = `${state.mode} 模式请求已发送`;
    } else
      state.status = "模式请求发送失败";
  }

  function stop() {
    if (!state.connected || disposed)
      return;

    releaseAll();
    state.status = send(JSON.stringify({ type: "stop" })) === true
      ? "停止请求已发送" : "停止请求发送失败";
  }

  function setConnected(value) {
    if (disposed && value)
      return;

    state.connected = value;
    if (value)
      state.status = "请选择模式；界面仅显示已发送的请求";
    if (!value) {
      clearInput();
      state.mode = "";
      state.status = "控制通道未连接";
    }
  }

  function keydown(event) {
    if (event.defaultPrevented || !keyboardEnabled() || !DIRECTION_KEYS.has(event.key) || event.repeat ||
        event.target?.closest?.("input, textarea, select, [role='tab'], [contenteditable]:not([contenteditable='false'])"))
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

  return { state, setConnected, mount, dispose,
    press, release, releaseAll, setJoystick, releaseJoystick, requestMode, stop };
}
