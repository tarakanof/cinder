const test = require("node:test");
const assert = require("node:assert/strict");
const { wipe, lid, pose, transition, variants, look } = require("./motion");
for (const fps of [40, 45, 50, 60]) {
  test(`retained strips at ${fps} fps`, () => {
    for (const id of ["current", "blink", "feather"]) {
      const frames = wipe(id, fps);
      assert.equal(frames[0].pos, 24);
      assert.equal(frames.at(-1).pos, 466 + variants[id].band);
      frames.forEach(({ pos, rows }, i) => {
        assert.equal(pos % 2, 0);
        assert.ok(rows > 0 && rows <= 60);
        if (i) assert.ok(pos > frames[i - 1].pos);
      });
    }
    const iris = wipe("iris", fps);
    assert.equal(iris[0].pos, 0);
    assert.equal(iris.at(-1).pos, 243);
    assert.ok(iris.every(({ pos }, i) => !i || pos >= iris[i - 1].pos));
  });
  test(`blink handoff at ${fps} fps`, () => {
    const dt = 1000 / fps,
      n = wipe("blink", fps).length - 1;
    const sample = (i, back) => transition("blink", i * dt, dt, n * dt, !back, back);
    const first = Math.ceil(72 / dt);
    assert.equal(sample(first - 1, false).frame, -1);
    assert.equal(sample(first, false).frame, 0);
    assert.deepEqual(sample(first, false).p.l, [1, 1]);
    for (let i = 0; i <= n + 1; i++) assert.ok(sample(i, true).p.l.every((l) => l > 0.999999));
    assert.ok(sample(n + 2, true).p.l[0] < 1);
    assert.deepEqual(sample(n + 12, true).p.l, [0, 0]);
    assert.equal(transition("blink", 0, dt, n * dt, false, false).frame, 0);
  });
}
test("current source timing and eyelid curve", () => {
  assert.deepEqual(
    wipe("current", 60).map((f) => f.pos),
    [24, 68, 112, 156, 200, 244, 288, 332, 376, 420, 464, 482],
  );
  assert.equal(lid("current", 37.5, 0), 0.25);
  assert.equal(lid("current", 75, 0), 1);
  assert.equal(lid("current", 185, 0), 0.25);
  assert.equal(lid("current", 270, 1), 0);
});
test("reading fixations and blink endpoints", () => {
  for (const id of Object.keys(variants)) {
    assert.ok(Math.abs(pose(id, 3200, "read").x + 0.53) < 1e-6);
    assert.deepEqual(pose(id, 900, "lids").l, [0, 0]);
    assert.deepEqual(
      pose(
        id,
        { blink: 440, current: 445, feather: 460, iris: 435, soft: 460, wake: 460, living: 440, reverse: 435 }[id],
        "lids",
      ).l,
      [1, 1],
    );
  }
  for (let i = 0; i < 108; i++) assert.ok(look("blink", i, 0.32) < look("blink", i + 1, 0.32));
});
for (const fps of [40, 45, 50, 60]) {
  test(`iris direction, easing and eye cues at ${fps} fps`, () => {
    const dt = 1000 / fps;
    for (const id of ["soft", "living", "reverse"]) {
      const { band, ms } = variants[id],
        frames = wipe(id, fps),
        end = (frames.length - 1) * dt;
      assert.equal(frames[0].pos, 0);
      assert.equal(frames.at(-1).pos, 233 + band);
      assert.ok(frames.every(({ pos }, i) => !i || pos >= frames[i - 1].pos));
      const mid = Math.round(ms / 2 / dt);
      assert.ok(Math.abs(frames[mid].pos / (233 + band) - 0.5) < 0.07);
      const sample = (time, back) => transition(id, time, dt, end, !back, back);
      assert.equal(sample(0, false).inward, id === "reverse");
      assert.equal(sample(0, true).inward, false);
      if (id === "living") {
        assert.deepEqual(sample(100, true).p.l, [1, 1]);
        assert.ok(sample(200, true).p.l[0] > 0.2 && sample(200, true).p.l[0] < 0.8);
        assert.deepEqual(sample(400, true).p.l, [0, 0]);
      }
      if (id === "reverse") assert.deepEqual(sample(190, false).p.l, [1, 1]);
    }
  });
}

for (const fps of [40, 45, 50, 60]) {
  test(`soft iris changes only returning eyelids at ${fps} fps`, () => {
    const dt = 1000 / fps;
    const frames = wipe("soft", fps);
    assert.deepEqual(wipe("wake", fps), frames);
    const end = (frames.length - 1) * dt;
    let previous = 0.78;
    for (let i = 0; i < frames.length; i++) {
      const sample = (id, back) => transition(id, i * dt, dt, end, !back, back);
      assert.deepEqual(sample("wake", false), sample("soft", false));
      const original = sample("soft", true);
      const wake = sample("wake", true);
      const [left, right] = wake.p.l;
      assert.equal(left, right);
      assert.ok(left <= previous && left >= 0);
      if (i * dt <= 148) assert.equal(left, 0.78);
      if (i * dt >= 348) assert.equal(left, 0);
      previous = left;
      original.p.l = wake.p.l;
      assert.deepEqual(wake, original);
    }
  });
}

test("rounded browser timestamps keep each 60 Hz frame", () => {
  const { frameIndex } = require("./motion");
  for (const precision of [0.1, 1]) {
    const stamp = (ms) => Math.round(ms / precision) * precision;
    for (let i = 0; i < 100; i++) {
      const start = i / 100;
      for (let n = 0; n < 180; n++) {
        const elapsed = stamp(start + (n * 1000) / 60) - stamp(start);
        assert.equal(frameIndex(elapsed, 60), n);
      }
    }
  }
  assert.equal(frameIndex(12, 60), 0);
  assert.equal(frameIndex(17, 40), 0);
});
