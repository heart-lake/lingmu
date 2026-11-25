import assert from "node:assert/strict";
import test from "node:test";
import { BUFFER_TYPES, createPerformanceMonitor } from "../src/performance_monitor.js";

function snapshot(timestamp = 1000000, sizes = [0, 4, 8, 16]) {
  return { type: "buffer_levels", version: 1, timestamp_us: timestamp,
    buffers: Object.fromEntries(BUFFER_TYPES.map(({ key }, index) =>
      [key, { size: sizes[index], capacity: 16 }])) };
}

function consumerSnapshot(timestamp, consumers) {
  const message = snapshot(timestamp);
  message.buffers.frames.size = Math.max(0, ...consumers.map(consumer => consumer.size));
  message.buffers.frames.consumers = consumers;
  return message;
}

function fixture() {
  let at = 1000;
  const monitor = createPerformanceMonitor({ now: () => at });
  monitor.setConnected(true);
  return { monitor, setTime(value) { at = value; } };
}

function accept(monitor, at, message = snapshot()) {
  return monitor.accept(JSON.stringify(message), at);
}

test("all four watermarks use local arrival time and retain integer zero and full values", () => {
  const { monitor } = fixture();
  assert.equal(accept(monitor, 1050), true);
  for (const [index, { key }] of BUFFER_TYPES.entries()) {
    const series = monitor.state.buffers[key];
    assert.equal(series.latestSize, [0, 4, 8, 16][index]);
    assert.equal(series.capacity, 16);
    assert.equal(series.latestAt, 1050);
    assert.deepEqual(series.points, [{ at: 1050, value: [0, 4, 8, 16][index] }]);
  }
  assert.equal(monitor.state.nowMs, 1050);
});

test("each consumer has a separate chart and history even if sample order changes", () => {
  const { monitor } = fixture();
  assert.equal(accept(monitor, 1000, consumerSnapshot(1000000, [
    { id: 1, size: 4 }, { id: 0, size: 1 }
  ])), true);
  assert.equal(accept(monitor, 1100, consumerSnapshot(1100000, [
    { id: 0, size: 3 }, { id: 1, size: 2 }
  ])), true);
  assert.deepEqual(monitor.chartTypes.value.map(({ key }) => key), [
    "frames-0", "frames-1", "rtp_packets", "detections", "manual_commands"
  ]);
  assert.equal(monitor.chartTypes.value[1].title, "帧缓冲区 · 消费者 1");
  assert.deepEqual(monitor.state.buffers["frames-0"].points, [
    { at: 1000, value: 1 }, { at: 1100, value: 3 }
  ]);
  assert.deepEqual(monitor.state.buffers["frames-1"].points, [
    { at: 1000, value: 4 }, { at: 1100, value: 2 }
  ]);
  assert.equal(monitor.state.buffers["frames-1"].capacity, 16);

  monitor.tick(1600);
  assert.equal(monitor.state.buffers["frames-0"].latestSize, null);
  assert.deepEqual(monitor.state.buffers["frames-1"].points.at(-1), { at: 1600, value: null });
});

test("explicitly empty and legacy samples select the corresponding frame charts", () => {
  const { monitor } = fixture();
  assert.equal(accept(monitor, 1000, snapshot()), true);
  assert.equal(monitor.chartTypes.value[0].key, "frames");
  assert.equal(accept(monitor, 1100, consumerSnapshot(1100000, [])), true);
  assert.deepEqual(monitor.chartTypes.value.map(({ key }) => key), [
    "rtp_packets", "detections", "manual_commands"
  ]);
  assert.equal(accept(monitor, 1200, consumerSnapshot(1200000, [{ id: 0, size: 2 }])), true);
  assert.equal(monitor.chartTypes.value[0].key, "frames-0");
  assert.equal(accept(monitor, 1300, snapshot(1300000)), true);
  assert.equal(monitor.chartTypes.value[0].key, "frames");
  assert.deepEqual(monitor.state.buffers.frames.points, [{ at: 1300, value: 0 }]);
  assert.equal(monitor.state.buffers.rtp_packets.points.length, 4);
});

test("malformed snapshots are rejected atomically and cannot refresh current readings", () => {
  const { monitor } = fixture();
  accept(monitor, 1000);
  for (const mutate of [
    message => { message.type = "status"; },
    message => { message.version = 2; },
    message => { message.timestamp_us = -1; },
    message => { message.timestamp_us = 1.5; },
    message => { message.timestamp_us = Number.MAX_SAFE_INTEGER + 1; },
    message => { message.timestamp_us = "1100000"; },
    message => { delete message.buffers.frames; },
    message => { message.buffers.extra = { size: 0, capacity: 16 }; },
    message => { message.buffers.rtp_packets = null; },
    message => { message.buffers.frames.capacity = 0; },
    message => { message.buffers.frames.capacity = -1; },
    message => { message.buffers.frames.capacity = 16.5; },
    message => { message.buffers.frames.size = -1; },
    message => { message.buffers.frames.size = 17; },
    message => { message.buffers.frames.size = 1.5; },
    message => { message.buffers.frames.size = "1"; },
    message => { message.buffers.manual_commands.size = null; },
    message => { message.buffers.frames.consumers = null; },
    message => { message.buffers.frames.consumers = [null]; },
    message => { message.buffers.frames.consumers = [{ id: -1, size: 2 }]; },
    message => { message.buffers.frames.consumers = [{ id: "0", size: 2 }]; },
    message => { message.buffers.frames.consumers = [{ id: 0, size: 17 }]; },
    message => { message.buffers.frames.consumers = [{ id: 0, size: 1 }, { id: 0, size: 2 }]; }
  ]) {
    const message = snapshot(1100000, [1, 2, 3, 4]);
    mutate(message);
    assert.equal(accept(monitor, 1100, message), false);
    assert.equal(monitor.state.buffers.frames.latestSize, 0);
    assert.equal(monitor.state.buffers.manual_commands.latestSize, 16);
    assert.equal(monitor.state.buffers.frames.latestAt, 1000);
    assert.equal(monitor.state.buffers.frames.points.length, 1);
  }
  for (const invalid of ["{", "[]", "null", "1", new ArrayBuffer(8),
    snapshot(1100000), " ".repeat(4097)])
    assert.equal(monitor.accept(invalid, 1100), false);
  monitor.tick(1500);
  assert.equal(monitor.state.buffers.frames.latestSize, null);
});

test("duplicates and out-of-order samples neither overwrite nor refresh values", () => {
  const { monitor } = fixture();
  accept(monitor, 1000, snapshot(1000000));
  accept(monitor, 1100, snapshot(1100000, [1, 2, 3, 4]));
  assert.equal(accept(monitor, 1200, snapshot(1100000)), false);
  assert.equal(accept(monitor, 1300, snapshot(1050000)), false);
  assert.equal(monitor.state.buffers.frames.latestSize, 1);
  assert.equal(monitor.state.buffers.frames.latestAt, 1100);
  assert.equal(monitor.state.buffers.frames.points.length, 2);
  monitor.tick(1599);
  assert.equal(monitor.state.buffers.frames.latestSize, 1);
  monitor.tick(1600);
  assert.equal(monitor.state.buffers.frames.latestSize, null);
  assert.equal(accept(monitor, 1700, snapshot(1100000)), false);
  assert.equal(accept(monitor, 1800, snapshot(1200000, [2, 3, 4, 5])), true);
  assert.equal(monitor.state.buffers.frames.latestSize, 2);
});

test("missing source samples break curves even when arrivals are close together", () => {
  const { monitor } = fixture();
  accept(monitor, 1000, snapshot(1000000));
  accept(monitor, 1100, snapshot(1100000));
  accept(monitor, 1110, snapshot(1300000));
  assert.deepEqual(monitor.state.buffers.frames.points.map(point => point.value), [0, 0, null, 0]);
  accept(monitor, 1210, snapshot(1400000));
  assert.deepEqual(monitor.state.buffers.frames.points.map(point => point.value), [0, 0, null, 0, 0]);
});

test("timeouts blank current watermarks and insert a single gap while preserving history", () => {
  const { monitor } = fixture();
  accept(monitor, 1000);
  monitor.tick(1500);
  monitor.tick(2000);
  for (const { key } of BUFFER_TYPES) {
    const series = monitor.state.buffers[key];
    assert.equal(series.latestSize, null);
    assert.equal(series.latestAt, null);
    assert.equal(series.capacity, 16);
    assert.equal(series.points.length, 2);
    assert.deepEqual(series.points.at(-1), { at: 1500, value: null });
  }
  assert.match(monitor.state.status, /超时/);
  accept(monitor, 2100, snapshot(2100000, [16, 8, 4, 0]));
  assert.equal(monitor.state.buffers.frames.latestSize, 16);
  assert.equal(monitor.state.buffers.frames.points.length, 3);
});

test("channel or transport loss immediately blanks all current values and rejects late packets", () => {
  const { monitor, setTime } = fixture();
  accept(monitor, 1000);
  setTime(1100);
  monitor.setConnected(false);
  assert.equal(monitor.state.buffers.frames.latestSize, null);
  assert.equal(accept(monitor, 1200, snapshot(1200000)), false);
  assert.equal(monitor.state.buffers.frames.points.length, 2);
  monitor.setConnected(true);
  assert.equal(accept(monitor, 1200, snapshot(1200000)), true);
  monitor.setTransportAvailable(false, 1250);
  assert.equal(monitor.state.buffers.frames.latestSize, null);
  assert.equal(accept(monitor, 1300, snapshot(1300000)), false);
  monitor.setTransportAvailable(true, 1400);
  assert.equal(monitor.state.buffers.frames.latestSize, null);
  assert.equal(accept(monitor, 1500, snapshot(1500000)), true);
});

test("history expires after 10 seconds and stays bounded under a burst", () => {
  const { monitor } = fixture();
  for (let index = 0; index <= 900; ++index)
    accept(monitor, 1000 + index * 100, snapshot(1000000 + index * 100000));
  const series = monitor.state.buffers.frames;
  assert.equal(series.points.length, 101);
  assert.equal(series.points[0].at, 81000);
  for (let index = 1; index <= 1000; ++index)
    accept(monitor, 91000 + index, snapshot(91000000 + index));
  assert.equal(series.points.length, 601);
  monitor.tick(102001);
  assert.deepEqual(series.points, []);
  assert.equal(series.latestSize, null);
});

test("capacity changes reset only that chart to preserve its scale meaning", () => {
  const { monitor } = fixture();
  accept(monitor, 1000);
  const message = snapshot(1100000);
  message.buffers.frames = { size: 17, capacity: 32 };
  accept(monitor, 1100, message);
  assert.equal(monitor.state.buffers.frames.capacity, 32);
  assert.deepEqual(monitor.state.buffers.frames.points, [{ at: 1100, value: 17 }]);
  assert.equal(monitor.state.buffers.rtp_packets.points.length, 2);
});

test("invalid local times and disposed monitors cannot restore stale data", () => {
  const { monitor } = fixture();
  accept(monitor, 1000);
  for (const at of [NaN, Infinity, -1, 999])
    assert.equal(accept(monitor, at, snapshot(1100000)), false);
  assert.equal(monitor.state.nowMs, 1000);
  monitor.dispose();
  monitor.setConnected(true);
  monitor.setTransportAvailable(true);
  assert.equal(accept(monitor, 2000, snapshot(2000000)), false);
  monitor.tick(3000);
  assert.equal(monitor.state.connected, false);
  for (const { key } of BUFFER_TYPES) {
    assert.equal(monitor.state.buffers[key].latestSize, null);
    assert.deepEqual(monitor.state.buffers[key].points, []);
  }
});
