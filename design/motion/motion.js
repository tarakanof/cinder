const Motion = (() => {
  const clamp = (x) => Math.max(0, Math.min(1, x));
  const smooth = (x) => clamp(x) ** 2 * (3 - 2 * clamp(x));
  const soft = { band: 42, ms: 420, radial: true, style: "feather", quintic: true };
  const variants = {
    current: { name: "Current", band: 16, ms: 180 },
    blink: { name: "Blink", band: 12, ms: 210 },
    feather: { name: "Feather", band: 24, ms: 250 },
    iris: { name: "Iris", band: 10, ms: 310, radial: true },
    soft: { name: "Soft iris", ...soft },
    wake: { name: "Soft iris + eyes", ...soft },
    living: { name: "Living iris", band: 18, ms: 340, radial: true, style: "blink" },
    reverse: { name: "Reverse iris", band: 14, ms: 360, radial: true, style: "iris" },
  };
  function wipe(id, fps) {
    const { band, ms, radial } = variants[id],
      frames = [];
    let pos = 0;
    const end = (radial ? 233 : 466) + band;
    for (let n = 0; pos < end; n++) {
      const u = clamp((n * 1000) / fps / ms),
        prev = pos;
      if (id === "current") {
        const edge = 466 - Math.round((2 * u - u * u) * 482);
        pos = 466 - ((edge - Math.trunc(((edge + 16) * 24) / 482)) & ~1);
      } else if (radial)
        pos = Math.round(end * (variants[id].quintic ? u ** 3 * (10 - 15 * u + 6 * u * u) : smooth(u)));
      else pos = 24 + 2 * Math.round(((end - 24) * (u - 0.05 * Math.sin(Math.PI * 2 * u))) / 2);
      if (!radial) pos = Math.min(pos, prev + 60 - band);
      frames.push({ pos, rows: Math.min(466, pos) - Math.max(0, prev - band) });
    }
    return frames;
  }
  function lid(id, t, side) {
    id = variants[id].style || id;
    const [close, hold, open, lag] = {
      current: [75, 35, 150, 10],
      blink: [72, 42, 166, 0],
      feather: [96, 26, 185, 6],
      iris: [62, 33, 128, 14],
    }[id];
    t -= lag * side;
    if (t <= 0) return 0;
    if (id === "current")
      return t < close ? (t / close) ** 2 : (1 - clamp((t - close - hold) / open)) ** 2;
    return smooth(t / close) * (1 - smooth((t - close - hold) / open));
  }
  function look(id, t, amp) {
    id = variants[id].style || id;
    const duration = { current: 25 + 45 * Math.abs(amp), blink: 108, feather: 185, iris: 92 }[id];
    const u = clamp(t / duration),
      v = u - 1;
    if (id === "current") return 1 + 2.4 * v ** 3 + 1.4 * v ** 2;
    if (id === "feather") return smooth(u);
    if (id === "iris") return 1 + 2.1 * v ** 3 + 1.1 * v ** 2;
    return 1 - (1 - u) ** 3 * (1 + 3 * u);
  }
  function pose(id, t, clip) {
    let x = 0,
      y = 0,
      b = -1;
    if (clip === "read") {
      x = -0.53;
      for (const [at, dx] of [
        [340, 0.32],
        [1050, 0.34],
        [1760, 0.38],
        [2560, -1.04],
      ]) {
        x += dx * look(id, t - at, dx);
      }
      b = t - 2475;
      y = 0.11 - 0.14 * smooth((t - 2560) / 100);
    }
    if (clip === "lids") b = t - 350;
    return { x, y, l: [lid(id, b, 0), lid(id, b, 1)] };
  }
  function transition(id, local, dt, end, leaving, back) {
    const delay = id === "blink" && leaving ? Math.ceil(72 / dt) * dt : 0;
    const age = local - delay;
    const p = pose(id, 0, "still");
    if (id === "blink") {
      const shut = back ? 1 - smooth((age - end - dt) / 166) : smooth(local / 72);
      p.l = [shut, shut];
      p.y = back ? -0.09 * (1 - smooth((age - end - dt) / 225)) : 0;
    }
    if (id === "feather" && back) p.y = -0.18 * (1 - smooth((age - end) / 210));
    if (id === "iris" && back) p.l = [0, 1].map((i) => lid(id, age - end - 60, i));

    if (id === "wake" && back) {
      const shut = 0.78 * (1 - smooth((age - 148) / 200));
      p.l = [shut, shut];
    }
    if (id === "living" && back) {
      const open = smooth((age - 112) / 176);
      p.l = [1 - open, 1 - open];
      p.y =
        -0.16 * (1 - smooth((age - 130) / 250)) + 0.028 * Math.sin(Math.PI * clamp((age - 210) / 190));
    }
    const inward = id === "reverse" && !back;
    if (inward && leaving) {
      const shut = smooth((age - 78) / 112);
      p.l = [shut, shut];
    }
    return { inward, age, p, frame: Math.floor(age / dt + 1e-6) };
  }
  function frameIndex(ms, fps) {
    return Math.floor(((ms + 1.1) * fps) / 1000);
  }
  return { frameIndex, transition, variants, wipe, lid, look, pose, clamp, smooth };
})();
if (typeof module !== "undefined") module.exports = Motion;
