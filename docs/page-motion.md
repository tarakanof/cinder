# Soft iris + eyes

**Approved motion target, 2026-12-29.** This is the reference for page navigation and bot arrival. Earlier wipe measurements in [features.md](features.md#page-wipes-and-bot-hops-2026-12-29) describe the baseline. Record shipped behavior and measured builds there as implementation progresses.

## Visual reference

1. From the repo root run `open design/motion/index.html` on macOS, or open the file locally in a browser.
2. Select **Soft iris + eyes** and **Return**. Match the **right** panel. The left panel isolates the same aperture without eyelid motion.
3. Select **¼ speed** and scrub to 500 ms. The cue starts at 300 ms. At 500 ms both eyes should be partly open inside the growing circle.
4. Select **Round trip** at **1× speed**. Watch the bot leave without an extra blink and return without a gaze jump. Compare 60, 50 and 45 fps. Use 40 fps to examine coarse sampling.
5. Select **Pages** to see the same reveal without the bot.

The [timing model](../design/motion/motion.js) and [compositor](../design/motion/player.js) define the reference. The scripted face and static weather frame are fixtures. Keep production artwork, mood, glint, labels and ordinary reading and blink behavior. The other [experiments](../design/motion/README.md) remain available for comparison.

## Motion contract

Replace the directional wipe wherever normal page navigation invokes it, including swipes, push-and-turn and equivalent page commands. Both directions reveal the destination from the centre outward. Keep page order, dots, input semantics and loading behavior. Exclude boot, OTA, demo jumps that bypass the wipe, and effects internal to a page. No Ember changes.

Use elapsed milliseconds from the start of the visible reveal. Do not consume the animation while waiting for weather artwork. Preserve the existing bounded readiness wait and timeout. Define S(x) as x²(3 − 2x) after clamping x to [0,1].

- The aperture is centred at (236, 233) on the 472 × 466 transfer area, equivalent to (233, 233) in the simulator's circular crop. Radius is 233 px.
- For u = clamp(t / 420, 0, 1), the outer radius d = round(275 × u³ × (10 − 15u + 6u²)). Start entirely on the source. At 210 ms d is 138 px. Finish entirely on the destination at d = 275. Pixel rounding can finish the visible effect early.
- Blend source to destination in a **42 px** band. Destination weight at distance r is clamp((d − r) / 42, 0, 1). Retain the source outside and the destination inside. Avoid a black seam, a brightness pulse, a hard cut or a full-screen fade.
- On normal bot arrival only, start both lids **78% closed**. The closure fraction is 0.78 × (1 − S((t − 148) / 200)). At 248 ms it is 0.39 and at 348 ms it is zero. Keep the gaze steady through the opening. No stagger, vertical lift, bounce, extra blink or departure delay. Release the temporary pose cleanly. Preserve intentional sleep, mood swaps and scripted eye states. Never force a sleeping face awake. Sol and Comet take the same closure through `bot_face.c`; Comet's eyes hold still until the lids are open and then return to its comet.
- On interruption discard stale work and lid overrides. The latest navigation target must win. Avoid exposing recycled buffers or a stale ring. OTA must be able to cancel immediately. Final pixels must agree with a fresh draw of the destination at the same pose.

## Rendering constraints

Start with `firmware/main/page_fx.c`, the refresh clipping and scheduling in `main.c`, `bot_view.c` and the shared page canvas lifetime. Read [bot review](bot-review.md) before changing eye behavior. The old 24-row opening and 44 + 16 row strips fit one 60-row buffer. A circular blend needs both images in its moving band. Panel retention alone cannot supply the source. Check canvas ownership before weather or music releases its buffers.

Prototype bounded dirty spans or tiles and account for even panel alignment, number of transfers, source storage and peak internal RAM and PSRAM. Keep unchanged regions idle. A 472 × 466 RGB565 snapshot costs 439,904 bytes. A previous full redraw took about 24.8 ms at 80 MHz. Avoid full-screen work on every tick and per-frame heap allocation. Document the chosen strategy and low-memory recovery. Preserve a safe transition if resources are unavailable. Report material visual or timing compromises before adopting them.

## Acceptance and evidence

- Run `node --test design/motion/motion.test.js`. Add firmware host regressions for radius and feather endpoints, partial opening, timing at 60/50/45/40 fps, delayed frames, both navigation directions, non-bot pages, sleeping and interrupted arrivals, readiness timeout and OTA cancellation.
- Compare incremental LVGL output against reference composites at representative frames and a full redraw at completion. Include the glint and page dots. Cover a rapid reversal and reuse of shared weather buffers. Preserve coverage for retained fallback paths. Explain any replacement of strip-specific assertions.
- Follow [Build and test](workflow.md#build-and-test) with LVGL present. Run the full host suite and firmware build. Report image and memory deltas. Keep device work within the [live-device rules](../AGENTS.md#maintainer-rules-live-device).
- Target **60 fps** during visible motion (16.67 ms). Prefer a measured, consistent 50 or 45 fps (20 or 22.22 ms) if 60 is unsustainable. Keep the wall-clock curve unchanged. Record actual results separately for entry, exit and non-bot navigation. Report first response, reveal duration, interval distribution including p95 and worst gap, gaps over 33.3 ms, dirty pixels, transfer counts and the first two resumed refreshes. Separate weather preparation and cold runs.
- Nothing may redraw the whole page during a reveal, and what the iris has not reached is not animated: a working Comet paints itself into the page the iris draws ahead. A mood, label or text change may fall into a reveal: it shows at once, and only what changed is drawn ([Mood changes in a reveal](features.md#mood-changes-in-a-reveal)). When Comet makes room for text or takes it back, only its eyes, smile, hidden stars and the text itself are redrawn ([leaving Weather for Comet](features.md#leaving-weather-for-comet)), and a status is painted with them, without LVGL ([a late status](features.md#a-late-status-at-a-small-radius)). One long job a frame: drawing the page ahead and painting what the iris has not reached give way to it ([the knob run at 437680e](features.md#the-knob-run-at-437680e)). Classic and Comet are painted while the panel takes other pixels, stripes of the ring share the draw buffers and their bytes are swapped as they are mixed ([the widest ring](features.md#the-widest-ring)). Classic's fading badge goes on without LVGL after the reveal ([the knob run at 2b8316d](features.md#the-knob-run-at-2b8316d)). Weather keeps the face it opened with until its arrival has played: a change of data that needs new artwork waits for that ([weather changing while it opens](features.md#the-knob-run-at-809aa89-weather-changing-while-it-opens)). After the reveal its arrival shows a step in every frame, painted without LVGL and only where something changed ([the arrival of the weather page](features.md#the-arrival-of-the-weather-page)). See [Transition stalls](features.md#transition-stalls-2026-12-30) for the causes found and the per-frame limits the host test holds.
- Use the [display regression procedure](workflow.md#display-regression-checks) for matched baseline and candidate returns. Extend instrumentation if the current aggregates cannot show the iris intervals. The checker covers post-wipe gaps only. The A8 baseline met both deadlines on 17/30 returns. Browser cadence, host timings and LVGL completion intervals cannot establish physical panel presentation. Identify missing evidence explicitly.
- In the PR, link this document and the issue, include test results, visual comparison and performance evidence, and update [features.md](features.md) with measured tradeoffs. Keep the simulator and this contract aligned with any approved changes.
