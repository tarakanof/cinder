# Comet bot face

Comet is a violet night face with starlit eyes. While the bot works, a comet orbits the rim and the eyes follow it. The renderer (#338) is `firmware/components/bot_comet/`, which draws RGB565 pixels. `firmware/main/bot_face.c` puts it on the bot page (#339): [`features.md`](../features.md#bot-face-selection-339-2026-12-30) covers switching, text, fallback and what is still unmeasured.

![Idle, working, waiting, done, error, sleep, alert and the comet at the bottom](faces.png)

The same faces at 35% brightness. The renderer never dims itself; the panel does.

![Dimmed faces](faces-dimmed.png)

## API

Everything is in [`comet.h`](../../firmware/components/bot_comet/include/comet.h). The caller owns one `comet_t` (7,672 bytes on the knob, nothing to free) and an optional cache (47,324 bytes, PSRAM is fine), and calls the component from one task. The component allocates nothing and has no writable static data.

```c
comet_t *c = heap_caps_malloc(sizeof *c, MALLOC_CAP_INTERNAL);
size_t n = comet_cache_bytes();
void *cache = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);            /* NULL is fine: the same pixels, slower */
if (!comet_init(c, cache, cache ? n : 0, now_s)) return;         /* false for NULL: keep Classic */

comet_dirty_t dirty;                          /* each frame */
comet_update(c, &pose, now_s, &dirty);
for (int i = 0; i < dirty.n; i++) invalidate(dirty.r[i]);

comet_dst_t dst = {px, stride_px, {x, y, w, h}};   /* each stripe: the face rect the buffer holds */
comet_draw(c, &dst, &clip);
```

- **Coordinates** are face pixels, 466 × 466, y down. The application adds the screen offset and the burn-in drift. Pixels outside the face, the clip or the buffer are never written. The corners outside the circle are painted black.
- **`comet_update`** lists what changed as even-aligned rectangles, at most 40. The first update, and the first after `comet_invalidate`, is the whole face. Call `comet_invalidate` whenever the shown pixels are lost, such as on page entry.
- **`comet_draw`** paints the state of the last update. A full redraw is the same call with a NULL clip and a buffer that holds the face. Do not update between the stripes of one refresh.
- **Time** is monotonic seconds. A step back or a NaN counts as no time passing. The orbit follows elapsed time, so late frames skip positions and the lap stays 3.6 s.

### Pose

| Field | Use |
|---|---|
| `mood` | `bot_pose_t.face`, not `.mood`: it changes behind shut lids |
| `text` | The compact pose: eyes up, no smile, text boxes clear. Set it while a label shows |
| `alert` | The compact pose with a level gaze and no comet, whatever the mood |
| `gaze_on`, `gaze_x`, `gaze_y` | An explicit gaze, −1..1 with **y down**. `bot_pose_t.gaze_y` points up, so negate it |
| `arriving` | The arrival's lids are closing the eyes: with `gaze_on` the gaze holds from the first frame, without the glide |
| `eyes` | A scripted costume (open, happy, angry). It also stops the eyes following the comet |
| `shut_l`, `shut_r` | Closure per eye, 0 open, 1 shut. `l` is on the left of the screen |
| `lids` | Arrival lids over both eyes, 0 open, 1 shut. The larger closure wins |
| `orbit_from` | Nobody sees the orbit, which starts `COMET_ORBIT_IN` from the centre, before this time: until then the comet is drawn, and rests, where it will be |
| `fine` | More and tighter areas, for a caller that paints them into a kept page itself: one for each 24 rows on either side of the middle, one an eye, and for a change of `text` only the eyes, the smile and the stars it hides. The firmware sets it during a reveal |
| `push` | `comet_push(seconds since the tap)`: smiling eyes for about 0.6 s, always back to 0 at 0.74 s |

The firmware sets `gaze_on` for every mood but working, so idle and waiting keep the bot's own looks and peeks.

With `gaze_on` false the renderer supplies the gaze: following the comet while working, up and to the right while waiting, a slow drift otherwise. Production gaze is always present in `bot_pose_t`, so set `gaze_on` only for a knob look, tracking or a scripted act. If it is always set, the eyes never follow the comet and waiting looks like idle with a label.

The eyes glide between following and an explicit gaze in 160 ms. An alert centres them at once, and with `arriving` an explicit gaze takes over at once. Blinks and lids apply on top of either.

### Text

The application draws the text. While `text` or `alert` is set, only the sky gradient appears in these boxes:

| Box | Face rect x, y, w, h | Sample |
|---|---|---|
| `COMET_TEXT_TOP` | 83, 237, 300, 72 | Status, Montserrat 48, centred on y 269 |
| `COMET_TEXT_BOTTOM` | 113, 309, 240, 40 | Host and project, Montserrat 30, centred on y 325 |

"Check the / printer" uses Montserrat 48 centred on y 263 and 317. `shots.c` checks that every sample's ink fits, and that is where to try longer strings. Colours: text `#FFFDF4`, second line `#FFE490`, in error `#FF886A`.

**Pose handoff:** set `text` or `alert` in the update that shows the label and clear it in the one that hides it. The eyes move 60 px at once, so do this behind shut lids. That update repaints one 370 × 318 px box, or with `fine` only what changes, about 15,000 px at most without a comet. The label must be redrawn with it. [Why it matters](../features.md#leaving-weather-for-comet).

## Behaviour

- The comet appears only for working without an alert. It starts at 12 o'clock, fades in over 240 ms and runs clockwise. Any other mood or an alert removes the head, halo and whole trail in the same update. Working again starts at 12 o'clock.
- The eyes stay 0.12 rad behind the head and move in 120 steps per lap, about every second frame at 60 fps.
- One background star changes at a time, 15 times a second. They hold still while working and asleep.

## Compared with the prototype

[`reference.html`](reference.html) is the Comet Activity variant of the approved prototype. Open it for the animation. `?state=0..6&ms=900&text=0` gives a still frame.

![Prototype, renderer, difference × 4](comparison.png)

Mean difference is 2.3 to 2.4 of 255 per channel, mostly RGB565 rounding and dither. Between 106 and 769 of 169,104 pixels differ by more than 32, at the stars and edges. Deliberate differences:

- Stars twinkle one at a time and more slowly. The prototype changes all 27 every frame, which would mean up to 27 separate transfers.
- Stars hold still while working, which leaves the frame time to the comet.
- The sky is dithered, because RGB565 shows bands in the dark centre.
- Happy and angry eyes close with the lids. The prototype leaves them open.
- Text is in the firmware's Montserrat, with "•" because the built-in fonts have no "·". The second alert line is 48 px instead of 52.

## Measurements

Host run (Apple silicon, `-O2`), four simulated seconds per row. **Dirty** is the area sent, **changed** the pixels that differ from the last frame. Host times say little about the ESP32-S3: for drawing cost use [the modelled numbers](../features.md#drawing-cost-2026-12-30).

| case | fps | frames drawn | rects mean / max | dirty px mean / max | changed px mean / max |
|---|---|---|---|---|---|
| working, eyes follow | 60 | 100% | 2.6 / 4 | 46908 / 69704 | 7505 / 8620 |
| working, eyes follow | 50 | 100% | 2.8 / 4 | 49385 / 70128 | 8003 / 8980 |
| working, eyes follow | 45 | 100% | 2.8 / 4 | 51151 / 70372 | 8308 / 9150 |
| working, eyes follow | 40 | 100% | 2.9 / 4 | 53275 / 71576 | 8630 / 9332 |
| working, gaze held | 60 | 100% | 2.1 / 3 | 35341 / 49912 | 6663 / 6827 |
| idle, own drift | 60 | 67% | 1.3 / 3 | 17527 / 32684 | 944 / 1897 |
| idle, gaze held | 60 | 25% | 0.2 / 1 | 15 / 64 | 4 / 21 |
| waiting | 60 | 12% | 0.1 / 1 | 7 / 64 | 2 / 21 |
| done | 60 | 60% | 0.7 / 2 | 5237 / 9724 | 256 / 516 |
| error | 60 | 60% | 0.7 / 2 | 5237 / 9724 | 185 / 389 |
| sleepy | 60 | 0% | 0.0 / 0 | 0 / 0 | 0 / 0 |
| alert | 60 | 12% | 0.1 / 1 | 7 / 64 | 2 / 21 |

- **Memory:** `comet_t` is 7,720 bytes including its lookup tables. The cache holds the sky's dithered colours by radius (27,552 bytes) and, for a quarter of the orbit's ring, each pixel's angle and distance (19,772 bytes). No other buffer.
- **How it stays cheap.** Each sky pixel looks its colour up in the cache by its squared distance from the middle. The trail and halo use integers and inks already multiplied by their alpha. Eyes fill solid spans, and only edge pixels need a root. Without the cache the sky and the ring are computed per pixel, with the same result.
- **Dirty area:** the trail is a thin arc inside rectangles, so about six pixels are sent for each one that changes. Each area costs the knob about 2 ms beside its pixels, so `put_comet` picks the split of its 24-row bands with the least pixels plus 16,384 per area. No joined area exceeds one 472 × 60 draw buffer.
- **Against the renderer before the 2026-12-30 speed-up** (a9806b2): over 84 poses, 21 pixels a frame differ on average and 148 at most. 97% are off by one level of a channel, the largest by four. Another set of 84 poses in the PR review gave 32 on average, 726 at most and five levels. [How to compare](../workflow.md#look-against-another-version).

**Frame rate.** The first version ran at 19.2 Hz on the knob while working. The current one has not run there yet: see [the measurements and the pending check](../features.md#drawing-cost-2026-12-30). There is no tear sync. The head is the most likely place to see a tear.

## Reproduce

```sh
. ~/.espressif/tools/activate_idf_v5.5.5.sh
(cd firmware && idf.py reconfigure)                      # once, for LVGL's fonts
firmware/test/host/comet/run.sh                          # all checks, no other setup needed
firmware/test/host/comet/run.sh /tmp/comet               # also PNG captures and contact sheets
python3 firmware/test/host/comet/compare.py /tmp/comet /tmp/comet/comparison.png   # needs Chrome
```

`run.sh` runs standalone, and `firmware/test/host/run.sh` (so CI too) runs it with its own LVGL objects (`LV_OBJS`). Without `managed_components` it skips only the text samples. It checks:

- Incremental frames against full redraws, pixel for pixel, at 60, 50, 45 and 40 fps: 1,500 frames each of random moods, alerts, gazes, blinks, pushes, lids and time jumps.
- Orbit start, direction, wrap, restart and long jumps, and the same face at the same time at every rate.
- That leaving working clears everything outside the eyes, for every mood and an alert, at 24 orbit positions.
- That the text boxes hold only sky for every mood and eye costume, and extreme gazes.
- The same pixels with, without and with a short cache. The packed blend equals the plain one, and the edge shortcuts stay within one or two of 256 coverage steps of the full formulas.
- At most four areas a frame and three on average.
- 400 random buffers, strides and clips with guard pixels, including off the face.
- NULL and uninitialised state, NULL buffers, NaN and out-of-range inputs. Allocation failure is `comet_init(NULL)`, since the component itself never allocates; the script fails if its objects refer to an allocator.
- Everything again under the address and undefined behaviour sanitizers.
