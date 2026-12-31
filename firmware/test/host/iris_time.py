#!/usr/bin/env python3
"""Where the time of an iris frame goes on the knob, from saved `timing.py --reset` logs.

    firmware/test/host/iris_time.py [--late] LOG [LOG ...]

Rebuilds the clock of each reveal, so every numbered frame gets its radius, cuts the ring with the real iris.c
and fits a model of the two cores and the wire to draw_NN. It then prices the same frames for a pipeline in which
stripes share the draw buffers and their bytes are swapped while they are mixed. Logs of departures to Weather fit
best: that page does nothing else during a reveal. The model leaves out what a page draws, so on returns it puts that
into its base. It ranks pipelines; it does not replace a knob run. The first pipeline is that of fcdb66c, so fit logs
of that build or older ones only.

--late fits nothing and takes logs of any build. It counts the exits whose new pose came late (rim_wait over 230 ms) and
lists, with block, radius, prep, draw and gap: the slowest frame of each exit with a gap over 30 ms, the frame that shows
a late pose, and each frame that draws at least 6 ms longer than the median of other exits' frames within 8 px of radius.
"""

import argparse
import os
import random
import subprocess
import sys
import tempfile
from pathlib import Path
from statistics import mean, median

HERE = Path(__file__).resolve().parent
FIRMWARE = HERE.parents[1]
sys.path.insert(0, str(FIRMWARE / "tools"))
from reveal_stats import blocks  # noqa: E402

WIRE_NS, SWAP_NS, SWAP_MIXING_NS = 50, 13, 13
BUFFER_PX = 472 * 60
LATE_POSE_MS, LIMIT_MS, LISTED_MS, HEAVY_MS = 230, 33, 30, 6
NEAR_PX, NEAR_MIN, SWAP_AFTER_MS = 8, 5, 23
CUTS = r"""
#include <math.h>
#include <stdio.h>
#include "iris.h"
int main(void)
{
    int from, to;
    while (scanf("%d %d", &from, &to) == 2) {
        iris_rect_t r[IRIS_RECTS];
        int n = iris_rects(from, to, r);
        for (int i = 0; i < n; i++) {
            int w = r[i].x2 - r[i].x1 + 1, rows = IRIS_SEND_MAX / w & ~1;
            for (int y = r[i].y1; y <= r[i].y2; y += rows) {
                int end = y + rows - 1 < r[i].y2 ? y + rows - 1 : r[i].y2, blend = 0;
                for (int v = y; v <= end; v++)
                    for (int x = r[i].x1; x <= r[i].x2; x++) {
                        double d = hypot(x + 0.5 - IRIS_CX, v + 0.5 - IRIS_CY);
                        blend += d < to && d > to - IRIS_BAND;
                    }
                printf("%d,%d,%d ", w, end - y + 1, blend);
            }
        }
        puts("");
    }
}
"""


def radius(ms):
    u = min(max(ms / 420, 0), 1)
    return int(275 * u**3 * (10 - 15 * u + 6 * u * u) + 0.5)


def frames(row):
    """(number, radius, prep, draw, gap, start) in ms; [] when a frame is missing."""
    def ms(key):
        n, _, worst = row.get(key, (0, 0, 0))
        return worst / 1000 if n == 1 else None

    seen = [i for i in range(1, 25) if ms(f"draw_{i:02d}") is not None]
    if ms("last_gap") is None or not seen or any(ms(f"gap_{i:02d}") is None or ms(f"prep_{i:02d}") is None for i in seen):
        return []
    if ms(f"gap_{seen[-1] + 1:02d}") is not None:
        return []
    lag = ms("reveal_lag")
    if lag is None:
        lag = ms("switch") - ms("first_draw") - 34 if ms("switch") > 100 else 0
    done, out = ms("reveal") - ms("last_gap"), []
    for i in reversed(seen):
        prep, draw, gap = (ms(f"{k}_{i:02d}") for k in ("prep", "draw", "gap"))
        at = done - draw - prep - 0.13 - lag
        out.append((i, radius(at), prep, draw, gap, at))
        done -= gap
    return out[::-1]


TMP = tempfile.TemporaryDirectory()


def cut(steps):
    exe = Path(TMP.name, "cuts")
    if not exe.exists():
        iris = FIRMWARE / "components/cinder_cfg"
        Path(TMP.name, "cuts.c").write_text(CUTS)
        subprocess.run([os.environ.get("CC", "cc"), "-O2", f"-I{iris}/include", f"{exe}.c", iris / "iris.c", "-lm", "-o", exe], check=True)
    text = subprocess.run([exe], input="".join(f"{a} {b}\n" for a, b in steps), capture_output=True, text=True, check=True).stdout
    return [[tuple(map(int, s.split(","))) for s in line.split()] for line in text.splitlines()]


def mix_us(stripe, copy, blend, extra=0):
    w, h, mixed = stripe
    return ((w * h - mixed) * (copy + extra) + mixed * (blend + extra)) / 1000


def serial(stripes, copy, blend, setup, base):
    """fcdb66c: one stripe is mixed while the one before is on the wire; core 0 swaps its bytes first."""
    work = [mix_us(s, copy, blend) for s in stripes]
    t, wire = base + work[0] / 2, 0
    for i, (w, h, _) in enumerate(stripes):
        t = max(t, wire)
        hand = setup + w * h * SWAP_NS / 1000
        wire = t + hand + w * h * WIRE_NS / 1000
        t += hand
        if i + 1 < len(stripes):
            t += max(0, work[i + 1] - hand) / 2
    return t / 1000


def shared(stripes, copy, blend, setup, base, rows=4):
    """Stripes share the two buffers; core 0 hands over what is mixed between its steps of `rows` rows."""
    batch, room, batches = 0, BUFFER_PX, []
    for w, h, _ in stripes:
        if w * h > room:
            batch, room = batch + 1, BUFFER_PX
        room -= w * h
        batches.append(batch)
    last = {b: i for i, b in enumerate(batches)}
    steps = [(i, mix_us(s, copy, blend, SWAP_MIXING_NS) * min(rows, s[1] - y) / s[1]) for i, s in enumerate(stripes) for y in range(0, s[1], rows)]
    left = [-(-h // rows) for _, h, _ in stripes]
    mixed, gone = [0.0] * len(stripes), [None] * len(stripes)
    core, wire, sent, k = [base, base], 0, 0, 0
    while sent < len(stripes):
        me = 0 if core[0] <= core[1] or k == len(steps) else 1
        now = core[me]
        if me == 0 and not left[sent] and mixed[sent] <= now and wire <= now:
            core[0] = now + setup
            wire = gone[sent] = core[0] + stripes[sent][0] * stripes[sent][1] * WIRE_NS / 1000
            sent += 1
            continue
        free = None
        if k < len(steps):
            before = last.get(batches[steps[k][0]] - 2)
            free = 0 if before is None else gone[before]
        if free is not None and free <= now:
            i, us = steps[k]
            k += 1
            core[me] = mixed[i] = now + us
            left[i] -= 1
        else:
            core[me] = now + 5
    return core[0] / 1000


def fit_error(rows, stripes, p):
    off = sorted((serial(s, *p) - r[2]) ** 2 for r, s in zip(rows, stripes))
    return mean(off[: len(off) * 95 // 100]) ** 0.5


def fit(rows, stripes):
    rng, best, step = random.Random(1), [60, 200, 200, 600], [25, 40, 70, 300]
    least = fit_error(rows, stripes, best)
    for turn in range(1, 1201):
        trial = [max(0, v + rng.gauss(0, s)) for v, s in zip(best, step)]
        off = fit_error(rows, stripes, trial)
        if off < least:
            best, least = trial, off
        if turn % 200 == 0:
            step = [s * 0.65 for s in step]
    return best, least


def close_fits(rows, stripes, best, least):
    """Costs that explain the log within 10% of the best error: they show how far the log pins the model down."""
    rng, here, found = random.Random(2), best, [best]
    for _ in range(600):
        trial = [max(0, v + rng.gauss(0, s)) for v, s in zip(here, (12, 20, 45, 250))]
        if fit_error(rows, stripes, trial) <= 1.1 * least:
            here = trial
            found.append(trial)
    return found[:: max(1, len(found) // 60)]


def nearest(ring, r):
    return min(ring, key=lambda f: abs(f["to"] - r))


def replay(rings, pipeline, costs):
    """Runs every reveal again with the frame rate as an outcome: a frame starts 16 ms after the last one or when that is
    done. Preparation, and what draw_NN held beyond the ring, are those of the same reveal's frame at the nearest radius."""
    known, gaps, longest = {}, [], []
    for ring in rings:
        start, last, done, mine = ring[0]["at"], ring[0]["from"], None, []
        while last < 275:
            now = radius(start)
            here = nearest(ring, now)
            step = (last, now)
            if now > last and step not in known:
                known[step] = pipeline(cut([step])[0], *costs)
            end = start + here["prep"] + 0.13 + here["rest"] + (known[step] if now > last else 0)
            if done is not None:
                mine.append(end - done)
            start, last, done = max(start + 16, end + 0.3), now, end
        gaps += mine
        longest.append(max(mine))
    gaps.sort()
    return mean(gaps), gaps[len(gaps) * 95 // 100], max(longest), sum(g > 16.67 for g in gaps) / len(gaps), sum(g > LIMIT_MS for g in longest)


def single(block):
    return all(block.get(k, (0,))[0] == 1 for k in ("switch", "reveal"))


def late(text):
    exits = [(n, b, frames(b)) for n, b in enumerate(blocks(text), 1) if single(b)]
    seen = [(n, f) for n, _, found in exits for f in found]

    def over(n, f):
        near = [g[3] for m, g in seen if m != n and abs(g[1] - f[1]) <= NEAR_PX]
        return f[3] - median(near) if len(near) >= NEAR_MIN else None

    poses, long, rows = 0, 0, []
    for n, block, found in exits:
        count, _, wait = block.get("rim_wait", (0, 0, 0))
        wait /= 1000
        pose = wait > LATE_POSE_MS
        gaps = [v[2] / 1000 for k, v in block.items() if (k.startswith("gap_") or k == "last_gap") and v[0] == 1]
        worst = max(gaps, default=0)
        poses += pose
        long += worst > LIMIT_MS
        why = {}
        if found and count == 1 and pose:
            swap = min(found, key=lambda f: abs(f[5] - wait - SWAP_AFTER_MS))
            if abs(swap[5] - wait - SWAP_AFTER_MS) <= 4:
                why.setdefault(swap, []).append("late pose")
        for f in found:
            if (over(n, f) or 0) >= HEAVY_MS:
                why.setdefault(f, []).append("heavy")
        slowest = max(found, key=lambda f: f[4], default=None)
        if slowest and (pose or worst > LISTED_MS):
            why.setdefault(slowest, []).append("slowest")
        for f in sorted(why):
            extra = over(n, f)
            rows.append(f"  {n:5} {wait:8.1f} {f[0]:5} {f[1]:6} {f[2]:5.1f} {f[3]:5.1f} {f[4]:5.1f} {'?' if extra is None else f'{extra:+.1f}':>6}  {', '.join(why[f])}")
        if pose and not any("late pose" in w for w in why.values()):
            rows.append(f"  {n:5} {wait:8.1f}     ?  late pose, its frame is not known")
        if worst > LISTED_MS and (not slowest or worst > slowest[4]):
            rows.append(f"  {n:5} {wait:8.1f}     ?  a gap of {worst:.1f} ms outside the frames rebuilt here")
    lines = [f"{len(exits)} exits, {poses} with rim_wait over {LATE_POSE_MS} ms, {long} with a gap over {LIMIT_MS}.0 ms"]
    if rows:
        lines += ["  block rim_wait frame radius  prep  draw   gap   over  why"] + rows
    return lines


def priced(ring, stripes, costs):
    return [{"from": last, "to": now, "at": at, "prep": prep, "rest": draw - serial(s, *costs)}
            for (last, now, draw, prep, _, _, at), s in zip(ring, stripes)]


def corrected(ring, stripes, fits):
    """The longest gap as measured minus what the model saves: over the whole reveal, and in that frame alone."""
    slow = max(range(len(ring)), key=lambda i: ring[i][4])
    gap, whole, alone = ring[slow][4], [], []
    for costs in fits:
        again = priced(ring, stripes, costs)
        whole.append(gap - replay([again], serial, costs)[2] + replay([again], shared, costs)[2])
        alone.append(gap - serial(stripes[slow], *costs) + shared(stripes[slow], *costs))
    return ring[slow][5], gap, whole, alone


def report(path):
    rows, rings, numbers, worst, reveals = [], [], [], 0, 0
    for number, block in enumerate(blocks(path.read_text()), 1):
        if not single(block):
            continue
        last, ring = 0, []
        for i, r, prep, draw, gap, at in frames(block):
            if r > last:
                ring.append((last, r, draw, prep, gap, i, at))
            last = r
        if not ring:
            continue
        reveals += 1
        span = [min(b, 236) ** 2 - max(a - 42, 0) ** 2 for a, b, *_ in ring]
        worst += max(ring, key=lambda f: f[4])[5] == ring[span.index(max(span))][5]
        ring = [f for f in ring if f[1] >= 60]
        rows += ring
        rings.append(ring)
        numbers.append(number)
    print(f"{path}: {reveals} reveals, the longest gap is in the widest ring's frame in {worst}")
    if len(rows) < 40:
        return print("  too few frames to fit")
    stripes = cut([f[:2] for f in rows])
    (copy, blend, setup, base), rms = fit(rows, stripes)
    print(f"  one core: {copy:.0f} ns a copied px, {blend:.0f} a blended px; {setup:.0f} us a transfer, {base:.0f} us a frame; {rms:.2f} ms RMS")
    print("  radius      n   gap  prep  draw | model  shared |     px  transfers")
    for low, high in ((60, 100), (100, 150), (150, 185), (185, 215), (215, 238), (238, 276)):
        here = [(f, s) for f, s in zip(rows, stripes) if low <= f[1] < high]
        if not here:
            continue
        p = (copy, blend, setup, base)
        print(f"  {low:3}-{high - 1:3} {len(here):5} {mean(f[4] for f, _ in here):5.1f} {mean(f[3] for f, _ in here):5.1f} {mean(f[2] for f, _ in here):5.1f} |"
              f" {mean(serial(s, *p) for _, s in here):5.1f} {mean(shared(s, *p) for _, s in here):7.1f} |"
              f" {mean(sum(w * h for w, h, _ in s) for _, s in here):6.0f} {mean(len(s) for _, s in here):6.1f}")
    costs, k, raw = (copy, blend, setup, base), 0, []
    for ring in rings:
        raw.append((ring, stripes[k : k + len(ring)]))
        k += len(ring)
    rings = [priced(ring, cuts, costs) for ring, cuts in raw]
    gaps = sorted(f[4] for f in rows)
    print("  gaps from 60 px on    mean   p95   max  over 60 Hz  reveals over 33 ms")
    slow = [max(f[4] for f in ring) for ring, _ in raw]
    found = mean(gaps), gaps[len(gaps) * 95 // 100], gaps[-1], sum(g > 16.67 for g in gaps) / len(gaps), sum(g > LIMIT_MS for g in slow)
    for name, r in (("measured", found), ("replayed as it was", replay(rings, serial, costs)), ("replayed, shared", replay(rings, shared, costs))):
        print(f"  {name:20} {r[0]:5.1f} {r[1]:5.1f} {r[2]:5.1f} {r[3]:11.0%} {r[4]:6}")

    if found[4]:
        fits = close_fits(rows, stripes, list(costs), rms)
        print("  exits over 33 ms: measured minus the modelled saving (range over costs that fit within 10% of the best error)")
        print("  block frame  measured | replayed: was   now | minus the exit's saving | minus that frame's saving")
        for number, gap, (ring, cuts), again in zip(numbers, slow, raw, rings):
            if gap <= LIMIT_MS:
                continue
            frame, _, whole, alone = corrected(ring, cuts, fits)
            was, now = replay([again], serial, costs)[2], replay([again], shared, costs)[2]
            print(f"  {number:5} {frame:5} {gap:9.2f} | {was:13.2f} {now:5.2f} | {whole[0]:8.1f} ({min(whole):.1f} to {max(whole):.1f}) |"
                  f" {alone[0]:8.1f} ({min(alone):.1f} to {max(alone):.1f})")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("log", type=Path, nargs="+")
    parser.add_argument("--late", action="store_true", help="only count and list late poses and slow or heavy frames")
    args = parser.parse_args()
    for log in args.log:
        if args.late:
            print(f"{log}: " + "\n".join(late(log.read_text())))
        else:
            report(log)
