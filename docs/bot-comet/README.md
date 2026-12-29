# Comet bot face

Comet is a violet night face with starlit eyes. While the bot works, a comet orbits the rim and the eyes follow it. The renderer (#338) is `firmware/components/bot_comet/`, which draws RGB565 pixels. `firmware/main/bot_face.c` puts it on the bot page (#339): [`features.md`](../features.md#bot-face-selection-339-2026-12-30) covers switching, text, fallback and what is still unmeasured.

![Idle, working, waiting, done, error, sleep, alert and the comet at the bottom](faces.png)

The same faces at 35% brightness. The renderer never dims itself; the panel does.

![Dimmed faces](faces-dimmed.png)

## API

Everything is in [`comet.h`](../../firmware/components/bot_comet/include/comet.h). The caller owns one `comet_t` (6,960 bytes, no pointers, nothing to free) and calls it from one task. The component allocates nothing and has no writable static data.

```c
comet_t *c = heap_caps_malloc(sizeof *c, MALLOC_CAP_INTERNAL);
if (!comet_init(c, now_s)) return;            /* false for NULL: keep Classic */

comet_dirty_t dirty;                          /* each frame */
comet_update(c, &pose, now_s, &dirty);
for (int i = 0; i < dirty.n; i++) invalidate(dirty.r[i]);

comet_dst_t dst = {px, stride_px, {x, y, w, h}};   /* each stripe: the face rect the buffer holds */
comet_draw(c, &dst, &clip);
```

- **Coordinates** are face pixels, 466 × 466, y down. The application adds the screen offset and the burn-in drift. Pixels outside the face, the clip or the buffer are never written. The corners outside the circle are painted black.
- **`comet_update`** lists what changed as even-aligned rectangles, at most 24. The first update, and the first after `comet_invalidate`, is the whole face. Call `comet_invalidate` whenever the shown pixels are lost, such as on page entry.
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

**Pose handoff:** set `text` or `alert` in the update that shows the label and clear it in the one that hides it. The eyes move 60 px at once, so do this behind shut lids. That update repaints one 370 × 318 px box. The label must be redrawn with it.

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

Host run (Apple silicon, `-O2`), four simulated seconds per row. **Dirty** is the area sent, **changed** the pixels that differ from the last frame.

| case | fps | frames drawn | rects mean / max | dirty px mean / max | changed px mean / max | host us mean / max |
|---|---|---|---|---|---|---|
| working, eyes follow | 60 | 100% | 3.0 / 4 | 45575 / 65604 | 7500 / 8611 | 111 / 147 |
| working, eyes follow | 50 | 100% | 3.1 / 4 | 48174 / 67352 | 7998 / 8974 | 117 / 160 |
| working, eyes follow | 45 | 100% | 3.2 / 4 | 49851 / 68792 | 8301 / 9140 | 119 / 149 |
| working, eyes follow | 40 | 100% | 3.3 / 4 | 51840 / 67352 | 8622 / 9323 | 122 / 147 |
| working, gaze held | 60 | 100% | 2.4 / 3 | 34008 / 46036 | 6658 / 6820 | 87 / 105 |
| idle, own drift | 60 | 67% | 1.3 / 3 | 17527 / 32684 | 944 / 1897 | 33 / 67 |
| idle, gaze held | 60 | 25% | 0.2 / 1 | 15 / 64 | 4 / 21 | 1 / 2 |
| waiting | 60 | 12% | 0.1 / 1 | 7 / 64 | 2 / 21 | 0 / 2 |
| done | 60 | 60% | 0.7 / 2 | 5237 / 9724 | 256 / 516 | 45 / 102 |
| error | 60 | 60% | 0.7 / 2 | 5237 / 9724 | 185 / 389 | 37 / 83 |
| sleepy | 60 | 0% | 0.0 / 0 | 0 / 0 | 0 / 0 | 0 / 2 |
| alert | 60 | 12% | 0.1 / 1 | 7 / 64 | 2 / 21 | 0 / 2 |

- **Memory:** `comet_t` is 6,960 bytes including its three lookup tables (sky 3.4 KB, trail 1.5 KB, halo 1.7 KB). `comet_dirty_t` is 388 bytes. `comet_update` uses about 1.5 KB of stack. No frame buffer or sprite cache.
- **Flash:** 15.8 KB of code and constants for the ESP32-S3, before the linker drops anything. Linked since #339.
- **Dirty area:** the trail is a thin arc inside rectangles, so about six pixels are sent for each one that changes. Tighter rectangles would mean more transfers, and each costs far more than its pixels ([rendering rules](../face-design.md#rendering-rules-from-the-measurements)). `put_comet` merges 24-row bands until the merge wastes over 4,096 pixels or exceeds one 472 × 60 draw buffer.

**Frame rate.** The target is 60 fps. These numbers do not show that the panel reaches it. At the link's nominal 80 MHz, the pixels alone take about 2.3 ms for the mean working frame and 3.3 ms for the worst (four data lines, 16 bits per pixel). Drawing time, transfer setup and LVGL are extra and unmeasured. Classic's glint-only refresh takes 3.7 ms for a smaller area. The risks for #339 to measure:

- Frames where the comet and eyes both move cost the most. If they miss 16.67 ms, lower `EYE_STEPS` first.
- Both 50 and 45 fps keep the lap time but raise the area per frame by about 6% and 9%. The head moves 7.3 and 8.1 px per frame instead of 6.1.
- The per-pixel float work is untested on the ESP32-S3. The tables should live in internal RAM.
- There is no tear sync. The head is the most likely place to see a tear.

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
- 400 random buffers, strides and clips with guard pixels, including off the face.
- NULL and uninitialised state, NULL buffers, NaN and out-of-range inputs. Allocation failure is `comet_init(NULL)`, since the component itself never allocates; the script fails if its objects refer to an allocator.
- Everything again under the address and undefined behaviour sanitizers.
