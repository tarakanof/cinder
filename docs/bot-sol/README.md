# Sol face renderer

`firmware/components/bot_sol` draws the solar bot face: a warm disc, three corona layers and an expressive face on the 466 px round panel. It is a standalone C component (issue #337). `firmware/main/bot_face.c` puts it on the bot page (#339): [`features.md`](../features.md#bot-face-selection-339-2026-12-30) covers switching, text, fallback and what is still unmeasured.

| Prototype ([`reference.html`](reference.html)) | Renderer through LVGL |
|---|---|
| ![Reference](images/reference.png) | ![Renderer](images/moods.png) |

Cells: idle, working, waiting, done, error, sleepy, alert, and idle during simulated speech. All at the same animation time. More renders: [dimmed to 25%](images/moods-dimmed.png), and [motion](images/motion.png) (four speech frames, a peak and its decay, a push, waiting without labels).

Open `reference.html` in a browser for the moving prototype. `reference.html?sheet` draws the still sheet above.

## Use

```c
static bot_sol_t sol; /* 8,312 bytes */
void *cache = heap_caps_malloc(bot_sol_cache_bytes(), MALLOC_CAP_SPIRAM); /* 91,944 bytes, NULL is fine */
bot_sol_init(&sol, cache, bot_sol_cache_bytes());

bot_sol_input_t in = { .t = now_s, .mood = pose.face, .pose = BOT_SOL_STATUS, .gaze_x = gx, .gaze_y = gy };
bot_sol_dirty_t d = bot_sol_step(&sol, &in);
for (int i = 0; i < d.n; i++) invalidate(&d.box[i]);
```

Then call `bot_sol_draw(&sol, &target, &clip)` for every area LVGL renders. `test_sol_lvgl.c` holds a working LVGL object. It answers `LV_EVENT_COVER_CHECK` as opaque and draws into the layer's buffer in `LV_EVENT_DRAW_MAIN`. Keep the face the bottom object: it writes pixels directly, before LVGL's queued draw tasks for the labels above it.

- **State.** The caller owns `bot_sol_t` and the cache. The component never allocates. Without the cache, or with one that is too small, each pixel is identical but its angle and radius are computed on the spot.
- **Order.** Draw every box returned by a step before the next step. Drawing only reads the state, so any clip, stripe or full redraw gives the same pixels. Step and draw must not run at the same time.
- **Target.** `px[0]` is screen pixel (`x`, `y`) and `stride` counts pixels. Pixels are native-endian RGB565, the same as LVGL's before the flush swap. For burn-in drift, move the object and subtract its origin, as the example does. Pixels off the panel are not written.
- **Stack.** `bot_sol_step` takes a 1,552 byte frame plus 544 for `calm_down`, and `bot_sol_draw` 848 plus about 200 (GCC, `-O2`). The LVGL task has 8 KB.

### Input

| Field | Meaning |
|---|---|
| `t` | Monotonic seconds. Backward or non-finite time holds the last one. |
| `mood` | Use `bot_pose_t.face`, which changes behind closed lids. |
| `pose` | `BOT_SOL_FACE`, `BOT_SOL_STATUS` (labels under a compact face) or `BOT_SOL_ALERT` (also calm aura, centred gaze, no sound). |
| `gaze_x`, `gaze_y` | −1..1, y down. The caller owns idle drift, reading and knob gaze. Ignored in sleep and alerts. |
| `lid_l`, `lid_r`, `arrival` | 0 open, 1 shut. `arrival` is a floor for both. They also flatten the happy and cross eyes. |
| `push` | 0..1. `bot_sol_push(age)` gives the prototype's 740 ms swell. |
| `turn` | Radians. The aura follows it with a 90 ms time constant, taking the shorter way round. |
| `level` | Playback amplitude 0..1. Zero, negative and NaN mean silence. |
| `areas` | Redraw budget per step, face included. 0 picks 2 at rest and 4 while sound, a push or a turn moves the aura. |
| `hold_aura` | Nobody sees the aura, which starts `BOT_SOL_AURA_IN` from the centre: it stays as drawn and catches up area by area afterwards. |

Out-of-range values are clamped. An unknown mood shows as idle.

### Labels

The application draws all text. Labels go on screen rows 238 to 349. `bot_sol_label_half_width(y)` gives the free width on each side of the centre column at any sound level: 162 px on row 238, 113 px on row 349. Check it for the top and bottom row of each line.

Changing `pose` to or from `BOT_SOL_FACE` starts a 0.3 s handoff. The face moves up and the mouth fades in the first 60%, then `bot_sol_label_alpha()` rises to 1. On the way back the labels fade out first. Multiply the label opacity by this value, and keep the old text in place while they fade out.

Between `BOT_SOL_STATUS` and `BOT_SOL_ALERT`, or when only the text changes, the rows are already clear and the value stays at 1. Swap the text at once, as the example does, or fade it yourself.

The examples use ink `#451B12`, Montserrat 48 for the status (centre row 269), Montserrat 30 for the host and project (row 325), and Montserrat 48 for both alert lines (rows 265 and 319). LVGL's built-in Montserrat has no `·`, so the example uses `•`.

## How it draws

Each corona contour is 240 radii, as in the prototype, in 1/64 px. A step computes where the contours should be. It then updates only the sectors (8 in total) with the largest error times age, up to the area budget. The displayed contours are part of the state, so a full redraw at any moment shows the same picture as the incremental one. Sector ends move part of the way to avoid a notch between a fresh and an older sector.

**The corona loop.** A ring pixel's angle and radius come from the cache. A pixel whole between two contours also colours the next ones, up to 8, as far as no contour can reach: `calm` holds that rate for each knot, from the steepest contour within two knots. The pixels are the same as when each is looked at (`test_skip`). Only pixels a contour crosses are blended.

In a page reveal the firmware calls `bot_sol_draw` straight on the new page, in blocks of 24 rows on both cores, and adds the two lines itself ([why](../features.md#sols-status-beside-the-widest-ring)).

Eyes, cheeks and mouth share one box, covering only the parts that changed. Positions snap to half a pixel. Sleep entry and exit change the palette, which costs one full redraw. So do the first step and a gap over 0.25 s. Nothing else redraws the panel.

Sound follows `level` with a 35 ms attack and a 140 ms decay time constant. In sleep and alerts it fades with 50 ms and stays at 0. The mouth opens above 0.06.

## Differences from the prototype

- Corona sectors update in turn, so parts of a contour lag. The table below gives the worst case. Loud peaks show it as small kinks.
- The label handoff takes 0.3 s with the face moving. The prototype jumps and fades the text over 0.24 s. Mood strengths ease with a 200 ms time constant, where the prototype switches at once. The prototype also fades the text in on every state change. Here that is up to the application between two labelled poses.
- Pushing a sleeping Sol keeps the eyes shut. The prototype shows happy eyes.
- The mouth hides in every labelled pose. The prototype draws it under the text.
- Labels use the firmware's Montserrat Medium, lighter than the prototype's system font.
- The core gradient is dithered with a fixed 4×4 pattern to hide RGB565 bands.
- Sol does not dim itself. The panel brightness does that, and the dimmed sheet scales the output to imitate it.

## Tests

```sh
firmware/test/host/sol/run.sh              # all checks
firmware/test/host/sol/run.sh <directory>  # also write moods.png, moods-dimmed.png, motion.png there
```

It takes under a minute. It needs a C compiler, plus Python 3 for the images. `CC` picks the compiler. The LVGL part needs `firmware/managed_components` and is skipped with a warning without it (see [`workflow.md`](../workflow.md)). The shared `firmware/test/host/run.sh`, and so CI, runs it with its own LVGL objects (`LV_OBJS`).

- Incremental frames equal full redraws, pixel for pixel: mood, label, alert, push, turn, arrival and sound sequences at 60, 50, 45 and 40 fps, 1,500 steps of random input, and the same through LVGL with stripes and real labels.
- 1,500 random targets with odd strides, offsets and clips, checked for stray writes.
- Skipped corona pixels against a drawing that looks at every one, through all moods, sound, a push and a turn.
- Missing and short caches, long and backward time jumps, the sound envelope at each rate, silence, label clearance and all three lid inputs.
- The unit test also runs under the address and undefined-behaviour sanitizers.

`sol_sample.c` holds the deterministic silence, speech and peak samples, and the prototype's gaze and blinks. They are test inputs, not device behaviour.

## Measurements

Host run, Apple M5 Pro, clang `-O2`, 10 s per row after a 1 s warm-up. The full panel is 217,156 px. "Latest contour" is the largest distance between a displayed contour and its target.

| Scene | fps | Areas mean / max | px mean | px p95 | px max | Latest contour px | Step + draw µs |
|---|---|---|---|---|---|---|---|
| idle | 60 | 2.0 / 2 | 37,050 | 50,280 | 51,488 | 4.2 | 2 + 87 |
| working, status | 60 | 2.0 / 2 | 36,515 | 46,208 | 48,356 | 5.8 | 2 + 90 |
| waiting, status | 60 | 2.0 / 2 | 32,327 | 43,904 | 46,224 | 5.4 | 2 + 94 |
| done, status | 60 | 2.0 / 2 | 36,474 | 48,048 | 48,980 | 6.6 | 2 + 95 |
| error, status | 60 | 2.0 / 2 | 36,020 | 48,048 | 49,296 | 9.8 | 2 + 94 |
| sleepy | 60 | 2.0 / 2 | 30,514 | 41,472 | 42,048 | 1.4 | 2 + 91 |
| alert | 60 | 2.0 / 2 | 30,322 | 41,472 | 42,336 | 2.3 | 2 + 90 |
| idle, speech | 60 | 3.8 / 4 | 66,567 | 91,000 | 105,200 | 9.2 | 3 + 170 |
| idle, speech | 50 | 3.8 / 4 | 67,438 | 91,320 | 103,296 | 10.6 | 3 + 170 |
| idle, speech | 45 | 3.8 / 4 | 68,729 | 92,476 | 102,340 | 10.3 | 3 + 170 |
| idle, speech | 40 | 3.8 / 4 | 69,550 | 92,592 | 103,928 | 11.6 | 3 + 171 |
| idle, peaks | 60 | 4.0 / 4 | 68,414 | 90,488 | 103,304 | 17.4 | 3 + 176 |

The test prints the remaining rows. The idle and working scenes use the prototype's constant gaze motion, more than the real bot makes.

Memory: 8,312 bytes of state and an optional 91,944 byte cache (PSRAM is fine). The compiled objects hold 20.9 KB of code and constants, linked since #339.

The areas and contour lag are those of the first version. Against it (a9806b2), over 84 poses, 766 pixels a frame differ on average and 1,083 at most. 95% are off by one level of a channel, the largest by 11 of green's 64, at the ends of half-closed smiling eyes. Another set of 84 poses in the PR review gave 772 on average, 1,062 at most and 12 levels. [How to compare](../workflow.md#look-against-another-version).

The large ones come from strokes: they now take 1 to 10 chords by their bend, where they always took 10. A chord stays within a quarter pixel of its curve, and `test_stroke.c` checks the drawn coverage against the exact curve at every bend.

### Frame rate

The first version ran at 30.9 Hz on the knob while working, the faster renderer at 58.8 Hz. Sharing the drawing between both cores has not run there yet: see [the measurements and the pending check](../features.md#transition-stalls-2026-12-30). If the knob misses its deadline, set `areas` to 3 while sound plays: motion stays on time and contours lag more. That is a visible change and needs approval. All motion follows elapsed time, so the speed never changes.
