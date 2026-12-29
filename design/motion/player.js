const $ = (id) => document.getElementById(id);
const { variants, wipe, pose, smooth, clamp } = Motion;
const trio = ["soft", "living", "reverse"];
const designs = ["wake", "all", ...trio, "iris", "blink", "feather"];
const title = (id) => (id === "all" ? "All three" : variants[id].name);
let panels = [];
const clips = {
  tour: ["Round trip", 3000],
  out: ["Leave", 1120],
  enter: ["Return", 1200],
  read: ["Reading", 3360],
  lids: ["Blink", 1100],
  pages: ["Pages", 1300],
};
const requested = new URLSearchParams(location.search).get("variant");
let design = designs.includes(requested) ? requested : "wake",
  clip = design === "wake" ? "enter" : "tour",
  fps = 60,
  t = 0,
  running = true,
  last = 0,
  plans = {};
const tau = Math.PI * 2;
const weather = new Image();
weather.src = "../faces/shots/at4-rays.png";
function surface() {
  const c = document.createElement("canvas");
  c.width = c.height = 466;
  return c.getContext("2d");
}
const old = surface(),
  fresh = surface();
function arc(c, r, a, b, color, w) {
  c.beginPath();
  c.arc(233, 233, r, a, b);
  c.strokeStyle = color;
  c.lineWidth = w;
  c.stroke();
}
function bot(c, p, ms) {
  c.lineCap = "round";
  arc(c, 195.72, 0, tau, "#2ee85e", 9);
  const head = (Math.floor((ms * 60) / 1000 + 1e-6) * tau) / 180 - tau / 4;
  for (let i = 0; i < 40; i++)
    arc(
      c,
      195.72,
      head - ((40 - i) * tau) / 360,
      head - ((39 - i) * tau) / 360,
      "rgba(245,255,250," + 0.43 * (i / 40) ** 2 + ")",
      9,
    );
  c.fillStyle = "#f4f4f2";
  const cx = p.x * 0.6,
    cy = p.y * 0.6,
    fx = Math.sqrt(1 - 0.45 * cx * cx),
    lean = clamp((Math.abs(cx) - 0.06) / 0.342) * Math.sign(cx);
  for (let i = 0; i < 2; i++) {
    const s = i * 2 - 1,
      l = p.l[i],
      w = 31.51 * fx * (1 + 0.35 * l),
      h = 85.53 * Math.sqrt(1 - 0.45 * cy * cy);
    const a = (lean * 27 * Math.PI) / 180;
    const top = -((h - w) * Math.cos(a) + w) / 2;
    c.save();
    c.translate(
      233 + 195.72 * (cx + s * 0.2365 * fx),
      233 - 195.72 * (cy + 0.04 * s * lean - 0.015 * l),
    );
    c.beginPath();
    c.rect(-80, top + (-2 * top - 0.3 * w) * l, 160, 130);
    c.clip();
    c.rotate(-a);
    c.beginPath();
    c.roundRect(-w / 2, -h / 2, w, h, w / 2);
    c.fill();
    c.restore();
  }
  c.textAlign = "center";
  c.font = "bold 24px system-ui";
  c.fillStyle = "#2ee85e";
  for (const [i, ch] of [..."CINDER"].entries()) {
    c.save();
    c.translate(233, 233);
    c.rotate((2.5 - i) * 0.112);
    c.fillText(ch, 0, 171);
    c.restore();
  }
}
function page(c, kind, p, ms) {
  c.fillStyle = "black";
  c.fillRect(0, 0, 466, 466);
  if (kind === "bot") bot(c, p, ms);
  if (kind === "weather" && weather.naturalWidth)
    c.drawImage(weather, 482, 36, 466, 466, 0, 0, 466, 466);
  if (kind === "timer") {
    c.lineCap = "round";
    arc(c, 221, 0, tau, "#292929", 14);
    arc(c, 221, -tau / 4, 0.39 * tau, "#ff7056", 14);
    c.textAlign = "center";
    c.fillStyle = "#ff7056";
    c.font = "600 26px system-ui";
    c.fillText("FOCUS", 233, 165);
    c.fillStyle = "#f4f4f2";
    c.font = "500 104px system-ui";
    c.fillText("16:04", 233, 273);
  }
}
function composite(c, id, f, down, inward) {
  const { band } = variants[id],
    d = inward ? 233 + band - f.pos : f.pos;
  c.drawImage(old.canvas, 0, 0);
  c.save();
  if (variants[id].radial) {
    const r = Math.max(0, d - band);
    if (!d) {
      c.restore();
      return;
    }
    const g = c.createRadialGradient(233, 233, r, 233, 233, d);
    const alpha = Math.min(1, d / band);
    g.addColorStop(0, "rgba(0,0,0," + (inward ? 1 - alpha : alpha) + ")");
    g.addColorStop(1, inward ? "black" : "transparent");
    fresh.globalCompositeOperation = "destination-in";
    fresh.fillStyle = g;
    fresh.fillRect(0, 0, 466, 466);
    fresh.globalCompositeOperation = "source-over";
  } else {
    const y = down ? d : 466 - d;
    c.beginPath();
    c.rect(0, down ? 0 : y, 466, d);
    c.clip();
    if (id === "current") {
      for (let j = 0; j < 16; j += 2) {
        fresh.fillStyle = "rgba(0,0,0," + Math.floor((255 * (16 - j)) / 16) / 255 + ")";
        fresh.fillRect(0, down ? y - j - 2 : y + j, 466, 2);
      }
    } else {
      const g = fresh.createLinearGradient(0, y, 0, y + (down ? -band : band));
      g.addColorStop(0, id === "blink" ? "black" : "transparent");
      g.addColorStop(1, id === "blink" ? "transparent" : "black");

      if (id !== "blink") fresh.globalCompositeOperation = "destination-in";
      fresh.fillStyle = g;
      fresh.fillRect(0, 0, 466, 466);
      fresh.globalCompositeOperation = "source-over";
    }
  }
  c.drawImage(fresh.canvas, 0, 0);
  c.restore();
}
function draw(c, id, ms) {
  const seq = plans[id],
    dt = 1000 / fps,
    end = (seq.length - 1) * dt;
  const reading = clip === "read" || clip === "lids";
  if (reading) {
    page(c, "bot", pose(id, ms, clip), ms);
    return;
  }
  const back = clip === "enter" || (clip === "tour" && ms >= 1800);
  const cue = clip === "tour" ? (back ? 2100 : 600) : 300;
  const local = ms - Math.round(cue / dt) * dt;
  const leaving = !back && clip !== "pages";
  const { age, p, frame, inward } = Motion.transition(id, local, dt, end, leaving, back);
  const a = leaving ? "bot" : "weather",
    b = back ? "bot" : leaving ? "weather" : "timer";
  if (frame < 0) {
    page(c, a, p, ms);
    return;
  }
  page(fresh, b, p, ms);
  if (local < 1000)
    for (let i = 0; i < 4; i++) {
      fresh.fillStyle = i === (back ? 0 : leaving ? 1 : 2) ? "white" : "#4a4a4a";
      fresh.beginPath();
      fresh.arc(443, 209 + i * 16, 4, 0, tau);
      fresh.fill();
    }
  if (frame >= seq.length - 1) {
    c.drawImage(fresh.canvas, 0, 0);
    return;
  }
  page(old, a, p, ms - age);
  composite(c, id, seq[frame], back !== $("reverse").checked, inward);
}
const descriptions = {
  wake: ["Both use the same 42 px edge and easing. On the right, the lids open together from 148 to 348 ms into the return."],
  all: [
    "Soft blends across a wide edge. Living opens its eyes during the reveal. Reverse closes around a goodbye blink.",
    "Compare a glide, a firm stop and a small overshoot.",
    "Compare staggered, synchronized and quick eyelids.",
  ],
  soft: [
    "A 42 px feather softens the boundary. The aperture accelerates slowly and settles at the rim.",
  ],
  living: ["The eyes open 112 ms into the return, lift toward you and settle as the ring arrives."],
  reverse: [
    "The new page enters from the rim. The bot blinks goodbye inside the closing circle. Return opens from the centre.",
  ],
  blink: [
    "Close before leaving. Return with eyes shut, then open one frame after the last strip. The 12 px edge leaves 48 rows for motion.",
    "A 108 ms glance lands without overshoot. The blink covers the jump back to the start of the line.",
    "Both lids close together in 72 ms, rest for 42 ms and reopen over 166 ms.",
  ],
  feather: [
    "Blend both pages over 24 rows. The gaze lifts into place after entry. This needs outgoing pixels along the seam.",
    "A 185 ms glide connects reading stops. Watch whether the eyes still look like they are reading.",
    "A gentle 96 ms close and 185 ms opening, with 6 ms between eyes.",
  ],
  iris: [
    "Reveal from the centre out, then blink. The circular edge needs many short spans or a large bounding box.",
    "A small overshoot gives each 92 ms glance a springy finish.",
    "A quick 62 ms close and 128 ms opening with a 14 ms stagger.",
  ],
};
function render() {
  const ms = (Motion.frameIndex(t, fps) * 1000) / fps;
  for (const { ctx, id } of panels) draw(ctx, id, ms);
  $("time").value = t;
  $("clock").textContent = Math.round(ms) + " ms";
}
function buttons(container, keys, label, action) {
  for (const key of keys) {
    const b = document.createElement("button");
    b.textContent = label(key);
    b.dataset.key = key;
    b.onclick = () => action(key);
    $(container).append(b);
  }
}
function setup() {
  fps = +$("fps").value;

  const ids = design === "all" ? trio : [design === "wake" ? "soft" : "current", design];
  $("stage").style.setProperty("--count", ids.length);
  $("stage").replaceChildren();
  panels = ids.map((id) => {
    plans[id] = wipe(id, fps);
    const box = document.createElement("div"),
      canvas = document.createElement("canvas"),
      stat = document.createElement("small"),
      heading = document.createElement("strong");
    heading.textContent = title(id);
    canvas.width = canvas.height = 466;
    box.append(heading, canvas, stat);
    $("stage").append(box);
    return { id, ctx: canvas.getContext("2d"), stat };
  });
  $("which").textContent = title(design);
  $("time").max = clips[clip][1];
  for (const b of document.querySelectorAll("[data-key]"))
    b.setAttribute("aria-pressed", String([clip, design].includes(b.dataset.key)));
  const k = clip === "read" ? 1 : clip === "lids" ? 2 : 0;
  $("note").textContent =
    clip === "pages" && design === "blink"
      ? "Without a bot, use the same 12 px directional edge and skip the eyelid cue."
      : (descriptions[design][k] ?? descriptions[variants[design].style][k]);
  if (!k && clip === "pages" && (design === "all" || trio.includes(design)))
    $("note").textContent =
      "Soft and Living expand from the centre. Reverse reveals the timer from the rim inward.";
  if (design === "blink" && (clip === "tour" || clip === "out"))
    $("note").textContent =
      "The eyes close for " +
      Math.round((Math.ceil(0.072 * fps) * 1000) / fps) +
      " ms before the wipe. On return they open one frame after the last strip.";
  if (design === "wake" && !["tour", "enter"].includes(clip))
    $("note").textContent = "Both versions match in this clip. Select Return to compare the eye opening.";
  $("reverse").disabled = !!k || design === "all" || design === "wake";
  for (const { id, stat } of panels) {
    const style = variants[id].style || id;
    const n = plans[id].length - 1;
    stat.textContent =
      k === 1
        ? { current: "39–42", blink: 108, feather: 185, iris: 92 }[style] + " ms per glance"
        : k === 2
          ? { current: 260, blink: 280, feather: 307, iris: 223 }[style] + " ms per eye"
          : Math.round((n * 1000) / fps) + " ms reveal";
  }
  $("budget").textContent = (1000 / fps).toFixed(2) + " ms / frame";
  render();
}
function run(on) {
  running = on;
  $("play").textContent = on ? "Pause" : "Play";
  last = 0;
}
function restart() {
  t = 0;
  run(true);
  setup();
}
function choose(id) {
  design = id;
  try {
    const u = new URL(location.href);
    u.searchParams.set("variant", id);
    history.replaceState(null, "", u);
  } catch {}
  setup();
}
function cycle(d) {
  choose(designs[(designs.indexOf(design) + designs.length + d) % designs.length]);
}
buttons(
  "clips",
  Object.keys(clips),
  (key) => clips[key][0],
  (key) => {
    clip = key;
    restart();
  },
);
buttons("choices", designs, title, choose);
$("prev").onclick = () => cycle(-1);
$("next").onclick = () => cycle(1);
$("reset").onclick = restart;
$("play").onclick = () => run(!running);
$("time").oninput = () => {
  run(false);
  t = +$("time").value;
  render();
};
$("fps").onchange = setup;
$("reverse").onchange = setup;
document.addEventListener("keydown", (e) => {
  if (e.target.matches("input,select,textarea,[contenteditable]")) return;
  if (e.key === "ArrowLeft" || e.key === "ArrowRight") {
    e.preventDefault();
    cycle(e.key === "ArrowLeft" ? -1 : 1);
  }
});
function tick(now) {
  if (running && last) {
    const before = Motion.frameIndex(t, fps);
    t = (t + (now - last) * Number($("speed").value)) % clips[clip][1];
    if (Motion.frameIndex(t, fps) !== before) render();
  }
  last = now;
  requestAnimationFrame(tick);
}
weather.onload = render;
setup();
requestAnimationFrame(tick);
