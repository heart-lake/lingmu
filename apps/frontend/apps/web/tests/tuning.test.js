import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import test from "node:test";
import { createTuningPanel } from "../src/tuning.js";

const html = readFileSync(new URL("../index.html", import.meta.url), "utf8");
const limits = {
  kp: { min: -100, max: 100 },
  deadzone_pixels: { min: 0, max: 4096 },
  max_speed_deg_s: { min: 0, max: 87.89 }
};

class Element {
  value = "";
  disabled = false;
  textContent = "";
  validationMessage = "";
  listeners = new Map();

  get valueAsNumber() {
    return this.value.trim() === "" ? NaN : Number(this.value);
  }

  addEventListener(type, listener) {
    this.listeners.set(type, listener);
  }

  emit(type) {
    this.listeners.get(type)?.();
  }

  setCustomValidity(message) {
    this.validationMessage = message;
  }

  reportValidity() {
    return this.validationMessage === "";
  }
}

function fixture(sendResult = true) {
  const elements = new Map([...html.matchAll(/\bid="([^"]+)"/g)]
    .map(match => [match[1], new Element()]));
  const root = {
    getElementById(id) {
      assert.ok(elements.has(id), `Missing HTML element: ${id}`);
      return elements.get(id);
    }
  };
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
  const panel = createTuningPanel({ root, timers, send: text => {
    sent.push(JSON.parse(text));
    return sendResult;
  } });

  return { ...panel, sent, timers, element: id => root.getElementById(id), scheduled };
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

test("all tuning elements exist in HTML, and connecting reads the board once", () => {
  const view = fixture();
  assert.equal(view.element("read-parameters").disabled, true);
  assert.equal(view.element("apply-parameters").disabled, true);
  view.setConnected(true);
  view.setConnected(true);
  assert.equal(view.sent.length, 1);
  assert.equal(view.sent[0].type, "get_parameters");
  assert.equal(view.sent[0].protocol_version, 1);
  assert.match(view.sent[0].request_id, /^[A-Za-z0-9_.:-]{1,64}$/);
  assert.equal(view.element("apply-parameters").disabled, true);
  assert.equal(view.applyParameters(snapshot(view.sent[0], 3)), true);
  assert.equal(view.element("parameter-version").textContent, "3");
  assert.equal(view.element("pan-kp").value, "-0.1");
  assert.equal(view.element("pan-kp-actual").textContent, "-0.1");
  assert.equal(view.element("pan-kp").min, "-100");
  assert.equal(view.element("pan-max_speed_deg_s").max, "87.89");
  assert.equal(view.element("apply-parameters").disabled, false);
  assert.equal(view.scheduled.size, 0);
});

test("apply sends both axes at the confirmed version and waits for the matching ACK", () => {
  const view = fixture();
  connect(view);
  view.element("pan-kp").value = "-0.75";
  view.element("pan-kp").emit("input");
  view.element("tilt-deadzone_pixels").value = "10";
  assert.equal(view.element("pan-kp-actual").textContent, "-0.1");
  assert.equal(view.element("parameter-version").textContent, "1");
  view.element("apply-parameters").emit("click");
  const write = view.sent.at(-1);
  assert.equal(write.type, "set_parameters");
  assert.equal(write.version, 1);
  assert.deepEqual(write.parameters, {
    pan: { kp: -0.75, deadzone_pixels: 5, max_speed_deg_s: 30 },
    tilt: { kp: 0.2, deadzone_pixels: 10, max_speed_deg_s: 25 }
  });
  assert.equal(view.element("apply-parameters").disabled, true);
  assert.equal(view.element("read-parameters").disabled, true);
  view.element("apply-parameters").emit("click");
  assert.equal(view.sent.length, 2);
  assert.equal(view.applyParameters(snapshot(view.sent[0], 9)), false);
  assert.equal(view.applyParameters(snapshot(null, 9)), false);
  assert.equal(view.element("parameter-version").textContent, "1");
  view.applyParameters(snapshot(write, 2, { parameters: write.parameters }));
  assert.equal(view.element("parameter-version").textContent, "2");
  assert.equal(view.element("pan-kp-actual").textContent, "-0.75");
  assert.match(view.element("tuning-status").textContent, /已应用并保存/);
  assert.equal(view.element("apply-parameters").disabled, false);
});

test("empty, non-finite and out-of-range inputs never send a write", () => {
  const view = fixture();
  connect(view);
  for (const [id, value] of [
    ["pan-kp", ""], ["pan-kp", "   "], ["pan-kp", "NaN"],
    ["pan-kp", "Infinity"], ["pan-kp", "-100.001"], ["pan-kp", "100.001"],
    ["tilt-deadzone_pixels", "-1"], ["tilt-deadzone_pixels", "4097"],
    ["pan-max_speed_deg_s", "-1"], ["tilt-max_speed_deg_s", "87.9"]
  ]) {
    const input = view.element(id);
    const previous = input.value;
    input.value = value;
    view.element("apply-parameters").emit("click");
    assert.equal(view.sent.length, 1, `${id}: ${value}`);
    assert.notEqual(input.validationMessage, "");
    input.value = previous;
    input.emit("input");
  }

  assert.equal(view.element("parameter-version").textContent, "1");
  assert.equal(view.element("pan-kp-actual").textContent, "-0.1");
});

test("server limits govern form validation and boundary values are accepted", () => {
  const view = fixture();
  view.setConnected(true);
  const current = snapshot(view.sent[0]);
  current.limits.kp.max = 1;
  view.applyParameters(current);
  view.element("tilt-kp").value = "1.1";
  view.element("apply-parameters").emit("click");
  assert.equal(view.sent.length, 1);
  view.element("pan-kp").value = "-100";
  view.element("tilt-kp").value = "1";
  view.element("pan-deadzone_pixels").value = "0";
  view.element("tilt-deadzone_pixels").value = "4096";
  view.element("pan-max_speed_deg_s").value = "0";
  view.element("tilt-max_speed_deg_s").value = "87.89";
  view.element("apply-parameters").emit("click");
  assert.equal(view.sent.at(-1).type, "set_parameters");
});

test("rejecting a write restores confirmed board values and gives the reason", () => {
  const view = fixture();
  connect(view);
  view.element("pan-kp").value = "0.9";
  view.element("apply-parameters").emit("click");
  view.applyParameters(snapshot(view.sent.at(-1), 1,
    { ok: false, error: "save_failed" }));
  assert.equal(view.element("pan-kp-actual").textContent, "-0.1");
  assert.equal(view.element("pan-kp").value, "-0.1");
  assert.equal(view.element("parameter-version").textContent, "1");
  assert.match(view.element("tuning-status").textContent, /保存失败/);
  assert.equal(view.element("apply-parameters").disabled, false);
});

test("a version conflict reads again and never resubmits the rejected write", () => {
  const view = fixture();
  connect(view);
  view.element("apply-parameters").emit("click");
  view.applyParameters(snapshot(view.sent.at(-1), 8,
    { ok: false, error: "version_conflict" }));
  assert.equal(view.sent.at(-1).type, "get_parameters");
  assert.equal(view.element("apply-parameters").disabled, true);
  assert.equal(view.element("parameter-version").textContent, "8");
  view.applyParameters(snapshot(view.sent.at(-1), 8));
  assert.match(view.element("tuning-status").textContent, /版本已变化/);
  assert.equal(view.sent.filter(message => message.type === "set_parameters").length, 1);
});

test("a lost ACK clears unknown state, reads once, and does not accept the late write ACK", () => {
  const view = fixture();
  connect(view);
  view.element("apply-parameters").emit("click");
  const write = view.sent.at(-1);
  view.timers.expire();
  assert.equal(view.sent.at(-1).type, "get_parameters");
  assert.match(view.element("tuning-status").textContent, /确认超时/);
  assert.equal(view.element("parameter-version").textContent, "未确认");
  assert.equal(view.element("apply-parameters").disabled, true);
  assert.equal(view.applyParameters(snapshot(write, 2)), false);
  view.timers.expire();
  assert.equal(view.scheduled.size, 0);
  assert.equal(view.sent.length, 3);
  assert.equal(view.element("read-parameters").disabled, false);
  assert.equal(view.element("apply-parameters").disabled, true);
  assert.match(view.element("tuning-status").textContent, /当前参数未知/);
  view.element("read-parameters").emit("click");
  view.applyParameters(snapshot(view.sent.at(-1), 2));
  assert.equal(view.element("parameter-version").textContent, "2");
  assert.equal(view.element("apply-parameters").disabled, false);
});

test("disconnect discards pending edits and reconnect only reads with a new request ID", () => {
  const view = fixture();
  connect(view);
  view.element("pan-kp").value = "0.9";
  view.element("apply-parameters").emit("click");
  const write = view.sent.at(-1);
  view.setConnected(false);
  assert.equal(view.scheduled.size, 0);
  assert.equal(view.element("pan-kp").value, "");
  assert.equal(view.element("pan-kp-actual").textContent, "—");
  assert.equal(view.element("parameter-version").textContent, "未确认");
  assert.equal(view.applyParameters(snapshot(write, 2)), false);
  view.setConnected(true);
  const read = view.sent.at(-1);
  assert.equal(read.type, "get_parameters");
  assert.notEqual(read.request_id, write.request_id);
  assert.equal(view.applyParameters(snapshot(write, 2)), false);
  assert.equal(view.sent.filter(message => message.type === "set_parameters").length, 1);
  view.applyParameters(snapshot(read, 2));
  assert.equal(view.element("pan-kp").value, "-0.1");
});

test("the initial automatic snapshot synchronizes, later unsolicited snapshots are ignored", () => {
  const view = fixture();
  view.setConnected(true);
  assert.equal(view.applyParameters(snapshot(null, 5)), true);
  assert.equal(view.scheduled.size, 0);
  view.element("pan-kp").value = "0.8";
  assert.equal(view.applyParameters(snapshot(null, 6)), false);
  assert.equal(view.element("pan-kp").value, "0.8");
  assert.equal(view.element("parameter-version").textContent, "5");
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
    assert.equal(view.element("parameter-version").textContent, "未确认");
    assert.equal(view.element("apply-parameters").disabled, true);
    assert.equal(view.sent.at(-1).type, "get_parameters");
    view.applyParameters(snapshot(view.sent.at(-1), 2));
    assert.equal(view.element("parameter-version").textContent, "2");
  }
});

test("transport failure allows a fresh read but leaves apply disabled", () => {
  const view = fixture(false);
  view.setConnected(true);
  assert.equal(view.scheduled.size, 0);
  assert.equal(view.element("read-parameters").disabled, false);
  assert.equal(view.element("apply-parameters").disabled, true);
  assert.match(view.element("tuning-status").textContent, /发送失败/);
});
