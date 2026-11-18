import assert from "node:assert/strict";
import test from "node:test";
import { createTuningPanel } from "../src/tuning.js";

function fixture(sendResult = true) {
  const sent = [];
  const panel = createTuningPanel({ send: text => {
    sent.push(JSON.parse(text));
    return sendResult;
  } });
  return { ...panel, sent };
}
function fill(panel) {
  for (const axis of ["pan", "tilt"])
    for (const [field, value] of Object.entries({ kp: axis === "pan" ? 0.4 : -0.2,
      deadzone_pixels: 3, max_speed_deg_s: 20 }))
      panel.editParameter(axis, field, value);
}

test("connection enables an empty form without fetching parameters", () => {
  const panel = fixture();
  assert.equal(panel.state.applyDisabled, true);
  panel.setConnected(true);
  assert.equal(panel.state.applyDisabled, false);
  assert.equal(panel.state.draft.pan.kp, "");
  assert.equal(panel.sent.length, 0);
  assert.equal("confirmed" in panel.state, false);
  panel.submitParameters();
  assert.equal(panel.sent.length, 0);
  assert.notEqual(panel.state.errors.pan.kp, "");
  panel.dispose();
});

test("submitting sends complete parameters without a version or confirmation wait", () => {
  const panel = fixture();
  panel.setConnected(true);
  fill(panel);
  panel.submitParameters();
  const request = panel.sent[0];
  assert.equal(request.type, "set_parameters");
  assert.equal(request.protocol_version, 1);
  assert.match(request.request_id, /^[A-Za-z0-9_.:-]{1,64}$/);
  assert.equal("version" in request, false);
  assert.deepEqual(request.parameters, {
    pan: { kp: 0.4, deadzone_pixels: 3, max_speed_deg_s: 20 },
    tilt: { kp: -0.2, deadzone_pixels: 3, max_speed_deg_s: 20 }
  });
  assert.equal(panel.state.applyDisabled, false);
  assert.match(panel.state.status, /已发送/);
  assert.doesNotMatch(panel.state.status, /已应用|已保存/);
  panel.submitParameters();
  assert.notEqual(panel.sent[1].request_id, request.request_id);
  panel.dispose();
});

test("incomplete, non-finite and out-of-range parameters never leave the browser", () => {
  const panel = fixture();
  panel.setConnected(true);
  fill(panel);
  for (const [axis, field, value] of [
    ["pan", "kp", ""], ["pan", "kp", "   "], ["pan", "kp", "NaN"],
    ["pan", "kp", "Infinity"], ["pan", "kp", "-100.001"], ["pan", "kp", "100.001"],
    ["tilt", "deadzone_pixels", "-1"], ["tilt", "deadzone_pixels", "4097"],
    ["pan", "max_speed_deg_s", "-1"], ["tilt", "max_speed_deg_s", "87.9"]
  ]) {
    const original = panel.state.draft[axis][field];
    panel.editParameter(axis, field, value);
    panel.submitParameters();
    assert.equal(panel.sent.length, 0);
    assert.notEqual(panel.state.errors[axis][field], "");
    panel.editParameter(axis, field, original);
  }
  panel.dispose();
});

test("limits include both axes boundaries", () => {
  const panel = fixture();
  panel.setConnected(true);
  for (const [axis, end] of [["pan", "min"], ["tilt", "max"]])
    for (const [field, limit] of Object.entries(panel.state.limits))
      panel.editParameter(axis, field, limit[end]);
  panel.submitParameters();
  assert.equal(panel.sent.length, 1);
  assert.equal(panel.sent[0].parameters.tilt.max_speed_deg_s, 87.89);
  panel.dispose();
});

test("send failure is explicit and disconnect or disposal prevents further writes", () => {
  const panel = fixture(false);
  panel.setConnected(true);
  fill(panel);
  panel.submitParameters();
  assert.match(panel.state.status, /发送失败/);
  panel.setConnected(false);
  panel.submitParameters();
  panel.dispose();
  panel.setConnected(true);
  panel.submitParameters();
  assert.equal(panel.sent.length, 1);
  assert.equal(panel.state.connected, false);
});
