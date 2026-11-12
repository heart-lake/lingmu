import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import test from "node:test";
import { createControlPanel } from "../src/control.js";

test("editing parameters leaves arrow keys with the input and still releases held movement", () => {
  const previousDocument = globalThis.document;
  const previousWindow = globalThis.window;
  const html = readFileSync(new URL("../index.html", import.meta.url), "utf8");
  const elements = new Map([...html.matchAll(/\bid="([^"]+)"/g)]
    .map(match => [match[1], {
      addEventListener() {}, classList: { toggle() {} }
    }]));
  const listeners = new Map();
  globalThis.document = { getElementById: id => elements.get(id) };
  globalThis.window = {
    addEventListener: (type, listener) => listeners.set(type, listener)
  };

  const sent = [];
  const panel = createControlPanel({ send: text => sent.push(JSON.parse(text)) });
  try {
    panel.setConnected(true);
    panel.applyStatus({ mode: "MANUAL" });
    const editor = { closest: () => ({}) };
    const outside = { closest: () => null };
    listeners.get("keydown")({ key: "ArrowRight", target: editor });
    assert.equal(sent.length, 0);

    listeners.get("keydown")({ key: "ArrowRight", target: outside });
    assert.deepEqual(sent.at(-1), { type: "manual", pan_deg_s: 20, tilt_deg_s: 0 });
    listeners.get("keyup")({ key: "ArrowRight", target: editor });
    assert.deepEqual(sent.at(-1), { type: "manual", pan_deg_s: 0, tilt_deg_s: 0 });

    listeners.get("keydown")({ key: "ArrowUp", target: outside });
    listeners.get("blur")();
    assert.deepEqual(sent.at(-1), { type: "manual", pan_deg_s: 0, tilt_deg_s: 0 });
    panel.setConnected(false);
    const count = sent.length;
    listeners.get("keydown")({ key: "ArrowRight", target: outside });
    assert.equal(sent.length, count);
  } finally {
    panel.setConnected(false);
    globalThis.document = previousDocument;
    globalThis.window = previousWindow;
  }
});
