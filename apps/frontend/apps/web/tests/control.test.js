import assert from "node:assert/strict";
import test from "node:test";
import { createControlPanel, MANUAL_MAX_SPEED_DEG_S } from "../src/control.js";

function fixture() {
  const sent = [];
  const scheduled = new Map();
  let sequence = 0;
  let sendResult = true;
  const timers = {
    setInterval(callback, delay) {
      assert.equal(delay, 50);
      scheduled.set(++sequence, callback);
      return sequence;
    },
    clearInterval(id) { scheduled.delete(id); }
  };
  const listeners = new Map();
  const target = {
    addEventListener(type, listener) { listeners.set(type, listener); },
    removeEventListener(type) { listeners.delete(type); }
  };
  const panel = createControlPanel({ timers, send: text => {
    if (sendResult)
      sent.push(JSON.parse(text));
    return sendResult;
  } });
  panel.mount(target);
  function connect() {
    panel.setConnected(true);
    panel.requestMode("manual");
    sent.length = 0;
  }
  return { panel, sent, scheduled, listeners, target, connect,
    failSend: () => { sendResult = false; } };
}
const zero = { type: "manual", pan_deg_s: 0, tilt_deg_s: 0 };

test("manual input requires a locally sent MANUAL request, with no server status", () => {
  const { panel, sent, failSend } = fixture();
  panel.setConnected(true);
  panel.press("right");
  assert.equal(sent.length, 0);
  assert.equal(panel.state.mode, "");
  panel.requestMode("manual");
  assert.equal(panel.state.padEnabled, true);
  assert.deepEqual(sent, [{ type: "mode", mode: "manual" }]);
  assert.match(panel.state.status, /请求已发送/);
  panel.requestMode("auto");
  assert.equal(panel.state.padEnabled, false);
  assert.equal(panel.state.mode, "AUTO");
  failSend();
  panel.requestMode("manual");
  assert.equal(panel.state.mode, "AUTO");
  assert.match(panel.state.status, /发送失败/);
  assert.equal("gimbalReady" in panel.state, false);
  assert.equal("stopActive" in panel.state, false);
  panel.dispose();
});

test("held keyboard movement refreshes at 50 ms and release sends zero", () => {
  const { panel, sent, scheduled, connect } = fixture();
  connect();
  panel.press("right");
  assert.deepEqual(sent.at(-1), { type: "manual", pan_deg_s: 20, tilt_deg_s: 0 });
  scheduled.values().next().value();
  assert.deepEqual(sent.at(-1), sent.at(-2));
  panel.press("up");
  assert.deepEqual(sent.at(-1), { type: "manual", pan_deg_s: 20, tilt_deg_s: 20 });
  panel.release("right");
  panel.release("up");
  assert.deepEqual(sent.at(-1), zero);
  assert.equal(scheduled.size, 0);
  panel.dispose();
});

test("editing keeps arrow keys with inputs, blur releases held movement", () => {
  const { panel, sent, scheduled, listeners, connect } = fixture();
  connect();
  listeners.get("keydown")({ key: "ArrowRight", target: { closest: () => ({}) } });
  assert.equal(sent.length, 0);
  listeners.get("keydown")({ key: "ArrowRight", target: { closest: () => null } });
  assert.equal(sent.at(-1).pan_deg_s, 20);
  const count = sent.length;
  listeners.get("keydown")({ key: "ArrowRight", repeat: true });
  assert.equal(sent.length, count);
  listeners.get("blur")();
  assert.deepEqual(sent.at(-1), zero);
  assert.equal(scheduled.size, 0);
  panel.dispose();
});

test("joystick scales displacement and clamps outside its circle without changing direction", () => {
  const { panel, sent, connect } = fixture();
  connect();
  for (let degrees = 0; degrees < 360; degrees += 15) {
    const angle = degrees * Math.PI / 180;
    for (const radius of [0.4, 1, 3]) {
      panel.setJoystick(Math.cos(angle) * radius, Math.sin(angle) * radius);
      const command = sent.at(-1);
      const speed = Math.min(radius, 1) * MANUAL_MAX_SPEED_DEG_S;
      assert.ok(Math.abs(command.pan_deg_s - Math.cos(angle) * speed) < 1e-10);
      assert.ok(Math.abs(command.tilt_deg_s - Math.sin(angle) * speed) < 1e-10);
    }
  }
  panel.setJoystick(Number.MAX_VALUE, -Number.MAX_VALUE);
  assert.ok(Math.abs(sent.at(-1).pan_deg_s - MANUAL_MAX_SPEED_DEG_S / Math.SQRT2) < 1e-10);
  panel.dispose();
});

test("joystick owns input during dragging, refreshes, then releases to zero", () => {
  const { panel, sent, scheduled, connect } = fixture();
  connect();
  panel.press("right");
  panel.setJoystick(-0.5, 0.25);
  const command = { type: "manual", pan_deg_s: -45, tilt_deg_s: 22.5 };
  assert.deepEqual(sent.at(-1), command);
  const count = sent.length;
  panel.press("up");
  panel.release("right");
  assert.equal(sent.length, count);
  scheduled.values().next().value();
  assert.deepEqual(sent.at(-1), command);
  panel.releaseJoystick();
  assert.deepEqual(sent.at(-1), zero);
  assert.equal(scheduled.size, 0);
  assert.equal(panel.state.joystickActive, false);
  panel.dispose();
});

for (const action of ["blur", "stop", "mode", "disconnect", "dispose"])
  test(`${action} clears movement and cannot replay a previous held input`, () => {
    const { panel, sent, scheduled, listeners, connect } = fixture();
    connect();
    panel.setJoystick(0.5, 0.25);
    const refresh = scheduled.values().next().value;
    if (action === "blur")
      listeners.get("blur")();
    if (action === "stop")
      panel.stop();
    if (action === "mode")
      panel.requestMode("auto");
    if (action === "disconnect")
      panel.setConnected(false);
    if (action === "dispose")
      panel.dispose();
    assert.equal(scheduled.size, 0);
    assert.equal(panel.state.joystickActive, false);
    if (action === "stop") {
      assert.deepEqual(sent.at(-1), { type: "stop" });
      assert.equal(panel.state.mode, "MANUAL");
      assert.match(panel.state.status, /请求已发送/);
    }
    const count = sent.length;
    refresh();
    if (sent.length > count)
      assert.deepEqual(sent.at(-1), zero);
    panel.dispose();
    assert.equal(listeners.size, 0);
  });

test("invalid joystick input and disconnected or disposed panels cannot send motion", () => {
  const { panel, sent, connect } = fixture();
  panel.setJoystick(1, 0);
  assert.equal(sent.length, 0);
  connect();
  for (const value of [NaN, Infinity, -Infinity, undefined, null, "0.5"])
    panel.setJoystick(value, 0);
  assert.equal(sent.length, 0);
  panel.setConnected(false);
  panel.requestMode("manual");
  panel.stop();
  panel.dispose();
  panel.setConnected(true);
  panel.requestMode("manual");
  assert.equal(sent.length, 0);
});
