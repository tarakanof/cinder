# Cinder motion prototype

How should the working bot respond to a page change while keeping each directional wipe update inside one 60-row draw buffer?

## Replay

1. Open `design/motion/index.html` in a browser. On macOS, run `open design/motion/index.html` from the repository root. The simulator runs offline with the adjacent scripts and the existing weather artwork.
2. Watch **Round trip**. Current stays on the left. The first swipe leaves the bot at 600 ms and the second brings it back at 2,100 ms.
3. Select **Return** and set **¼ speed**. Drag the timeline to pause on the eyes. Select **Feather** or **Iris** to compare at the same instant. The arrow keys also cycle designs. The URL accepts `?variant=blink`, `?variant=feather` or `?variant=iris`.
4. Select **Reading** to compare three short fixations and a line return. Select **Blink** in the top row to isolate the eyelids. The bottom row always selects a design.
5. Select **Pages** for weather to timer. Toggle **Reverse swipe** to mirror the vertical wipes. Iris always opens from the centre.
6. Restore **1× speed** and repeat at 50, 45 and 40 fps. Use **↺** to restart the selected clip.

Both sides use the same elapsed time sampled at the selected rate. A 60 Hz browser can present 40 or 50 fps unevenly. Slow playback separates the simulated frames. The labels time the reveal from its first strip to its last, excluding the departure blink, weather preparation and the return gaze.

## What to compare

| Design | At 60 fps | Rendering implications |
| --- | --- | --- |
| Current | 183 ms reveal, 39–42 ms short glances | 24 rows first, then at most 44 new rows and a 16-row black edge. The cap flattens most of the nominal quadratic ease-out. |
| Blink | 83 ms exit cue, 217 ms reveal, 108 ms glances | The eyelids close before the outgoing image freezes. On return, hold the closed pose through the last strip and one more sample, then reopen over 166 ms. A 12-row edge leaves 48 new rows. |
| Feather | 267 ms reveal, 185 ms glances | A true 24-row blend needs the old pixels as well as the new ones. Panel retention alone cannot supply these to the compositor. Budget for a source snapshot or redraw before adopting it. |
| Iris | 317 ms reveal, 92 ms glances | A 10 px radial blend exposes the eyes first. Near the rim a rectangular invalidation approaches a full redraw. Splitting the annulus adds transfer setup and still needs both images. |

Start with Blink on return and its short, non-overshooting reading movement. The return separates the moving eyes from the last strip. The outgoing delay is the main tradeoff. For repeated navigation, skip the close cue and start the directional wipe immediately. That interruption policy remains a proposal.

## Fidelity and limits

The baseline follows the working tree captured in `940afb1` and the A8 experiment recorded as `d8533b9b` in [the performance notes](../../docs/features.md#eye-preparation-and-drawing-2026-12-29). See [page effects](../../firmware/main/page_fx.c), [wipe math](../../firmware/components/cinder_cfg/touch_swipe.c), [gaze and lid timing](../../firmware/components/bot/bot_behavior.c) and [eye geometry](../../firmware/components/bot/bot_shape.c).

The canvas shows the 466 px round aperture of a 472 × 466 transfer area. The sample fixes blink lag at 10 ms, scripts reading targets, approximates the eye strokes and three-second glint, and uses a sample label, a [static weather frame](../faces/shots/at4-rays.png) and a simplified timer. It omits random behaviour, asynchronous baking, animation scheduling jitter, and physical scanout. The browser composites complete canvases. The row bound applies only to the proposed directional wipe on the device. Other dirty areas, including the glint, add work.

The measured A8 build met 16.67 ms for both post-wipe gaps on 17 of 30 working-bot returns. Device validation would need separate opening, intermediate, final and first two resumed intervals, with the weather bake isolated. A smooth browser replay cannot establish those deadlines.

## Regression checks

Run `node --test design/motion/motion.test.js` from the repository root with Node 20 or newer. No packages are required. The checks cover source timing, strip alignment and coverage, iris endpoints, blink sequencing, reading resets and all four cadences.
