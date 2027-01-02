# cinder

ESP-IDF firmware for the VIEWE round AMOLED knob: Ember's desk display (bot face, agent status, Pomodoro, weather, now playing) and later a BLE media remote. Server side: `~/Github/Ember` (read its `AGENTS.md` before changing it).

## Docs

- [`docs/page-motion.md`](docs/page-motion.md): approved Soft iris + eyes motion, simulator and acceptance checks. Read before changing page transitions, bot arrival or display clipping and scheduling. Follow the motion contract and run the listed regression checks.
- [`docs/workflow.md`](docs/workflow.md): issues, PRs, build, sdkconfig fixes, flashing, dev tools. Read before building or flashing.
- [`docs/llm.md`](docs/llm.md): verified pin map, board facts, toolchain decisions. Read before touching hardware, pins or the BSP.
- [`docs/hardware-expansion.md`](docs/hardware-expansion.md): speaker and sensor add-ons over J2, parts list, voltage rules, enclosure fit. Read before wiring anything to J2.
- [`docs/hardware-test.md`](docs/hardware-test.md): the J2 hardware test image (`firmware/hwtest/`), its host tool, flash and restore, bring-up order. Read before building or flashing it.
- [`docs/features.md`](docs/features.md): design, measurements and user decisions per feature. Read the feature's section before changing it.
- [`docs/firmware-plan.md`](docs/firmware-plan.md): pages, input model, build order. Read before adding a page or input.
- [`docs/face-design.md`](docs/face-design.md): face design system, device rendering rules, next-session guide. Read before building a weather, music or bot-moment face.
- [`docs/bot-review.md`](docs/bot-review.md): review of the bot face and the BotNext proposals, with measurements. Read before changing `bot_behavior.c` or `bot_view.c`.
- [`docs/features.md`, bot face selection](docs/features.md#bot-face-selection-339-2026-12-30): Classic, Sol and Comet on the bot page: switching, text, fallback, limits. Read before changing `bot_face.c` or `components/bot_style`.
- [`docs/bot-sol/README.md`](docs/bot-sol/README.md) and [`docs/bot-comet/README.md`](docs/bot-comet/README.md): the two renderers' APIs, tests and costs. Read before changing `components/bot_sol` or `components/bot_comet`.
- [`design/faces/README.md`](design/faces/README.md): the face design sources (canvas export, gallery, generators). Read before editing anything under `design/faces/`.
- `AGENTS.local.md` (gitignored; template `AGENTS.local.md.example`): toolchain notes, doc sources, notes location. Read before installing tools or editing `docs/enclosure.html`.

## Maintainer rules (live device)

These protect the maintainer's paired knob, machine and secrets. Agents working in the maintainer's checkout follow them as written; on your own knob, adapt them.

- **The knob is the user's live, paired device.** Never point it away from the live Ember server (`set_ember` to a scratch URL, a scratch device token, a test build that does either), re-mint it, change its Wi-Fi or factory-reset it without asking. If allowed, restore it and confirm a live checkin before you report.
- Flash app only (`app-flash erase-otadata`, see `docs/workflow.md`), under the flash lock; never erase NVS. A full `flash` (bootloader) only with the user's approval. Never toggle DTR/RTS yourself on the knob's USB port (no `idf.py monitor`); esptool's reset during a flash is expected.
- Never burn eFuses. Back up or verify `backup/` before anything that erases flash.
- Never print or commit `sdkconfig.secrets`, Wi-Fi passwords or tokens. Builds are secret-free; never upload a dev-seed build. Release images come only from CI (`tools/release.sh`); never upload a local build to channel `release`.
- Install software only after the user approves it.
- `vendor/` and `backup/` are local-only and git-ignored.

## Bot page input

Every gesture on the bot page has an owner. Check this list and `page_bot_input` before adding one.

- Swipe left or right: the next or previous face, stored on the knob only. While a usage screen is open it steps the account instead, and turns do too.
- Tap: the usage screens when Ember sends accounts, else a push. Push: the bot's hop. Turn: the bot looks. Long push: the mood demo.
- Swipe up or down, push and turn: the page. The first input on a dark panel only wakes it; during a demo any input ends the demo.
- Classic is the default and the fallback. No face starts a task or a timer, and only the shown one is drawn.

## Rules

- **No code comments.** The why goes in the commit message, PR description or `docs/features.md`. Exceptions, one line each: hardware/protocol quirks that look like bugs (name the quirk, point at the doc), a header's non-obvious contract (units, ownership, ISR/task context), generated-file headers and licence notes.
- Conventional Commits; no `Co-Authored-By` trailers.
