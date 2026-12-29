# Cinder motion prototype

[Soft iris + eyes](../../docs/page-motion.md) is the approved design. Use the right panel of the default comparison as the firmware reference.

## Replay

1. Open `design/motion/index.html` in a browser. On macOS, run `open design/motion/index.html` from the repository root. The simulator runs offline with the adjacent scripts and the existing weather artwork.
2. Watch **Return**. The default **Soft iris + eyes** comparison (`?variant=wake`) keeps Soft iris on the left. On the right, the lids start 78% closed and open together from 148 to 348 ms after the return starts. The gaze stays still. Both sides share the original aperture curve and match outside the return. Select **All three** and **Round trip** to see the previous iris comparison. Other individual designs put Current on the left. The first swipe leaves the bot at 600 ms and the second brings it back at 2,100 ms.
3. Select **Return** and set **¼ speed**. Drag the timeline to pause on the eyes. Select **Feather** or **Iris** to compare at the same instant. The arrow keys also cycle designs. The URL accepts `?variant=all`, `soft`, `living`, `reverse`, `blink`, `feather` or `iris`.
4. Select **Reading** to compare three short fixations and a line return. Select **Blink** in the top row to isolate the eyelids. The bottom row always selects a design.
5. Select **Pages** for weather to timer. Toggle **Reverse swipe** to mirror the vertical wipes. The radial designs ignore swipe direction. Reverse iris closes inward on departure.
6. Restore **1× speed** and repeat at 50, 45 and 40 fps. Use **↺** to restart the selected clip.

All panels use the same elapsed time sampled at the selected rate. A 60 Hz browser can present 40 or 50 fps unevenly. Slow playback separates the simulated frames. The labels time the reveal from its first strip to its last, excluding the departure blink, weather preparation and the return gaze.

## What to compare

| Design | At 60 fps | Rendering implications |
| --- | --- | --- |
| Current | 183 ms reveal, 39–42 ms short glances | 24 rows first, then at most 44 new rows and a 16-row black edge. The cap flattens most of the nominal quadratic ease-out. |
| Blink | 83 ms exit cue, 217 ms reveal, 108 ms glances | The eyelids close before the outgoing image freezes. On return, hold the closed pose through the last strip and one more sample, then reopen over 166 ms. A 12-row edge leaves 48 new rows. |
| Feather | 267 ms reveal, 185 ms glances | A true 24-row blend needs the old pixels as well as the new ones. Panel retention alone cannot supply these to the compositor. Budget for a source snapshot or redraw before adopting it. |
| Iris | 317 ms reveal, 92 ms glances | A 10 px radial blend exposes the eyes first. Near the rim a rectangular invalidation approaches a full redraw. Splitting the annulus adds transfer setup and still needs both images. |

## Fidelity and limits

The baseline follows the working tree captured in `940afb1` and the A8 experiment recorded as `d8533b9b` in [the performance notes](../../docs/features.md#eye-preparation-and-drawing-2026-12-29). See [page effects](../../firmware/main/page_fx.c), [wipe math](../../firmware/components/cinder_cfg/touch_swipe.c), [gaze and lid timing](../../firmware/components/bot/bot_behavior.c) and [eye geometry](../../firmware/components/bot/bot_shape.c).

The canvas shows the 466 px round aperture of a 472 × 466 transfer area. The sample fixes blink lag at 10 ms, scripts reading targets, approximates the eye strokes and three-second glint, and uses a sample label, a [static weather frame](../faces/shots/at4-rays.png) and a simplified timer. It omits random behaviour, asynchronous baking, animation scheduling jitter, and physical scanout. The browser composites complete canvases. The row bound applies only to the proposed directional wipe on the device. Other dirty areas, including the glint, add work.

The measured A8 build met 16.67 ms for both post-wipe gaps on 17 of 30 working-bot returns. Device validation would need separate opening, intermediate, final and first two resumed intervals, with the weather bake isolated. A smooth browser replay cannot establish those deadlines.

## Regression checks

Run `node --test design/motion/motion.test.js` from the repository root with Node 20 or newer. No packages are required. The checks cover source timing, strip alignment and coverage, iris endpoints, blink sequencing, reading resets and all four cadences.

## Iris comparisons

**All three** synchronizes the swipe cues. Soft iris uses a 42 px blend and quintic easing over 420 ms. Living iris opens the lids 112 ms into a 340 ms reveal, with a small gaze adjustment that settles at 400 ms. Reverse iris brings the next page in from the rim over 360 ms, closing the eyes from 78 to 190 ms while the centre is still visible. Its return expands outward. Times are design targets, with the displayed duration rounded to sampled pixel positions.

Use **Leave** for the goodbye blink and **Return** for the gaze lift. The isolated eye clips reuse Feather, Blink and Iris timing respectively. All three need radial compositing. Living and Reverse also animate the eyes during the reveal, so the existing single-strip budget does not establish their device performance.
