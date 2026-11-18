import assert from "node:assert/strict";
import test from "node:test";
import { createClockSync } from "../src/clock_sync.js";

function response(request, t2, t3 = t2) {
  const payload = new ArrayBuffer(24);
  const view = new DataView(payload);
  view.setUint8(0, 1);
  view.setUint8(1, 2);
  view.setUint32(4, new DataView(request).getUint32(4));
  view.setBigUint64(8, BigInt(Math.round(t2 * 1000)));
  view.setBigUint64(16, BigInt(Math.round(t3 * 1000)));
  return payload;
}

function acknowledgement(notification) {
  const payload = notification.slice(0, 8);
  new DataView(payload).setUint8(1, 4);
  return payload;
}

function messageType(payload) {
  return new DataView(payload).getUint8(1);
}

function fixture(options = {}) {
  const { autoAck = true, onFailure, ...syncOptions } = options;
  let time = 1000;
  let wall = 1700000000000;
  let sequence = 0;
  const scheduled = new Map();
  const timers = {
    setTimeout(callback, delay) {
      scheduled.set(++sequence, { callback, at: time + delay });
      return sequence;
    },
    clearTimeout(id) {
      scheduled.delete(id);
    }
  };
  const failures = [];
  const sync = createClockSync({
    now: () => time, wallNow: () => wall, timers, ...syncOptions,
    onFailure(message) {
      failures.push(message);
      onFailure?.(message);
    }
  });
  function channel(onSend) {
    const next = {
      readyState: "open", bufferedAmount: 0, sent: [],
      send(data) {
        this.sent.push({ data, at: time });
        if (messageType(data) === 3) {
          if (autoAck)
            this.onmessage({ data: acknowledgement(data) });
          return;
        }
        onSend?.(this, data, time);
      }
    };
    return next;
  }

  function advance(ms) {
    const target = time + ms;
    for (;;) {
      const due = [...scheduled].filter(([, value]) => value.at <= target)
        .sort((a, b) => a[1].at - b[1].at)[0];
      if (!due)
        break;
      scheduled.delete(due[0]);
      const at = Math.max(time, due[1].at);
      wall += at - time;
      time = at;
      due[1].callback();
    }
    wall += target - time;
    time = target;
  }

  function sleep(monotonicMs, wallMs = monotonicMs) {
    time += monotonicMs;
    wall += wallMs;
  }

  function answer(channel, index, offset = 5000, processingMs = 0) {
    const request = channel.sent[index];
    const network = time - request.at - processingMs;
    channel.onmessage({ data: response(request.data,
      request.at + offset + network / 2, request.at + offset + network / 2 + processingMs) });
  }

  return { sync, channel, scheduled, timers, failures, advance, sleep, answer, now: () => time };
}

test("empty-packet downlink delay averages half the full elapsed time including board processing", () => {
  const view = fixture({ sampleCount: 6 });
  const delays = [5, 2, 40, 1, 4, 3];
  const processing = [90, 0, 400, 1, 50, 10];
  const offset = 1234.5;
  const channel = view.channel((channel, request, t1) => {
    const index = channel.sent.length - 1;
    const t2 = t1 + offset + delays[index];
    view.timers.setTimeout(() => channel.onmessage({ data: response(request, t2,
      t2 + processing[index]) }), delays[index] * 2 + processing[index]);
  });
  view.sync.attach(channel);
  assert.equal(channel.binaryType, "arraybuffer");
  assert.deepEqual([...new Uint8Array(channel.sent[0].data)], [1, 1, 0, 0, 0, 0, 0, 1]);
  assert.equal(view.sync.toEdgeTime(1000), null);
  assert.equal(view.sync.state.emptyPacketDownlinkMs, null);
  view.advance(1200);
  assert.equal(view.sync.state.valid, true);
  assert.equal(view.sync.state.sampleCount, 5);
  assert.equal(view.sync.state.offsetMs, offset);
  // Elapsed times are 100, 4, 480, 3, 58, 16 ms; the lowest five halves average 18.1 ms.
  assert.equal(view.sync.state.emptyPacketDownlinkMs, 18.1);
  assert.equal(view.sync.state.phase, "complete");
  assert.equal(view.sync.toEdgeTime(2200), 3434.5);
  assert.equal(view.scheduled.size, 0);
  view.sync.dispose();
  assert.equal(view.sync.state.emptyPacketDownlinkMs, null);
  assert.equal(view.scheduled.size, 0);
});

test("sample ranking uses half the full elapsed time and offset uses those same five samples", () => {
  const view = fixture({ sampleCount: 6 });
  const networkRoundTrips = [2, 4, 6, 8, 10, 12];
  const processing = [100, 0, 0, 0, 0, 0];
  const offsets = [1000, 2000, 3000, 4000, 5000, 6000];
  const channel = view.channel((channel, request, t1) => {
    const index = channel.sent.length - 1;
    const t2 = t1 + offsets[index] + networkRoundTrips[index] / 2;
    view.timers.setTimeout(() => channel.onmessage({
      data: response(request, t2, t2 + processing[index])
    }), networkRoundTrips[index] + processing[index]);
  });
  view.sync.attach(channel);
  view.advance(400);
  assert.equal(view.sync.state.phase, "complete");
  assert.equal(view.sync.state.sampleCount, 5);
  // The first sample has the shortest network time but the longest full elapsed time.
  // Select samples 2–6: delays [2, 3, 4, 5, 6], offsets [2000, 3000, 4000, 5000, 6000].
  assert.equal(view.sync.state.emptyPacketDownlinkMs, 4);
  assert.equal(view.sync.state.offsetMs, 4000);
  assert.equal(view.sync.toEdgeTime(500), 4500);
  assert.equal(view.failures.length, 0);
  view.sync.dispose();
});

test("asymmetric network paths retain their expected offset bias", () => {
  const view = fixture({ sampleCount: 3 });
  const channel = view.channel((channel, request, t1) => {
    view.timers.setTimeout(() => channel.onmessage({
      data: response(request, t1 + 5000 + 5, t1 + 5000 + 5 + 7)
    }), 5 + 7 + 15);
  });
  view.sync.attach(channel);
  view.advance(150);
  assert.equal(view.sync.state.offsetMs, 4995);
  assert.equal(view.sync.state.emptyPacketDownlinkMs, 13.5);
});

test("malformed replies, board processing beyond elapsed time, impossible timestamps and unknown or duplicate replies are rejected", () => {
  const view = fixture({ sampleCount: 3 });
  const channel = view.channel();
  view.sync.attach(channel);
  view.advance(10);
  const request = channel.sent[0];
  const valid = () => response(request.data, request.at + 5005);
  const mutations = [
    payload => new DataView(payload).setUint8(0, 2),
    payload => new DataView(payload).setUint8(1, 1),
    payload => new DataView(payload).setUint16(2, 1),
    payload => new DataView(payload).setUint32(4, 999),
    payload => new DataView(payload).setBigUint64(8, 9007199254740992n),
    payload => new DataView(payload).setBigUint64(16, 9007199254740992n),
    payload => new DataView(payload).setBigUint64(16, 1n),
    payload => new DataView(payload).setBigUint64(16, 6020000n)
  ];
  for (const mutate of mutations) {
    const payload = valid();
    mutate(payload);
    channel.onmessage({ data: payload });
  }
  for (const payload of ["reply", null, new ArrayBuffer(8), new ArrayBuffer(25), new Uint8Array(24)])
    channel.onmessage({ data: payload });
  assert.equal(view.sync.state.valid, false);
  view.answer(channel, 0);
  channel.onmessage({ data: response(request.data, request.at + 10005) });
  view.advance(50);
  view.answer(channel, 1);
  view.advance(50);
  view.answer(channel, 2);
  assert.equal(view.sync.state.valid, true);
  assert.equal(view.sync.state.sampleCount, 3);
  assert.equal(view.sync.state.offsetMs, 5000);
});

test("retained bufferedAmount does not block the bounded startup batch or completion confirmation", () => {
  const view = fixture({ autoAck: false });
  const channel = view.channel((channel, request, t1) => {
    view.timers.setTimeout(() => channel.onmessage({ data: response(request, t1 + 5005) }), 10);
  });
  const send = channel.send;
  channel.send = function (data) {
    // Browser sends and replies succeed even while this counter retains prior bytes.
    this.bufferedAmount += data.byteLength;
    send.call(this, data);
  };
  view.sync.attach(channel);
  view.advance(10);
  assert.equal(channel.bufferedAmount, 8);
  assert.equal(view.sync.state.phase, "sampling");
  view.advance(990);
  assert.equal(channel.sent.filter(message => messageType(message.data) === 1).length, 20);
  assert.equal(channel.sent.length, 21);
  assert.equal(channel.bufferedAmount, 21 * 8);
  assert.equal(view.sync.state.phase, "confirming");
  assert.equal(view.sync.state.sampleCount, 5);
  assert.equal(view.sync.state.valid, false);
  const notification = channel.sent[20].data;
  assert.equal(messageType(notification), 3);

  view.advance(200);
  assert.equal(channel.sent.length, 22);
  assert.equal(channel.bufferedAmount, 22 * 8);
  assert.deepEqual(new Uint8Array(channel.sent[21].data), new Uint8Array(notification));
  channel.onmessage({ data: acknowledgement(notification) });
  assert.equal(view.sync.state.phase, "complete");
  assert.equal(view.sync.state.valid, true);
  assert.equal(view.sync.state.offsetMs, 5000);
  assert.equal(view.sync.state.emptyPacketDownlinkMs, 5);
  assert.equal(view.failures.length, 0);
  assert.equal(view.scheduled.size, 0);
  view.advance(60000);
  assert.equal(channel.sent.length, 22);
});

test("timed-out replies and real send failures cannot create a clock mapping", () => {
  const view = fixture({ sampleCount: 3 });
  const channel = view.channel();
  view.sync.attach(channel);
  const old = channel.sent[0];
  let sendFailures = 0;
  channel.send = () => {
    ++sendFailures;
    throw new Error("send failure");
  };
  view.advance(1100);
  channel.onmessage({ data: response(old.data, old.at + 5000) });
  assert.equal(sendFailures, 2);
  assert.equal(view.sync.state.valid, false);
  assert.equal(view.sync.toEdgeTime(view.now()), null);
  assert.match(view.sync.state.status, /样本不足/);
  assert.equal(view.sync.state.phase, "failed");
  assert.equal(view.failures.length, 1);
  const attempts = channel.sent.length;
  view.advance(60000);
  assert.equal(channel.sent.length, attempts);
  assert.equal(sendFailures, 2);
  assert.equal(view.scheduled.size, 0);
});

test("pending replies may arrive out of order, but fewer than three valid samples are insufficient", () => {
  const view = fixture({ sampleCount: 3 });
  const channel = view.channel();
  view.sync.attach(channel);
  view.advance(110);
  view.answer(channel, 2);
  view.answer(channel, 0);
  assert.equal(view.sync.state.valid, false);
  view.advance(1000);
  view.answer(channel, 1);
  assert.equal(view.sync.state.valid, false);
  assert.match(view.sync.state.status, /样本不足/);
});

test("a completed mapping never expires or resamples after visibility, transport or clock changes", () => {
  for (const interruption of ["hidden", "transport", "timer", "sleep", "clock-step"]) {
    const view = fixture({ sampleCount: 3 });
    const channel = view.channel((channel, request, t1) => {
      view.timers.setTimeout(() => channel.onmessage({ data: response(request, t1 + 5005) }), 10);
    });
    view.sync.attach(channel);
    view.advance(200);
    assert.equal(view.sync.state.valid, true);
    assert.equal(view.sync.state.phase, "complete");
    const sent = channel.sent.length;
    assert.equal(sent, 4);
    assert.equal(view.scheduled.size, 0);
    view.advance(120000);
    assert.equal(view.sync.toEdgeTime(view.now()), view.now() + 5000);
    if (interruption === "hidden") {
      view.sync.setVisible(false);
      assert.equal(view.sync.toEdgeTime(view.now()), view.now() + 5000);
      view.sync.setTransportAvailable(false);
      view.sync.setTransportAvailable(true);
      assert.equal(view.scheduled.size, 0);
      view.sync.setVisible(true);
    } else if (interruption === "transport") {
      view.sync.setTransportAvailable(false);
      assert.equal(view.sync.toEdgeTime(view.now()), null);
      view.sync.setTransportAvailable(true);
    } else {
      view.sleep(interruption === "timer" ? 10000 : 0,
        interruption === "clock-step" ? -10000 : 10000);
      assert.equal(view.sync.toEdgeTime(view.now()), view.now() + 5000);
    }
    view.advance(60000);
    assert.equal(view.sync.state.valid, true, interruption);
    assert.equal(view.sync.state.offsetMs, 5000, interruption);
    assert.equal(view.sync.state.phase, "complete", interruption);
    assert.equal(channel.sent.length, sent, interruption);
    assert.equal(view.scheduled.size, 0, interruption);
    assert.equal(view.failures.length, 0, interruption);
  }
});

test("completion is sent only after the whole batch and only its matching ACK enables the mapping", () => {
  const view = fixture({ sampleCount: 4, autoAck: false });
  const channel = view.channel();
  view.sync.attach(channel);
  channel.onmessage({ data: acknowledgement(channel.sent[0].data) });
  assert.equal(view.sync.state.phase, "sampling");
  for (let index = 0; index < 3; ++index) {
    view.advance(index === 0 ? 10 : 50);
    view.answer(channel, index);
  }
  assert.equal(channel.sent.length, 3);
  assert.equal(view.sync.state.phase, "sampling");
  assert.equal(view.sync.state.valid, false);
  view.advance(50);
  assert.equal(channel.sent.length, 4);
  assert.equal(view.sync.state.phase, "sampling");
  view.answer(channel, 3);
  assert.equal(channel.sent.length, 5);
  const notification = channel.sent[4].data;
  assert.deepEqual([...new Uint8Array(notification)], [1, 3, 0, 0, 0, 0, 0, 5]);
  assert.equal(view.sync.state.phase, "confirming");
  assert.equal(view.sync.state.offsetMs, 5000);
  assert.equal(view.sync.state.valid, false);
  assert.equal(view.sync.toEdgeTime(view.now()), null);

  for (const mutate of [
    payload => new DataView(payload).setUint8(0, 2),
    payload => new DataView(payload).setUint8(1, 3),
    payload => new DataView(payload).setUint16(2, 1),
    payload => new DataView(payload).setUint32(4, 999)
  ]) {
    const payload = acknowledgement(notification);
    mutate(payload);
    channel.onmessage({ data: payload });
  }
  for (const payload of ["ack", new ArrayBuffer(7), new ArrayBuffer(9),
    new Uint8Array(acknowledgement(notification))])
    channel.onmessage({ data: payload });
  channel.onmessage({ data: response(channel.sent[0].data, 99999) });
  assert.equal(view.sync.state.phase, "confirming");
  assert.equal(view.sync.state.valid, false);
  assert.equal(view.sync.state.offsetMs, 5000);

  view.advance(200);
  assert.equal(channel.sent.length, 6);
  assert.deepEqual(new Uint8Array(channel.sent[5].data), new Uint8Array(notification));
  assert.equal(channel.sent.filter(message => messageType(message.data) === 1).length, 4);
  channel.onmessage({ data: acknowledgement(notification) });
  assert.equal(view.sync.state.phase, "complete");
  assert.equal(view.sync.state.valid, true);
  assert.equal(view.sync.toEdgeTime(view.now()), view.now() + 5000);
  assert.equal(view.scheduled.size, 0);
  channel.onmessage({ data: acknowledgement(notification) });
  channel.onmessage({ data: response(channel.sent[0].data, 99999) });
  view.advance(120000);
  assert.equal(channel.sent.length, 6);
  assert.equal(view.sync.state.offsetMs, 5000);
  assert.equal(view.failures.length, 0);
});

test("exhausting completion notifications fails once and a late ACK cannot revive the session", () => {
  const view = fixture({ sampleCount: 3, autoAck: false });
  const channel = view.channel((channel, request, t1) => {
    view.timers.setTimeout(() => channel.onmessage({ data: response(request, t1 + 5005) }), 10);
  });
  view.sync.attach(channel);
  view.advance(2500);
  const notifications = channel.sent.filter(message => messageType(message.data) === 3);
  assert.equal(notifications.length, 10);
  assert.equal(channel.sent.filter(message => messageType(message.data) === 1).length, 3);
  assert.ok(notifications.every(message => new DataView(message.data).getUint32(4) ===
    new DataView(notifications[0].data).getUint32(4)));
  for (let index = 1; index < notifications.length; ++index)
    assert.equal(notifications[index].at - notifications[index - 1].at, 200);
  assert.equal(view.sync.state.phase, "failed");
  assert.equal(view.sync.state.valid, false);
  assert.equal(view.sync.state.offsetMs, null);
  assert.equal(view.sync.state.emptyPacketDownlinkMs, null);
  assert.match(view.sync.state.status, /确认超时/);
  assert.equal(view.failures.length, 1);
  const status = view.sync.state.status;
  channel.onmessage({ data: acknowledgement(notifications[0].data) });
  channel.onopen();
  view.advance(120000);
  assert.equal(view.sync.state.phase, "failed");
  assert.equal(view.sync.state.status, status);
  assert.equal(view.sync.toEdgeTime(view.now()), null);
  assert.equal(channel.sent.length, 13);
  assert.equal(view.failures.length, 1);
  assert.equal(view.scheduled.size, 0);
});

test("interrupted sampling or confirmation fails permanently instead of restarting", () => {
  for (const phase of ["sampling", "confirming"]) {
    for (const interruption of ["hidden", "transport", "timer", "sleep", "clock-step", "close", "error"]) {
      const view = fixture({ sampleCount: 3, autoAck: false });
      const channel = view.channel((channel, request, t1) => {
        if (phase === "confirming")
          view.timers.setTimeout(() => channel.onmessage({ data: response(request, t1 + 5005) }), 10);
      });
      view.sync.attach(channel);
      if (phase === "confirming")
        view.advance(200);
      assert.equal(view.sync.state.phase, phase);
      if (interruption === "hidden")
        view.sync.setVisible(false);
      else if (interruption === "transport")
        view.sync.setTransportAvailable(false);
      else if (interruption === "close" || interruption === "error") {
        channel.readyState = "closed";
        channel[interruption === "close" ? "onclose" : "onerror"]();
      } else {
        view.sleep(interruption === "timer" ? 10000 : 0,
          interruption === "clock-step" ? -10000 : 10000);
        view.advance(200);
      }
      assert.equal(view.sync.state.phase, "failed", `${phase}: ${interruption}`);
      assert.equal(view.sync.state.valid, false);
      assert.equal(view.failures.length, 1);
      const sent = channel.sent.length;
      const status = view.sync.state.status;
      view.sync.setVisible(true);
      view.sync.setTransportAvailable(true);
      channel.readyState = "open";
      channel.onopen();
      view.advance(60000);
      assert.equal(channel.sent.length, sent);
      assert.equal(view.sync.state.phase, "failed");
      assert.equal(view.sync.state.status, status);
      assert.equal(view.scheduled.size, 0);
      assert.equal(view.failures.length, 1);
    }
  }
});

test("detach, replacement and disposal ignore stale handlers, replies and timer callbacks", () => {
  const view = fixture({ sampleCount: 3 });
  const first = view.channel();
  view.sync.attach(first);
  const staleMessage = first.onmessage;
  const staleOpen = first.onopen;
  const staleTimer = [...view.scheduled.values()][0].callback;
  const firstRequest = first.sent[0];
  view.sync.detach();
  assert.equal(first.onmessage, null);
  assert.equal(view.scheduled.size, 0);
  const second = view.channel();
  view.sync.attach(second);
  assert.notEqual(new DataView(second.sent[0].data).getUint32(4),
    new DataView(firstRequest.data).getUint32(4));
  staleMessage({ data: response(firstRequest.data, firstRequest.at + 5000) });
  staleOpen();
  staleTimer();
  assert.equal(second.sent.length, 1);
  view.advance(10);
  view.answer(second, 0);
  view.advance(50);
  view.answer(second, 1);
  view.advance(50);
  view.answer(second, 2);
  assert.equal(view.sync.state.valid, true);
  view.sync.dispose();
  view.sync.attach(first);
  staleOpen();
  assert.equal(view.sync.toEdgeTime(view.now()), null);
  assert.equal(view.sync.state.connected, false);
  assert.equal(view.scheduled.size, 0);
});
