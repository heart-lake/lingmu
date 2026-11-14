import assert from "node:assert/strict";
import test from "node:test";
import { createTuningPanel } from "../src/tuning.js";

const limits = {
  kp: { min: -100, max: 100 },
  deadzone_pixels: { min: 0, max: 4096 },
  max_speed_deg_s: { min: 0, max: 87.89 }
};

function fixture(sendResult = true) {
  const scheduled = new Map();
  let timerSequence = 0;
  const timers = {
    setTimeout(callback) {
      scheduled.set(++timerSequence, callback);
      return timerSequence;
    },
    clearTimeout(id) {
      scheduled.delete(id);
    },
    expire() {
      assert.equal(scheduled.size, 1);
      const [id, callback] = scheduled.entries().next().value;
      scheduled.delete(id);
      callback();
    }
  };
  const sent = [];
  const panel = createTuningPanel({ timers, send: text => {
    sent.push(JSON.parse(text));
    return sendResult;
  } });

  return { ...panel, sent, timers, scheduled };
}

function snapshot(request, version = 1, fields = {}) {
  return {
    type: "parameters", protocol_version: 1, request_id: request?.request_id ?? null,
    ok: true, version,
    parameters: {
      pan: { kp: -0.1, deadzone_pixels: 5, max_speed_deg_s: 30 },
      tilt: { kp: 0.2, deadzone_pixels: 6, max_speed_deg_s: 25 }
    },
    limits: structuredClone(limits), ...fields
  };
}

function connect(view) {
  view.setConnected(true);
  view.applyParameters(snapshot(view.sent.at(-1)));
}

test("connecting reads the board once and enables editing only after confirmation", () => {
  const view = fixture();
  assert.equal(view.state.readDisabled, true);
  assert.equal(view.state.applyDisabled, true);
  view.setConnected(true);
  view.setConnected(true);
  assert.equal(view.sent.length, 1);
  assert.equal(view.sent[0].type, "get_parameters");
  assert.equal(view.sent[0].protocol_version, 1);
  assert.match(view.sent[0].request_id, /^[A-Za-z0-9_.:-]{1,64}$/);
  assert.equal(view.state.applyDisabled, true);
  assert.equal(view.applyParameters(snapshot(view.sent[0], 3)), true);
  assert.equal(view.state.confirmed.version, 3);
  assert.equal(view.state.draft.pan.kp, "-0.1");
  assert.equal(view.state.confirmed.parameters.pan.kp, -0.1);
  assert.equal(view.state.confirmed.limits.kp.min, -100);
  assert.equal(view.state.confirmed.limits.max_speed_deg_s.max, 87.89);
  assert.equal(view.state.applyDisabled, false);
  assert.equal(view.scheduled.size, 0);
});

test("apply sends both axes at the confirmed version and waits for the matching ACK", () => {
  const view = fixture();
  connect(view);
  view.editParameter("pan", "kp", "-0.75");
  view.editParameter("tilt", "deadzone_pixels", "10");
  assert.equal(view.state.confirmed.parameters.pan.kp, -0.1);
  assert.equal(view.state.confirmed.version, 1);
  assert.equal(view.state.status, "参数尚未应用");
  view.submitParameters();
  const write = view.sent.at(-1);
  assert.equal(write.type, "set_parameters");
  assert.equal(write.version, 1);
  assert.deepEqual(write.parameters, {
    pan: { kp: -0.75, deadzone_pixels: 5, max_speed_deg_s: 30 },
    tilt: { kp: 0.2, deadzone_pixels: 10, max_speed_deg_s: 25 }
  });
  assert.equal(view.state.applyDisabled, true);
  assert.equal(view.state.readDisabled, true);
  view.submitParameters();
  view.requestParameters();
  view.editParameter("pan", "kp", "1");
  assert.equal(view.state.draft.pan.kp, "-0.75");
  assert.equal(view.sent.length, 2);
  assert.equal(view.applyParameters(snapshot(view.sent[0], 9)), false);
  assert.equal(view.applyParameters(snapshot(null, 9)), false);
  assert.equal(view.state.confirmed.version, 1);
  view.applyParameters(snapshot(write, 2, { parameters: write.parameters }));
  assert.equal(view.state.confirmed.version, 2);
  assert.equal(view.state.confirmed.parameters.pan.kp, -0.75);
  assert.match(view.state.status, /已应用并保存/);
  assert.equal(view.state.applyDisabled, false);
});

test("empty, non-finite and out-of-range inputs never send a write", () => {
  const view = fixture();
  connect(view);
  for (const [axis, field, value] of [
    ["pan", "kp", ""], ["pan", "kp", "   "], ["pan", "kp", "NaN"],
    ["pan", "kp", "Infinity"], ["pan", "kp", "-100.001"], ["pan", "kp", "100.001"],
    ["tilt", "deadzone_pixels", "-1"], ["tilt", "deadzone_pixels", "4097"],
    ["pan", "max_speed_deg_s", "-1"], ["tilt", "max_speed_deg_s", "87.9"]
  ]) {
    const previous = view.state.draft[axis][field];
    view.editParameter(axis, field, value);
    view.submitParameters();
    assert.equal(view.sent.length, 1, `${axis} ${field}: ${value}`);
    assert.notEqual(view.state.errors[axis][field], "");
    view.editParameter(axis, field, previous);
    assert.equal(view.state.errors[axis][field], "");
  }

  assert.equal(view.state.confirmed.version, 1);
  assert.equal(view.state.confirmed.parameters.pan.kp, -0.1);
});

test("server limits govern validation and boundary values are accepted", () => {
  const view = fixture();
  view.setConnected(true);
  const current = snapshot(view.sent[0]);
  current.limits.kp.max = 1;
  view.applyParameters(current);
  view.editParameter("tilt", "kp", "1.1");
  view.submitParameters();
  assert.equal(view.sent.length, 1);
  view.editParameter("pan", "kp", "-100");
  view.editParameter("tilt", "kp", "1");
  view.editParameter("pan", "deadzone_pixels", "0");
  view.editParameter("tilt", "deadzone_pixels", "4096");
  view.editParameter("pan", "max_speed_deg_s", "0");
  view.editParameter("tilt", "max_speed_deg_s", "87.89");
  view.submitParameters();
  assert.equal(view.sent.at(-1).type, "set_parameters");
});

test("rejecting a write restores confirmed board values and gives the reason", () => {
  const view = fixture();
  connect(view);
  view.editParameter("pan", "kp", "0.9");
  view.submitParameters();
  view.applyParameters(snapshot(view.sent.at(-1), 1,
    { ok: false, error: "save_failed" }));
  assert.equal(view.state.confirmed.parameters.pan.kp, -0.1);
  assert.equal(view.state.draft.pan.kp, "-0.1");
  assert.equal(view.state.confirmed.version, 1);
  assert.match(view.state.status, /保存失败/);
  assert.equal(view.state.applyDisabled, false);
});

test("a version conflict reads again and never resubmits the rejected write", () => {
  const view = fixture();
  connect(view);
  view.submitParameters();
  view.applyParameters(snapshot(view.sent.at(-1), 8,
    { ok: false, error: "version_conflict" }));
  assert.equal(view.sent.at(-1).type, "get_parameters");
  assert.equal(view.state.applyDisabled, true);
  assert.equal(view.state.confirmed.version, 8);
  view.applyParameters(snapshot(view.sent.at(-1), 8));
  assert.match(view.state.status, /版本已变化/);
  assert.equal(view.sent.filter(message => message.type === "set_parameters").length, 1);
});

test("a lost ACK clears unknown state, reads once, and ignores the late write ACK", () => {
  const view = fixture();
  connect(view);
  view.submitParameters();
  const write = view.sent.at(-1);
  view.timers.expire();
  assert.equal(view.sent.at(-1).type, "get_parameters");
  assert.match(view.state.status, /确认超时/);
  assert.equal(view.state.confirmed, null);
  assert.equal(view.state.applyDisabled, true);
  assert.equal(view.applyParameters(snapshot(write, 2)), false);
  view.timers.expire();
  assert.equal(view.scheduled.size, 0);
  assert.equal(view.sent.length, 3);
  assert.equal(view.state.readDisabled, false);
  assert.equal(view.state.applyDisabled, true);
  assert.match(view.state.status, /当前参数未知/);
  view.requestParameters();
  view.applyParameters(snapshot(view.sent.at(-1), 2));
  assert.equal(view.state.confirmed.version, 2);
  assert.equal(view.state.applyDisabled, false);
});

test("disconnect discards edits and reconnect only reads with a new request ID", () => {
  const view = fixture();
  connect(view);
  view.editParameter("pan", "kp", "0.9");
  view.submitParameters();
  const write = view.sent.at(-1);
  view.setConnected(false);
  assert.equal(view.scheduled.size, 0);
  assert.equal(view.state.draft.pan.kp, "");
  assert.equal(view.state.confirmed, null);
  assert.equal(view.applyParameters(snapshot(write, 2)), false);
  view.setConnected(true);
  const read = view.sent.at(-1);
  assert.equal(read.type, "get_parameters");
  assert.notEqual(read.request_id, write.request_id);
  assert.equal(view.applyParameters(snapshot(write, 2)), false);
  assert.equal(view.sent.filter(message => message.type === "set_parameters").length, 1);
  view.applyParameters(snapshot(read, 2));
  assert.equal(view.state.draft.pan.kp, "-0.1");
});

test("the initial automatic snapshot synchronizes, later unsolicited snapshots are ignored", () => {
  const view = fixture();
  view.setConnected(true);
  assert.equal(view.applyParameters(snapshot(null, 5)), true);
  assert.equal(view.scheduled.size, 0);
  view.editParameter("pan", "kp", "0.8");
  assert.equal(view.applyParameters(snapshot(null, 6)), false);
  assert.equal(view.state.draft.pan.kp, "0.8");
  assert.equal(view.state.confirmed.version, 5);
});

test("malformed server snapshots cannot become confirmed values", () => {
  for (const mutate of [
    message => message.protocol_version = 2,
    message => message.version = Number.MAX_SAFE_INTEGER + 1,
    message => message.parameters.pan.kp = "0.1",
    message => message.parameters.tilt.max_speed_deg_s = Infinity,
    message => message.parameters.pan.deadzone_pixels = -1,
    message => message.limits.kp.min = 101
  ]) {
    const view = fixture();
    view.setConnected(true);
    const message = snapshot(view.sent[0]);
    mutate(message);
    assert.equal(view.applyParameters(message), false);
    assert.equal(view.state.confirmed, null);
    assert.equal(view.state.applyDisabled, true);
    assert.equal(view.sent.at(-1).type, "get_parameters");
    view.applyParameters(snapshot(view.sent.at(-1), 2));
    assert.equal(view.state.confirmed.version, 2);
  }
});

test("an older matching reply cannot replace a newer confirmed version", () => {
  const view = fixture();
  view.setConnected(true);
  view.applyParameters(snapshot(view.sent[0], 5));
  view.requestParameters();
  assert.equal(view.applyParameters(snapshot(view.sent.at(-1), 4)), false);
  assert.equal(view.state.confirmed, null);
  assert.match(view.state.status, /参数回复无效/);
  assert.equal(view.sent.at(-1).type, "get_parameters");
});

test("transport failure allows a fresh read but leaves apply disabled", () => {
  const view = fixture(false);
  view.setConnected(true);
  assert.equal(view.scheduled.size, 0);
  assert.equal(view.state.readDisabled, false);
  assert.equal(view.state.applyDisabled, true);
  assert.match(view.state.status, /发送失败/);
});

test("dispose cancels pending work and ignores late callbacks or requests", () => {
  const view = fixture();
  connect(view);
  view.editParameter("pan", "kp", "0.9");
  view.submitParameters();
  const write = view.sent.at(-1);
  const lateTimeout = [...view.scheduled.values()][0];
  view.dispose();
  view.dispose();
  assert.equal(view.scheduled.size, 0);
  assert.equal(view.state.confirmed, null);
  assert.equal(view.state.draft.pan.kp, "");
  assert.equal(view.state.connected, false);
  assert.equal(view.state.busy, false);
  assert.equal(view.state.readDisabled, true);
  assert.equal(view.state.applyDisabled, true);
  assert.equal(view.applyParameters(snapshot(write, 2)), false);
  lateTimeout();
  view.setConnected(true);
  view.requestParameters();
  view.submitParameters();
  view.editParameter("pan", "kp", "1");
  assert.equal(view.sent.length, 2);
  assert.equal(view.state.draft.pan.kp, "");
  assert.equal(view.scheduled.size, 0);
});
