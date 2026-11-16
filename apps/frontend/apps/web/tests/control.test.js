import assert from "node:assert/strict";
import test from "node:test";
import { createControlPanel } from "../src/control.js";

function fixture() {
  const sent = [];
  const scheduled = new Map();
  let sequence = 0;
  const timers = {
    setInterval(callback, delay) {
      assert.equal(delay, 50);
      scheduled.set(++sequence, callback);
      return sequence;
    },
    clearInterval(id) {
      scheduled.delete(id);
    }
  };
  const listeners = new Map();
  const target = {
    addEventListener(type, listener) {
      assert.equal(listeners.has(type), false);
      listeners.set(type, listener);
    },
    removeEventListener(type, listener) {
      assert.equal(listeners.get(type), listener);
      listeners.delete(type);
    }
  };
  const panel = createControlPanel({ timers, send: text => {
    sent.push(JSON.parse(text));
    return true;
  } });
  panel.mount(target);
  const connect = () => {
    panel.setConnected(true);
    panel.applyStatus({ mode: "MANUAL" });
  };
  return { panel, sent, scheduled, listeners, target, connect };
}

const zero = { type: "manual", pan_deg_s: 0, tilt_deg_s: 0 };

test("held movement refreshes every 50 ms and release sends zero velocity", () => {
  const { panel, sent, scheduled, connect } = fixture();
  connect();
  panel.press("right");
  assert.deepEqual(sent.at(-1), { type: "manual", pan_deg_s: 20, tilt_deg_s: 0 });
  assert.equal(scheduled.size, 1);
  const refresh = scheduled.values().next().value;
  refresh();
  assert.deepEqual(sent.at(-1), sent.at(-2));
  const count = sent.length;
  panel.press("right");
  assert.equal(sent.length, count);
  panel.press("up");
  assert.deepEqual(sent.at(-1), { type: "manual", pan_deg_s: 20, tilt_deg_s: 20 });
  panel.release("right");
  assert.deepEqual(sent.at(-1), { type: "manual", pan_deg_s: 0, tilt_deg_s: 20 });
  panel.release("up");
  assert.deepEqual(sent.at(-1), zero);
  assert.equal(scheduled.size, 0);
  panel.dispose();
});

test("editing parameters leaves arrow keys with the input and still releases held movement", () => {
  const { panel, sent, scheduled, listeners, connect } = fixture();
  connect();
  const editor = { closest: () => ({}) };
  const outside = { closest: () => null };
  listeners.get("keydown")({ key: "ArrowRight", target: editor });
  assert.equal(sent.length, 0);

  listeners.get("keydown")({ key: "ArrowRight", target: outside });
  assert.deepEqual(sent.at(-1), { type: "manual", pan_deg_s: 20, tilt_deg_s: 0 });
  const count = sent.length;
  listeners.get("keydown")({ key: "ArrowRight", target: outside, repeat: true });
  assert.equal(sent.length, count);
  listeners.get("keyup")({ key: "ArrowRight", target: editor });
  assert.deepEqual(sent.at(-1), zero);
  assert.equal(scheduled.size, 0);

  listeners.get("keydown")({ key: "ArrowUp", target: outside });
  listeners.get("blur")();
  assert.deepEqual(sent.at(-1), zero);
  assert.equal(scheduled.size, 0);
  panel.dispose();
});

test("disconnect clears movement and reconnect waits for fresh board status", () => {
  const { panel, sent, scheduled, connect } = fixture();
  connect();
  panel.press("right");
  const oldRefresh = scheduled.values().next().value;
  panel.setConnected(false);
  assert.equal(panel.state.padEnabled, false);
  assert.equal(panel.state.mode, "");
  assert.equal(scheduled.size, 0);
  const count = sent.length;
  oldRefresh();
  panel.press("right");
  panel.requestMode("manual");
  panel.stop();
  panel.applyStatus({ mode: "MANUAL" });
  assert.equal(sent.length, count);
  assert.equal(panel.state.mode, "");

  panel.setConnected(true);
  assert.equal(panel.state.padEnabled, false);
  panel.press("right");
  assert.equal(sent.length, count);
  panel.applyStatus({ mode: "MANUAL" });
  assert.equal(panel.state.padEnabled, true);
  assert.equal(scheduled.size, 0);
  assert.equal(sent.length, count);
  panel.dispose();
});

test("mode requests wait for status and changes never replay held movement", () => {
  const { panel, sent, scheduled, connect } = fixture();
  connect();
  panel.press("right");
  panel.requestMode("auto");
  assert.deepEqual(sent.slice(-2), [zero, { type: "mode", mode: "auto" }]);
  assert.equal(panel.state.mode, "MANUAL");
  assert.equal(scheduled.size, 0);
  panel.applyStatus({ mode: "AUTO", gimbal_ready: true, pan_deg_s: 3.5,
    tilt_deg_s: -4, control_rate_hz: 50, detections_received: 10, detections_accepted: 8 });
  assert.equal(panel.state.mode, "AUTO");
  assert.equal(panel.state.padEnabled, false);
  assert.equal(panel.state.gimbalReady, true);
  assert.equal(panel.state.panVelocity, 3.5);
  assert.equal(panel.state.detectionsAccepted, 8);
  const count = sent.length;
  panel.press("right");
  panel.applyStatus({ mode: "MANUAL" });
  assert.equal(scheduled.size, 0);
  assert.equal(sent.length, count);
  panel.press("left");
  panel.applyStatus({ mode: "AUTO" });
  assert.equal(scheduled.size, 0);
  panel.applyStatus({ mode: "MANUAL" });
  assert.equal(scheduled.size, 0);
  panel.dispose();
});

test("stop and stop feedback cancel held input without resuming it", () => {
  const { panel, sent, scheduled, connect } = fixture();
  connect();
  panel.press("right");
  panel.stop();
  assert.deepEqual(sent.slice(-2), [zero, { type: "stop" }]);
  assert.equal(scheduled.size, 0);
  assert.equal(panel.state.stopActive, false);
  panel.press("left");
  const count = sent.length;
  panel.applyStatus({ mode: "MANUAL", stop_active: true });
  assert.equal(panel.state.stopActive, true);
  assert.equal(scheduled.size, 0);
  assert.equal(sent.length, count);
  panel.dispose();
});

test("dispose sends zero while connected and removes timers and listeners exactly once", () => {
  const { panel, sent, scheduled, listeners, target, connect } = fixture();
  panel.mount(target);
  assert.equal(listeners.size, 3);
  connect();
  panel.press("up");
  const staleKeydown = listeners.get("keydown");
  panel.dispose();
  assert.deepEqual(sent.at(-1), zero);
  assert.equal(panel.state.connected, false);
  assert.equal(scheduled.size, 0);
  assert.equal(listeners.size, 0);
  const count = sent.length;
  panel.dispose();
  panel.mount(target);
  panel.setConnected(true);
  panel.applyStatus({ mode: "MANUAL" });
  staleKeydown({ key: "ArrowRight", target: null });
  panel.press("right");
  panel.stop();
  assert.equal(sent.length, count);
  assert.equal(listeners.size, 0);
});

test("joystick components scale linearly with displacement up to 90 degrees per second", () => {
  const { panel, sent, connect } = fixture();
  connect();
  for (const [x, y, pan, tilt] of [
    [0.25, 0, 22.5, 0], [0.5, 0, 45, 0], [1, 0, 90, 0],
    [-1, 0, -90, 0], [0, 1, 0, 90], [0, -1, 0, -90],
    [0.5, -0.25, 45, -22.5], [-0.5, 0.25, -45, 22.5]
  ]) {
    panel.setJoystick(x, y);
    assert.deepEqual(sent.at(-1), { type: "manual", pan_deg_s: pan, tilt_deg_s: tilt });
    assert.equal(panel.state.joystickX, x);
    assert.equal(panel.state.joystickY, y);
    assert.equal(panel.state.joystickActive, true);
  }
  panel.dispose();
});

test("joystick supports every direction and clamps outside the circle without changing direction", () => {
  const { panel, sent, connect } = fixture();
  connect();
  for (let degrees = 0; degrees < 360; degrees += 15) {
    const angle = degrees * Math.PI / 180;
    for (const radius of [0.4, 1, 3]) {
      panel.setJoystick(Math.cos(angle) * radius, Math.sin(angle) * radius);
      const command = sent.at(-1);
      const speed = Math.min(radius, 1) * 90;
      assert.ok(Math.abs(command.pan_deg_s - Math.cos(angle) * speed) < 1e-10);
      assert.ok(Math.abs(command.tilt_deg_s - Math.sin(angle) * speed) < 1e-10);
      assert.ok(Math.abs(command.pan_deg_s) <= 90);
      assert.ok(Math.abs(command.tilt_deg_s) <= 90);
    }
  }
  panel.setJoystick(Number.MAX_VALUE, -Number.MAX_VALUE);
  assert.ok(Math.abs(sent.at(-1).pan_deg_s - 90 / Math.SQRT2) < 1e-10);
  assert.ok(Math.abs(sent.at(-1).tilt_deg_s + 90 / Math.SQRT2) < 1e-10);
  panel.dispose();
});

test("held joystick refreshes at 50 ms and returning to center or releasing stops motion", () => {
  const { panel, sent, scheduled, connect } = fixture();
  connect();
  panel.setJoystick(0.5, -0.25);
  const command = { type: "manual", pan_deg_s: 45, tilt_deg_s: -22.5 };
  assert.deepEqual(sent.at(-1), command);
  assert.equal(scheduled.size, 1);
  scheduled.values().next().value();
  assert.deepEqual(sent.at(-1), command);
  const count = sent.length;
  panel.setJoystick(0.5, -0.25);
  assert.equal(sent.length, count);
  assert.equal(scheduled.size, 1);

  panel.setJoystick(0, 0);
  assert.deepEqual(sent.at(-1), zero);
  assert.equal(panel.state.joystickActive, true);
  scheduled.values().next().value();
  assert.deepEqual(sent.at(-1), zero);
  panel.setJoystick(0, 1);
  panel.releaseJoystick();
  assert.deepEqual(sent.at(-1), zero);
  assert.equal(panel.state.joystickActive, false);
  assert.equal(panel.state.joystickX, 0);
  assert.equal(panel.state.joystickY, 0);
  assert.equal(scheduled.size, 0);
  const releasedCount = sent.length;
  panel.releaseJoystick();
  assert.equal(sent.length, releasedCount);
  panel.dispose();
});

test("joystick owns input during a drag and never resumes previously held keyboard directions", () => {
  const { panel, sent, scheduled, connect } = fixture();
  connect();
  panel.press("right");
  panel.setJoystick(-0.5, 0.25);
  const command = { type: "manual", pan_deg_s: -45, tilt_deg_s: 22.5 };
  assert.deepEqual(sent.at(-1), command);
  const count = sent.length;
  panel.press("up");
  panel.release("right");
  panel.release("up");
  assert.equal(sent.length, count);
  scheduled.values().next().value();
  assert.deepEqual(sent.at(-1), command);
  panel.releaseJoystick();
  assert.deepEqual(sent.at(-1), zero);
  assert.equal(scheduled.size, 0);
  panel.press("left");
  assert.deepEqual(sent.at(-1), { type: "manual", pan_deg_s: -20, tilt_deg_s: 0 });
  panel.dispose();
});

test("periodic manual status does not replace the held joystick command with board velocity", () => {
  const { panel, sent, scheduled, connect } = fixture();
  connect();
  panel.setJoystick(0.5, 0.25);
  panel.applyStatus({ mode: "MANUAL", pan_deg_s: 10, tilt_deg_s: 5 });
  assert.equal(panel.state.panVelocity, 10);
  assert.equal(panel.state.tiltVelocity, 5);
  assert.equal(panel.state.joystickActive, true);
  assert.equal(panel.state.joystickX, 0.5);
  assert.equal(panel.state.joystickY, 0.25);
  assert.equal(scheduled.size, 1);
  scheduled.values().next().value();
  assert.deepEqual(sent.at(-1), { type: "manual", pan_deg_s: 45, tilt_deg_s: 22.5 });
  panel.dispose();
});

test("joystick ignores invalid input and cannot start while disabled or disposed", () => {
  const { panel, sent, scheduled, connect } = fixture();
  panel.setJoystick(1, 0);
  assert.equal(panel.state.joystickActive, false);
  assert.equal(sent.length, 0);
  panel.setConnected(true);
  panel.setJoystick(1, 0);
  assert.equal(sent.length, 0);
  connect();
  panel.setJoystick(0.5, 0);
  const count = sent.length;
  for (const value of [NaN, Infinity, -Infinity, undefined, null, "0.5"])
    for (const [x, y] of [[value, 0], [0, value]])
      panel.setJoystick(x, y);
  assert.equal(sent.length, count);
  assert.equal(panel.state.joystickX, 0.5);
  assert.equal(panel.state.joystickY, 0);
  assert.equal(scheduled.size, 1);

  panel.applyStatus({ mode: "AUTO" });
  panel.setJoystick(1, 0);
  assert.equal(sent.length, count);
  assert.equal(panel.state.joystickActive, false);
  panel.dispose();
  panel.setJoystick(1, 0);
  assert.equal(sent.length, count);
  assert.equal(scheduled.size, 0);
});

for (const action of ["blur", "stop", "mode-request", "mode-feedback", "stop-feedback", "disconnect", "dispose"])
  test(`${action} clears joystick state and prevents held movement from resuming`, () => {
    const { panel, sent, scheduled, listeners, connect } = fixture();
    connect();
    panel.setJoystick(0.5, 0.25);
    const count = sent.length;
    const oldRefresh = scheduled.values().next().value;
    switch (action) {
      case "blur":
        listeners.get("blur")();
        break;
      case "stop":
        panel.stop();
        break;
      case "mode-request":
        panel.requestMode("auto");
        break;
      case "mode-feedback":
        panel.applyStatus({ mode: "AUTO" });
        break;
      case "stop-feedback":
        panel.applyStatus({ mode: "MANUAL", stop_active: true });
        break;
      case "disconnect":
        panel.setConnected(false);
        break;
      case "dispose":
        panel.dispose();
        break;
    }
    assert.equal(panel.state.joystickActive, false);
    assert.equal(panel.state.joystickX, 0);
    assert.equal(panel.state.joystickY, 0);
    assert.equal(scheduled.size, 0);
    if (["blur", "stop", "mode-request", "dispose"].includes(action))
      assert.deepEqual(sent[count], zero);
    else
      assert.equal(sent.length, count);
    if (action === "stop")
      assert.deepEqual(sent.at(-1), { type: "stop" });
    if (action === "mode-request")
      assert.deepEqual(sent.at(-1), { type: "mode", mode: "auto" });

    const clearedCount = sent.length;
    panel.setConnected(true);
    panel.applyStatus({ mode: "MANUAL" });
    assert.equal(sent.length, clearedCount);
    oldRefresh();
    assert.ok(sent.length === clearedCount || sent.length === clearedCount + 1);
    if (sent.length > clearedCount)
      assert.deepEqual(sent.at(-1), zero);
    assert.equal(scheduled.size, 0);
    panel.dispose();
  });
