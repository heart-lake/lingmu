import assert from "node:assert/strict";
import test from "node:test";
import { createVideoLatency } from "../src/video_latency.js";

const MODULUS = 2 ** 32;
const HALF_PERIOD_MS = MODULUS / 90 / 2;

function anchor({ originUs = 10000000n, rtp = 500000, ssrc = 1, rate = 90000 } = {}) {
  const data = new ArrayBuffer(24);
  const view = new DataView(data);
  view.setUint8(0, 1);
  view.setUint8(1, 5);
  view.setUint32(4, ssrc);
  view.setBigUint64(8, originUs);
  view.setUint32(16, rtp);
  view.setUint32(20, rate);
  return data;
}

function fixture({ rtp = 500000, originUs = 10000000n } = {}) {
  let time = 1000;
  let offset = 9000;
  const latency = createVideoLatency({
    now: () => time,
    toEdgeTime: at => offset === null ? null : at + offset
  });
  function frame(at, elapsedMs, delay = 50, metadata = {}) {
    time = at;
    latency.sample(at, {
      rtpTimestamp: (rtp + Math.round(elapsedMs * 90)) % MODULUS,
      presentationTime: Number(originUs) / 1000 + elapsedMs + delay - (offset ?? 9000),
      ...metadata
    });
  }
  return {
    latency, frame, data: anchor({ rtp, originUs }),
    setOffset(value) { offset = value; },
    setTime(value) { time = value; }
  };
}

test("the first frame submitted for composition uses the transmitted anchor even after initial frames are lost", () => {
  const { latency, frame, data } = fixture();
  frame(1100, 100);
  assert.equal(latency.state.latestMs, null);
  assert.equal(latency.state.points.length, 0);
  assert.equal(latency.acceptAnchor(data), true);
  frame(1200, 200, 70);
  assert.equal(latency.state.latestMs, 70);
  assert.equal(latency.state.latestAt, 1200);
  assert.deepEqual(latency.state.points, [{ at: 1200, value: 70 }]);
});

test("random RTP origins near the boundary unwrap initial and subsequent frame timestamps", () => {
  const { latency, frame, data } = fixture({ rtp: MODULUS - 4500 });
  latency.acceptAnchor(data);
  frame(1030, 30, 40);
  assert.equal(latency.state.latestMs, 40);
  frame(1070, 70, 55);
  assert.equal(latency.state.latestMs, 55);
  frame(1120, 120, 60);
  assert.equal(latency.state.latestMs, 60);

  const late = fixture({ rtp: MODULUS - 4500 });
  late.latency.acceptAnchor(late.data);
  late.frame(1070, 70, 65);
  assert.equal(late.latency.state.latestMs, 65);
});

test("the RTP timeline remains continuous across multiple wraps while frames are observed", () => {
  const { latency, frame, data } = fixture({ rtp: MODULUS - 10 });
  latency.acceptAnchor(data);
  for (let elapsed = 0; elapsed < HALF_PERIOD_MS * 5; elapsed += HALF_PERIOD_MS / 2) {
    frame(1000 + elapsed, elapsed, 45);
    assert.ok(Math.abs(latency.state.latestMs - 45) < 0.01);
  }
});

test("malformed anchors, unsafe integers, and conflicting anchors never replace the mapping", () => {
  const { latency, frame, data } = fixture();
  const badVersion = data.slice(0);
  new DataView(badVersion).setUint8(0, 2);
  const badType = data.slice(0);
  new DataView(badType).setUint8(1, 9);
  const badReserved = data.slice(0);
  new DataView(badReserved).setUint16(2, 1);
  for (const invalid of ["anchor", new Uint8Array(data), data.slice(0, 23), badVersion,
    badType, badReserved, anchor({ rate: 1000 }),
    anchor({ originUs: BigInt(Number.MAX_SAFE_INTEGER) + 1n })])
    assert.equal(latency.acceptAnchor(invalid), false);
  assert.equal(latency.state.anchorReady, false);
  assert.equal(latency.acceptAnchor(data), true);
  assert.equal(latency.acceptAnchor(data.slice(0)), true);
  assert.equal(latency.acceptAnchor(anchor({ rtp: 500001 })), false);
  assert.equal(latency.acceptAnchor(anchor({ ssrc: 2 })), false);
  assert.equal(latency.acceptAnchor(anchor({ originUs: 10000001n })), false);
  frame(1000, 0, 50);
  assert.equal(latency.state.latestMs, 50);
});

test("missing frame metadata and invalid clock mappings clear the current value and break the graph", () => {
  const { latency, frame, data, setOffset } = fixture();
  latency.acceptAnchor(data);
  frame(1000, 0);
  frame(1100, 100, 50, { rtpTimestamp: undefined });
  assert.equal(latency.state.latestMs, null);
  assert.equal(latency.state.latestAt, null);
  assert.deepEqual(latency.state.points.at(-1), { at: 1100, value: null });
  assert.match(latency.state.status, /缺少/);
  frame(1110, 110);
  assert.equal(latency.state.latestMs, 50);
  setOffset(null);
  frame(1120, 120);
  assert.equal(latency.state.latestMs, null);
  assert.match(latency.state.status, /校时/);
  setOffset(9000);
  frame(1130, 130);
  assert.equal(latency.state.latestMs, 50);
  frame(1140, 140, 50, { presentationTime: undefined, expectedDisplayTime: 1200 });
  assert.equal(latency.state.latestMs, null);
  assert.equal(latency.state.points.at(-1).value, null);
  frame(1145, 145, 50, { presentationTime: NaN });
  assert.equal(latency.state.latestMs, null);
  frame(1150, 150, 50, { rtpTimestamp: MODULUS });
  assert.equal(latency.state.latestMs, null);
  latency.sample(1160, undefined);
  assert.equal(latency.state.latestMs, null);
});

test("negative delay is unavailable rather than zero and following frames still use the same timeline", () => {
  const { latency, frame, data } = fixture();
  latency.acceptAnchor(data);
  frame(1000, 0, 50);
  frame(1100, 100, -0.5);
  assert.equal(latency.state.latestMs, null);
  assert.equal(latency.state.points.at(-1).value, null);
  assert.match(latency.state.status, /精度/);
  frame(1200, 200, 35);
  assert.equal(latency.state.latestMs, 35);
});

test("client latency uses the frame's browser timestamps without capture timing or clock sync", () => {
  const { latency, data, setOffset } = fixture();
  const { client } = latency.state;
  setOffset(null);
  latency.sample(1000, { receiveTime: 960, presentationTime: 990.5 });
  assert.equal(client.latestMs, 30.5);
  assert.equal(latency.state.latestMs, null);

  latency.acceptAnchor(data);
  latency.sample(1100, { rtpTimestamp: 500000, receiveTime: 1080, presentationTime: 1090 });
  assert.deepEqual(client.points.at(-1), { at: 1100, value: 10 });
  assert.equal(latency.state.latestMs, null);

  setOffset(9000);
  latency.sample(1200, { receiveTime: 1185, presentationTime: 1185 });
  assert.equal(client.latestMs, 0);
  assert.equal(latency.state.latestMs, null);
});

test("client latency requires valid reception and composition times for the same frame", () => {
  const { latency, frame, data } = fixture();
  const { client } = latency.state;
  latency.acceptAnchor(data);
  frame(1080, 0, 50, { receiveTime: 1035 });
  assert.equal(client.latestMs, 15);
  assert.equal(client.latestAt, 1080);
  assert.equal(latency.state.latestMs, 50);

  frame(1180, 100, 55, { expectedDisplayTime: 1170 });
  assert.equal(client.latestMs, null);
  assert.equal(client.latestAt, null);
  assert.deepEqual(client.points.at(-1), { at: 1180, value: null });
  assert.equal(latency.state.latestMs, 55);

  frame(1280, 200, 50, { receiveTime: 1225, presentationTime: undefined });
  assert.equal(client.latestMs, null);
  assert.equal(latency.state.latestMs, null);

  frame(1380, 300, 60, { receiveTime: 1361 });
  assert.equal(client.latestMs, null);
  assert.equal(latency.state.latestMs, 60);
  frame(1390, 310, 60, { receiveTime: -1 });
  assert.equal(client.latestMs, null);

  frame(1480, 400, 50, { receiveTime: 1425 });
  assert.equal(client.latestMs, 25);
  latency.tick(2480);
  assert.equal(client.latestMs, null);
  assert.deepEqual(client.points.at(-1), { at: 2480, value: null });
});

test("display latency uses the frame's expected display and submission times even if the callback runs late", () => {
  const { latency, setOffset } = fixture();
  const { display } = latency.state;
  setOffset(null);
  latency.sample(1000, { presentationTime: 960, expectedDisplayTime: 985.75 });
  assert.deepEqual(display.points, [{ at: 1000, value: 25.75 }]);
  assert.equal(latency.state.client.latestMs, null);
  assert.equal(latency.state.latestMs, null);

  latency.sample(1100, { presentationTime: 1100, expectedDisplayTime: 1100 });
  assert.equal(display.latestMs, 0);
  latency.tick(2100);
  assert.equal(display.latestMs, null);
  assert.deepEqual(display.points.at(-1), { at: 2100, value: null });
  latency.reset();
  assert.deepEqual(display.points, []);
});

test("invalid expected display times break only the display series until a valid frame arrives", () => {
  const { latency, frame, data } = fixture();
  const { display } = latency.state;
  latency.acceptAnchor(data);
  frame(1080, 0, 50, { receiveTime: 1040, expectedDisplayTime: 1085 });
  assert.equal(display.latestMs, 35);

  for (const [i, expectedDisplayTime] of [undefined, NaN, 1000].entries()) {
    const elapsed = (i + 1) * 100;
    frame(1080 + elapsed, elapsed, 50, { receiveTime: 1040 + elapsed, expectedDisplayTime });
    assert.equal(display.latestMs, null);
    assert.equal(display.latestAt, null);
    assert.equal(latency.state.latestMs, 50);
    assert.equal(latency.state.client.latestMs, 10);
  }
  assert.deepEqual(display.points.at(-1), { at: 1180, value: null });
  frame(1480, 400, 50, { expectedDisplayTime: 1467 });
  assert.equal(display.latestMs, 17);
  frame(1580, 500, 50, { presentationTime: undefined, expectedDisplayTime: 1590 });
  assert.equal(display.latestMs, null);
});

test("duplicates do not produce additional delay samples and reversed timestamps are rejected", () => {
  const { latency, frame, data } = fixture();
  latency.acceptAnchor(data);
  frame(1000, 0, 40);
  frame(1050, 0, 90);
  assert.equal(latency.state.latestMs, 40);
  assert.equal(latency.state.latestAt, 1000);
  frame(1100, 100, 40);
  frame(1150, 50, 50);
  assert.equal(latency.state.latestMs, null);
  assert.match(latency.state.status, /顺序/);
  frame(1200, 200, 40);
  assert.equal(latency.state.latestMs, 40);
});

test("a half-period without an observed frame cannot silently guess the RTP wrap count", () => {
  const initial = fixture();
  initial.latency.acceptAnchor(initial.data);
  initial.frame(1000 + HALF_PERIOD_MS, HALF_PERIOD_MS, 40);
  assert.equal(initial.latency.state.latestMs, null);
  assert.match(initial.latency.state.status, /跨度过长/);

  const active = fixture();
  active.latency.acceptAnchor(active.data);
  active.frame(1000, 0, 40);
  active.latency.suspend("页面已隐藏", 1100);
  active.frame(1000 + HALF_PERIOD_MS, HALF_PERIOD_MS, 40);
  assert.equal(active.latency.state.latestMs, null);
  assert.match(active.latency.state.status, /跨度过长/);
  active.frame(1100 + HALF_PERIOD_MS, HALF_PERIOD_MS + 100, 40);
  assert.equal(active.latency.state.latestMs, null);
});

test("short suspensions keep the fixed anchor, stale readings disappear, and old graph points expire", () => {
  const { latency, frame, data } = fixture();
  latency.acceptAnchor(data);
  frame(1000, 0, 50);
  latency.suspend("视频已暂停", 1050);
  assert.equal(latency.state.anchorReady, true);
  assert.equal(latency.state.latestMs, null);
  assert.equal(latency.state.points.at(-1).value, null);
  frame(1100, 100, 60);
  assert.equal(latency.state.latestMs, 60);
  latency.tick(2099);
  assert.equal(latency.state.latestMs, 60);
  latency.tick(2100);
  assert.equal(latency.state.latestMs, null);
  assert.equal(latency.state.nowMs, 2100);
  assert.equal(latency.state.points.at(-1).value, null);
  latency.tick(12101);
  assert.deepEqual(latency.state.points, []);
  assert.equal(latency.state.nowMs, 12101);
});

test("plotting is bounded and throttled without throttling the RTP timeline or latest sample", () => {
  const { latency, frame, data } = fixture();
  latency.acceptAnchor(data);
  for (let elapsed = 0; elapsed <= 90000; elapsed += 10)
    frame(1000 + elapsed, elapsed, 30 + elapsed / 10000);
  assert.equal(latency.state.latestMs, 39);
  assert.equal(latency.state.points.length, 101);
  assert.equal(latency.state.points[0].at, 81000);
  assert.equal(latency.state.points.at(-1).at, 91000);
  frame(91010, 90010, 43);
  assert.equal(latency.state.latestMs, 43);
  assert.equal(latency.state.points.at(-1).at, 91000);
});

test("reset binds a new stream and disposal prevents late frames or anchors from restoring data", () => {
  const { latency, frame, data, setTime } = fixture();
  latency.acceptAnchor(data);
  frame(1000, 0);
  setTime(2000);
  latency.reset();
  assert.equal(latency.state.anchorReady, false);
  assert.equal(latency.state.latestMs, null);
  assert.deepEqual(latency.state.points, []);
  assert.equal(latency.state.nowMs, 2000);
  assert.equal(latency.acceptAnchor(anchor({ originUs: 11000000n, rtp: 77 })), true);
  latency.sample(2000, { rtpTimestamp: 77, presentationTime: 2050 });
  assert.equal(latency.state.latestMs, 50);
  latency.dispose();
  assert.equal(latency.state.anchorReady, false);
  assert.equal(latency.acceptAnchor(data), false);
  frame(3000, 2000);
  assert.equal(latency.state.latestMs, null);
  assert.deepEqual(latency.state.points, []);
});

test("unsupported browsers retain their capability status regardless of anchor arrival order", () => {
  for (const anchorFirst of [false, true]) {
    const { latency, frame, data } = fixture();
    if (anchorFirst)
      assert.equal(latency.acceptAnchor(data), true);
    latency.setUnsupported();
    if (!anchorFirst)
      assert.equal(latency.acceptAnchor(data), true);
    assert.equal(latency.state.anchorReady, true);
    assert.match(latency.state.status, /不支持/);
    assert.equal(latency.acceptAnchor(data.slice(0)), true);
    latency.suspend("视频已暂停", 1050);
    latency.tick(1100);
    frame(1200, 200);
    assert.match(latency.state.status, /不支持/);
    assert.equal(latency.state.latestMs, null);
    assert.deepEqual(latency.state.points, []);

    latency.reset();
    assert.equal(latency.state.anchorReady, false);
    assert.match(latency.state.status, /等待/);
    assert.equal(latency.acceptAnchor(data), true);
    frame(1300, 300);
    assert.equal(latency.state.latestMs, 50);
    assert.match(latency.state.status, /正在测量/);
  }
});
