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
