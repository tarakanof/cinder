# Workflow: issue to flashed knob

The issue → spec → worktree → PR → review → merge loop is the same as Ember's (specs are the maintainer's private notes, not in the repo):
[`~/Github/Ember/docs/WORKFLOW.md`](https://github.com/tarakanof/Ember/blob/main/docs/WORKFLOW.md).
This file holds what differs for firmware. Safety rules: [`../AGENTS.md`](../AGENTS.md).

Issue numbers written as #N or cinder#N refer to the original private repository; Ember#N refers to the public [Ember](https://github.com/tarakanof/Ember) repository.

## Issues and PRs

- Worktrees:
  `git worktree add ~/Github/cinder-wt/<slug> -b <type>/<issue>-<slug> origin/main`.
- T3 Code: `t3.json` defines the project actions. A new T3 worktree links `AGENTS.local.md`
  from the main checkout; "Host tests" and "Build" run the steps under Build and test, and
  "Host tests" first runs `idf.py reconfigure` when `managed_components` is missing, so the
  LVGL tests are not skipped. Flashing is not an action: it needs the flash lock and the knob.
  T3 adds the actions only on import (the thread header's action menu → "From t3.json");
  import again after they change.
- A feature that needs server support gets a paired Ember issue; the PRs link
  each other. Ember stays backward compatible: the knob decodes non-strictly and
  the server ignores unknown checkin fields, so either side can be deployed first.
  In the repos the order is fixed: the protocol change merges in Ember first (below).
- **A protocol change starts in Ember.** The view, checkin, config and action shapes
  are Ember's (`docs/DEVICE-PROTOCOL.md` there, goldens in `cmd/ember/testdata/devices/`).
  Change them in an Ember PR first; once it is merged, run
  `firmware/tools/sync-ember-fixtures.sh <v* tag or commit SHA>` here and commit the result
  on its own (`test(fixtures): sync Ember fixtures to <ref>`), so the diff is the contract
  change under review. The script replaces `firmware/test/host/fixtures/ember/` and records
  the resolved commit in its `SOURCE`; it needs `gh`, not an Ember checkout. Never edit
  the fixtures by hand. `test_fixtures.c` parses each one with the firmware's own parsers
  and rebuilds `checkin_req_*` with `dev_checkin_body`; a new fixture file needs a test. Ember's demo
  scenes (`demo/<scene>.json`, full view answers with a `demo` block) need none: `test_demo.c` parses every one.
- **New checkin request fields.** The rebuilt body must match the fixture, except for
  paths listed in `NOT_YET_SENT[]` in `test_fixtures.c` (`".caps"`, `".diag.foo"`): the
  sync commit that brings a field the firmware does not send yet adds its path there, and
  the firmware PR that starts sending it removes the entry. A listed path the firmware
  sends, or that no fixture has, fails, and so does a key the firmware sends that the
  fixture lacks, so the firmware never sends a field before Ember's goldens have it.
- **New caps feature tokens.** `NOT_YET_SENT` matches object keys only; `caps.features` is
  an array. A token in Ember's feature registry that the firmware sends before
  `checkin_req_caps.json` lists it goes in `FEATURES_AHEAD[]` in `test_fixtures.c`
  (`wx_faces` since 0.9.51, `wx_moments` since 0.9.65, `demo` since 0.9.66, `np_cover` since 0.9.84, `usage` since #208, `shown` since #245, `idle_dim` since #256, `wx_face_list`, `pomo_colors` and `np_dim` since #257, `lan_pair` since #258, `print_moments` since #322, `room` since #306): the test drops it from the firmware's list before comparing,
  fails when a caps body does not carry it exactly once or no caps fixture is checked, and
  fails once the fixture has it (then remove
  the entry in the sync commit).
- **New page ids.** `test_pages.c` requires the page table to equal Ember's default page list (`config_default.json`), so a
  new page lands after Ember's. An Ember default page the table does not have yet goes in `PAGES_LATER[]` in
  `test_pages.c` (empty since #306 added the `room` row); the firmware PR that adds the page removes the entry. A table page that `checkin_req_caps.json` does not list yet goes in `PAGES_AHEAD[]` in
  `test_fixtures.c` (`day` since #283, `controls` since #144, `print` since #321, `room` since #306); it fails once the fixture lists it, then remove the entry in the sync commit.
  A row can exist before its page shows: its `visible` hook keeps it out of the turn list (`pages_visible`), with the table indexes unchanged.
- **Build flags in host tests.** Host builds have no `sdkconfig.h`, so a component that gates on a `CONFIG_*` flag gets it
  from its `CMakeLists.txt` (`target_compile_definitions`), and `run.sh` passes it with `-D`: `test_fixtures` builds with
  `-DCONFIG_CINDER_ROOM=1` (it checks the `room` token in `FEATURES_AHEAD`), and `test_caps` runs once with the flag on and once off.
  `caps.pages` compares as a set, as Ember does.
- Feature and fix PRs leave `PROJECT_VER` in `firmware/CMakeLists.txt` alone. A
  separate release PR (`chore(release): X.Y.Z`) bumps it once for everything merged
  since the last release (patch for fixes and small features), then `release.sh X.Y.Z`
  tags it. The version shows in the checkin.
- PR evidence: host test output, a screen snapshot for UI, measured numbers
  (frame time, CPU per core, heap, latency) before and after.
- Record the feature's design, measurements and user decisions in
  [`features.md`](features.md) in the same PR. Board facts go in [`llm.md`](llm.md).

## Build and test

```sh
. ~/.espressif/tools/activate_idf_v5.5.5.sh
cd firmware
test/host/run.sh          # host tests: pure C (bot, view, provision, ota, http_conn on a fake esp_http_client, Ember fixtures, title and face fonts, ...) and the secret_scan.py and stack_walk.py unit tests; neither tool runs on an image here
idf.py build
python3 tools/secret_scan.py build/cinder.bin build/cinder.elf
```

- The weather component runs `gen_art.sh` during the firmware build. It uses a native C11
  compiler (`cc`, or set `HOST_CC` to a host compiler) to generate `wx_art.h` in the build
  directory from the weather renderer. The same compiler runs `components/bot/gen_glint.sh`
  to generate `glint_art.h` in the main build directory. The host tests compare both sets
  of packed pixels with the procedural renderers.
- CI builds the host tests with GCC (the `espressif/idf` image); macOS's `cc` is clang, which misses some of GCC's
  `-Werror` warnings (`-Wformat-truncation`). `run.sh` takes `CC`: with Homebrew GCC, run
  `IDF_PATH=<esp-idf> CC=gcc-16 test/host/run.sh` without the IDF activate script (its PATH puts another `as` first,
  which GCC cannot use) before pushing C changes.
- The title font test needs `managed_components/lvgl__lvgl` (LVGL's font decoder). Without
  it `run.sh` skips that test with a warning and runs the rest; run `idf.py reconfigure` or a
  build first to include it.
- **Every build is secret-free** (since 0.9.16): no Wi-Fi password, Ember URL or token is
  compiled in. A knob gets its Wi-Fi over Improv USB provisioning and its device token
  from pairing in the Ember app. `tools/secret_scan.py` checks an image against the values
  in `sdkconfig.secrets` and the Ember master token (`~/.config/ember/producer.env`); it
  prints key names and booleans only.
- `sdkconfig` is generated and gitignored. When `sdkconfig.defaults` gains an
  option (a new font, a FreeRTOS flag), an old local `sdkconfig` hides it and the
  build fails with an undeclared symbol. Fix: back up and delete
  `firmware/sdkconfig`; the next build regenerates it from `sdkconfig.defaults`.
  **A `sdkconfig` from before 0.9.16 must be deleted** (back it up first if you like): it has no app
  rollback and may hold the dev seed and its secrets. The build stops with a CMake error in
  that case (no rollback, `BOOTLOADER_PROJECT_VER` < 2, or `CINDER_DEV_SEED=y` without
  `-D CINDER_SEED_SECRETS=1`); delete `firmware/sdkconfig` and build again to regenerate it.
- Opt-in dev seed (not recommended; only for a knob that cannot be provisioned over
  USB): copy `sdkconfig.secrets.example` to `sdkconfig.secrets` (`cp`, never `cat`;
  never print it) and build into its own directory:
  `idf.py -B build-seed -D SDKCONFIG=build-seed/sdkconfig -D CINDER_SEED_SECRETS=1 build`.
  It seeds Wi-Fi and the Ember URL only, never a token. Such an image fails the
  secret scan and Ember refuses it (`dev_seed_build`): never upload or release it.

## Releases and OTA (`firmware/tools/`)

| Script | Does |
|---|---|
| `build_release.sh [--version X.Y.Z] [--ota-test crash_boot\|no_checkin\|no_render\|lvgl_stall\|none] [--dir DIR]` | Secret-free build from `sdkconfig.defaults` only into `build-release/` (own `sdkconfig`); fails on `CINDER_DEV_SEED=y` or a secret scan hit; prints version, build, size, SHA-256 |
| `publish.sh [--release] [--replace] [--no-build]` (+ build options) | Builds, then uploads `cinder.bin` (`POST /v1/firmware?channel=test\|release`) and `cinder.elf` (`PUT /v1/firmware/<version>/elf`) with only `EMBER_TOKEN`/`EMBER_SERVER_URL` read from `producer.env` (or `$EMBER_ENV_FILE`; not exported, never echoed); promotes the channel with `PATCH` when Ember already held the bytes on the other one; fails unless `GET /v1/firmware` then lists the local SHA-256, the channel and the ELF |
| `release.sh X.Y.Z` | Clean, in-sync `main` with `PROJECT_VER` X.Y.Z: tags and pushes `vX.Y.Z`, waits for the release workflow, downloads the GitHub Release, checks it came from that run at that commit (immutable release, author, time window, exact assets, equal to the run's artifact), `SHA256SUMS` and each asset's build provenance attestation (`gh attestation verify --repo tarakanof/cinder --cert-identity https://github.com/tarakanof/cinder/.github/workflows/release.yml@refs/tags/vX.Y.Z --source-ref refs/tags/vX.Y.Z --source-digest <commit> --deny-self-hosted-runners`), then uploads those bytes (`publish.sh --release --no-build --dir`). Never builds locally; a re-run skips what is done, re-runs a failed workflow and resumes from the pushed tag even after `main` moved |

- CI (`.github/workflows/ci.yml`, every PR and push to `main`): host tests, a secret-free
  `idf.py build` in `espressif/idf:v5.5.5` (pinned by digest), the secret scan and `idf.py size`
  in the job summary. No secrets. Release builds come only from `.github/workflows/release.yml`
  (tag `vX.Y.Z`, on `main`, matching `PROJECT_VER`; host tests run there too; a `vX.Y.Z-suffix` tag makes a prerelease that
  `release.sh` never uploads). The release job attests `cinder.bin`, `cinder.elf` and `SHA256SUMS`
  (`actions/attest-build-provenance`; only that job gets `id-token: write` and `attestations: write`).
  Releases are immutable (repo setting) and `v*` tags cannot be moved or deleted (ruleset), so a release
  is never replaced with other bytes. `release.sh` targets `tarakanof/cinder` only and fails on any check;
  releases made before the attestation step (v0.9.28 and older) cannot pass it.
- Uploads default to channel `test`: they install only with the app's **Update** button.
  Automatic mode installs only `release` builds.
- OTA test images: `publish.sh --dir build-test --version <next> [--ota-test FAULT]`
  (`CONFIG_CINDER_OTA_TEST`: 2 min rollback timer, CINDER1 `ota_fault`; `no_render` freezes the
  screen and should roll back with `health_render` about 2 min after boot; 62 min while a Pomodoro runs; `lvgl_stall`
  freezes it once the image is valid, so the stall watchdog aborts and the next boot reports `lvgl_stall`). A pending image the
  health gate holds back can be accepted over USB with `tools/ota_fault.py valid` (any build). Delete test
  uploads afterwards (`DELETE /v1/firmware/{version}`, once the knob runs a release build).
- Design and the on-knob test plan: [`features.md`](features.md), "OTA from Ember".

## Flash

To flash your own knob, the steps in the [README](../README.md#flash) are enough. The rules
below are the maintainer's, for agents that work on the maintainer's paired, live knob.

### Maintainer rules (live device)

Flash only when the user asks or approved it for this change. The knob is live.

1. Take the lock (every session and agent shares one knob):
   `mkdir /tmp/cinder-knob-flash.lock && echo "$$ TASK" > /tmp/cinder-knob-flash.lock/owner`.
   If it exists, wait. It is stale only when it is older than 15 min and no
   `idf.py`/`esptool` process runs; then remove it.
2. Find the port: `ls /dev/cu.usbmodem*` (303a:1001). It changes after a replug
   (`usbmodem101`, `usbmodem1101`); the tools default to `usbmodem1101`, so
   pass `--port`.
3. Dev loop: `idf.py -p <port> app-flash erase-otadata`. After an OTA the knob may
   run `ota_1`; `app-flash` always writes `ota_0`, so without `erase-otadata` it would
   keep booting the old `ota_1`. Blank otadata boots `ota_0` and loses nothing else
   (NVS, coredump and `ota_1` stay). A full `flash` also rewrites the bootloader and
   partition table: only with the user's approval (the one-time rollback bootloader
   step, below). `erase-flash` wipes NVS (pairing, Wi-Fi, device token): never.
   esptool's own reset during a flash is expected; never toggle DTR/RTS yourself
   (no `idf.py monitor`, no serial terminal).
4. Verify: wait for the boot, then check the last checkin on the live server
   (`GET /v1/devices`, owner token): new `fw` version, `fw_build`, `ota.slot` and
   `ota.image`, `link_mhz`, heap. Take a snapshot.
5. Remove the lock (`rm -r /tmp/cinder-knob-flash.lock`).

If USB goes silent after a flash, ask the user to replug; don't toggle lines.

**One-time rollback bootloader (OTA, #10).** Two stages, both from `build-release`
only (`tools/build_release.sh`), never from a `build/` with an old `sdkconfig`. Each
stage takes the flash lock (steps 1-2 above) and releases it afterwards.

Stage 1, app only on the old bootloader (0.9.16 reports `ota.rollback:false` there, so
Ember sends no offers):

```sh
idf.py -B build-release -D SDKCONFIG=build-release/sdkconfig -p <port> app-flash erase-otadata
```

Check the checkin: `fw` 0.9.16, `fw_build`, `slot:0`, still paired.

Stage 2, once, with the user near the knob and their approval. First two read-only
backups (`read_flash` neither erases nor writes; esptool's reset is expected) into the
main checkout's git-ignored `backup/`. Use the date as `D`:

```sh
B=~/Github/cinder/backup D=$(date +%Y%m%d)
python -m esptool --chip esp32s3 -p <port> -b 921600 read_flash 0x0 0x8000 $B/knob-boot-$D.bin
python -m esptool --chip esp32s3 -p <port> -b 921600 read_flash 0x9000 0x8000 $B/knob-nvs-otadata-$D.bin
(cd $B && shasum -a 256 knob-boot-$D.bin knob-nvs-otadata-$D.bin > knob-pre-ota-$D.sha256)
idf.py -B build-release -D SDKCONFIG=build-release/sdkconfig -p <port> flash
```

- `knob-boot-*.bin` is 0x0-0x7FFF: the old bootloader. `knob-nvs-otadata-*.bin` is
  0x9000-0x10FFF: NVS (Wi-Fi password, device token, settings) and otadata. That file is
  a secret: never `cat`, `hexdump`, `strings` or commit it. Print only its SHA-256.
  `backup/` and `*.bin` are git-ignored.
- The flash writes 0x0 bootloader, 0x8000 partition table (identical bytes), 0xF000 blank
  otadata and 0x20000 `ota_0`. NVS (0x9000), phy (0x11000), `ota_1`, coredump and storage
  are not written.
- Check the checkin: `ota.rollback:true`, `slot:0`, `image:"valid"`.
- Restore, only if the knob no longer boots:
  `python -m esptool --chip esp32s3 -p <port> write_flash 0x0 $B/knob-boot-$D.bin`, after `shasum -a 256 -c`.

## Dev tools (`firmware/tools/`)

The port tools open it with raw termios and leave DTR/RTS alone; their effects are RAM only, except a sideways swipe on the bot page (it stores the face).

| Tool | Use |
|---|---|
| `snapshot.py --out x.png` | Screen as PNG (show the user, PR evidence) |
| `chase.py --style full\|half [--fps N] [--laps N]` | Start a glint chase now (needs working mood); `--fps` sets the chase eye rate until a reboot |
| `timing.py [--reset]` | Wipe finish and two following refreshes (`last_*`, `next_*`, `after_gap`), wipe preparation stages (`mid_*`, `host_label`), per-strip intervals and work (`frame_NN`, `prep_NN`, `draw_NN`, `gap_NN`), display timings (`switch`, `first_draw`, `wipe`, `wipe_prep`, `wipe_wait`, `wipe_gap`, `wipe_one`, `wipe_multi`, `wipe_io`, `wipe_cpu`, `wipe_last`, `reveal`, `large`, `full`), bot opening (`bot_setup`, `bot_pose`, `bot_tick`), setup stages (`pre_nav`, `nav`, `fx`, `poll`, `dispatch`, `moments`, `pose_calc`, `bot_bind`), weather cleanup (`wx_hide`, `wx_detach`, `wx_free`), weather (`wx_bake`, `wx_ready`, and its arrival after the reveal: [`arrive_*`](features.md#the-arrival-of-the-weather-page)), Sol and Comet (`face_step`, `face_draw` per drawn area, `face_px` pixels per step), bot rim and music-face spans. Reports counts, average and maximum µs since boot or the last reset. See `features.md`, “Page wipes and bot hops” |
| `reveal_stats.py [--frames] LOG...` | Interval mean, p95, worst and late counts at 60, 50, 45, 40 and 30 Hz, pixels and transfers of page reveals, and with `--frames` every frame of the reveal, from saved `timing.py --reset` output (no port) |
| `input.py push\|long\|turn\|touch\|page\|swipe_up\|swipe_down\|swipe_left\|swipe_right` | Simulate knob input (needs `CONFIG_CINDER_DEV_INPUT`, default on). A sideways swipe on the bot page changes the face, which the knob stores 2 s later |
| `measure_view_latency.py` | Mood latency and idle traffic against Ember |
| `gen_tool_marks.py` | Regenerate `components/bot/tool_marks.c` (venv; no port) |
| `gen_title_font.py [TTF]` | Regenerate `main/font_title_bold.c`, the OTA face's bold title glyphs (Pillow; no port) |
| `gen_face_fonts.py [TTF]` | Regenerate `main/font_face_36.c` and `main/font_digits_96.c`, the weather/music face subsets (Pillow; no port) |
| `sync-ember-fixtures.sh <v* tag or commit SHA>` | Replace `test/host/fixtures/ember/` with Ember's device-protocol fixtures at an existing `v*` tag or a 7-40 lowercase hex commit SHA, demo scenes (`demo/`) included (`gh`; no port) |

To put the bot in working mood without real work, post a demo session to Ember
and re-post every 10 s (Ember `docs/WORKFLOW.md` step 7).

## Human docs

`docs/enclosure.html` is generated from a separate source; do not edit it by hand.

## Display regression checks

Run `firmware/test/host/run.sh` with LVGL present as described under Build and test. CI runs this suite. The eye test compares incremental frames to full redraws, follows two glint laps, and checks the display area submitted for a fixed 18-row wipe finish and a small gaze shift. The limits are 18,000 pixels for the last strip with glint and 12,000 pixels in one transfer for the resumed gaze. The measured reference is 17,736 and 11,524 pixels. These limits allow small alignment changes. A host test cannot establish panel frame rate or detect physical tearing.

After a change to the iris's sending, `two_core.c` or a renderer's row split, also run `firmware/test/host/tsan.sh` (thread sanitizer, 13 minutes in one run beside other work, most of it in `bot_face poses`; [scope and the one suppression](features.md#transition-stalls-2026-12-30)) and `python3 firmware/tools/stack_walk.py firmware/build/cinder.elf two_core`.

`firmware/test/host/paced.sh [other firmware directory]` estimates the frame times of returns to Sol and Comet on the knob from the pixels each frame draws and sends ([method and limits](features.md#comet-on-the-ring)). With `SCENES=120` it compares returns on all three faces with a constant mood, a new label and mood changes ([what it assumes](features.md#mood-changes-in-a-reveal)). With `REPLAY=70` it replays the knob run of 437680e, a second of every return with the first frames after the reveal, at costs taken from that run ([how it compares with the knob](features.md#the-knob-run-at-437680e)). With `LANDINGS=70` it replays the run of 2b8316d on Classic: the mood changes in the frame that opens the page, so the outline, the badge and the settle meet the end of the reveal and the first two frames after it ([how it compares](features.md#the-knob-run-at-2b8316d)). `EXITS=10` replays the exits from Weather to Comet of build `d3e7785d` ([what it shows](features.md#leaving-weather-for-comet)), and `LATE_S=0.1` with it brings the mood that many seconds later ([why](features.md#a-late-status-at-a-small-radius)). With `WEATHER=20` it replays the arrival of the weather page after the reveal on all seven faces, 20 visits a look, also for an older firmware directory ([what its costs rest on](features.md#the-arrival-of-the-weather-page)). `WEATHER_EXITS=1` with it times keeping the page on a turn instead, in the arrival, at rest and in a fade, on this computer ([what it shows](features.md#exit-timing-of-the-weather-page)). It checks nothing, reads low in Comet's slowest frames and does not replace a knob run.

`python3 firmware/test/host/iris_time.py LOG` reads saved timing logs instead: it gives each frame of a reveal its radius, says where the time of the ring goes, and replays the reveals with the sending of fcdb66c and with today's ([what it shows and its limits](features.md#the-widest-ring)). For an exit over 33 ms it also gives the measured gap minus the modelled saving. Give it logs of fcdb66c or older for that. It takes up to a minute a log; run several side by side. With `--late` it fits nothing and takes any build's logs: it counts the exits whose new pose came late and lists their frames, the slowest frame of each exit over 30 ms and every frame that draws well above others at its radius. It names incomplete replies with their longest known gap and exits whose frames could not be rebuilt, and ends with the result over all logs given. `--swaps` gives the cost of the frame that shows Classic's new outline, apart for exits with and without a new label ([why](features.md#classics-new-outline-in-a-reveal)). `--poses` gives the same counts of complete exits and late poses without any time, to decide on more exits ([how to read both](features.md#the-widest-ring)).

For the paired knob, follow the live-device rules before testing. The following optional measurement switches pages over USB. It uses the current app and resets only timing counters. Start on the working bot with weather one step forward, set `port` to the verified knob port, and run from the repo root. Use the same weather scene, bot mood and dwell sequence when comparing builds. Stop if the visible page order or mood changes. Do not replay an unacknowledged input until a snapshot confirms the current page.

```sh
(
    set -e
    : "${port:?Set port to the knob USB device}"
    log=$(mktemp)
    echo "Timings in $log"
    python3 firmware/tools/timing.py --port "$port" --reset >/dev/null
    for pass in 1 2 3; do
        for delay in 1.15 1.4 0.54 0.62 1.03 0.71 0.48 1.16 0.9 0.53; do
            python3 firmware/tools/input.py --port "$port" page -n 1
            sleep 1.05
            python3 firmware/tools/timing.py --port "$port" --reset >>"$log"
            python3 firmware/tools/input.py --port "$port" page -n -1
            sleep "$delay"
            python3 firmware/tools/timing.py --port "$port" --reset >>"$log"
        done
    done
    python3 firmware/tools/check_display.py "$log"
)
```

The checker reads saved text offline. It ignores weather-only windows and rejects incomplete or mixed returns. Check for exactly one weather hide, bot setup, switch, final redraw and each of the next two pixel gaps. Each gap has a 1/60 s budget. Default warning thresholds are 75% on time for the first gap and 40% for both together, based on the earlier 45/60 and 27/60 results in [the post-wipe measurements](features.md#first-animation-frame-after-the-wipe-2026-12-29). These are regression thresholds, not the target frame rate. Exit 1 means a threshold was missed. Exit 2 means insufficient data or invalid arguments. Override with `--min-returns`, `--min-first-pct` and `--min-both-pct`. Repeat an unexpected result and inspect `wx_ready`, `next_idle`, `next_prep`, `next_wait`, `next_draw` and `after_gap` before attributing it to a code change.

## Drawing cost

`firmware/test/host/cost/run.sh` estimates what Sol, Comet, the iris and Classic's stroke rasteriser cost on the knob without a knob. It compiles them with the ESP32-S3 compiler, turns the machine code into C (`s3_to_c.py`), runs that on the host and adds up cycles: one per instruction plus load, multiply, float, branch and call delays. It leaves out cache misses, PSRAM time, LVGL and the display link. Each picture is compared with the same code run natively, and a pixel more than three levels off fails the run: then the translation is wrong, and so are the cycles. It also prices the iris: mixing the ring at three radii, on one core, and the weather page (`weather.c`): two steps of its arrival, a whole page, the page kept for the iris, the mercury and the forecast drop. `classic.c` prices the frame in which Classic's outline changes: the search for its areas, its label and the painting, with LVGL's own circle mask, so it needs LVGL in `managed_components`. `twins.c` checks the translator on two same-named functions and a long loop. Source the ESP-IDF script first; without the compiler it skips. The host suite and CI run it, and it fails when a scene goes over its budget in `cost.c`. Raise a budget only with a reason in the PR.

```sh
firmware/test/host/cost/run.sh                                  # this checkout, against the budgets
COST_FUNCTIONS=1 firmware/test/host/cost/run.sh                 # also the most expensive functions
mkdir /tmp/old && git archive a9806b2 firmware/components | tar x -C /tmp/old
firmware/test/host/cost/run.sh /tmp/old/firmware                # another version, no budgets
```

## Look against another version

`firmware/test/host/look/run.sh <other firmware directory>` draws 84 poses a face (six moods and the alert, four lid positions, three gazes) with both versions on the host and prints how many pixels differ and by how many RGB565 levels. Sound, pushes and the knob's turn are not in it.

```sh
mkdir /tmp/old && git archive a9806b2 firmware/components | tar x -C /tmp/old
firmware/test/host/look/run.sh /tmp/old/firmware
```
