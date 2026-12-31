#!/usr/bin/env python3
"""Where the time of an iris frame goes on the knob, from saved `timing.py --reset` logs.

    firmware/test/host/iris_time.py LOG [LOG ...]

Rebuilds the clock of each reveal, so every numbered frame gets its radius, cuts the ring with the real iris.c
and fits a model of the two cores and the wire to draw_NN. It then prices the same frames for a pipeline in which
stripes share the draw buffers and their bytes are swapped while they are mixed. Logs of departures to Weather fit
best: that page does nothing else during a reveal. The model leaves out what a page draws, so on returns it puts that
into its base. It ranks pipelines; it does not replace a knob run.
"""

import argparse
import os
import random
import subprocess
import sys
import tempfile
from pathlib import Path
from statistics import mean

HERE = Path(__file__).resolve().parent
FIRMWARE = HERE.parents[1]
sys.path.insert(0, str(FIRMWARE / "tools"))
from reveal_stats import blocks  # noqa: E402

WIRE_NS, SWAP_NS, SWAP_MIXING_NS = 50, 13, 13
BUFFER_PX = 472 * 60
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


def fit(rows, stripes):
    def error(p):
        off = sorted((serial(s, *p) - r[2]) ** 2 for r, s in zip(rows, stripes))
        return mean(off[: len(off) * 95 // 100]) ** 0.5

    rng, best, step = random.Random(1), [60, 200, 200, 600], [25, 40, 70, 300]
    least = error(best)
    for turn in range(1, 1201):
        trial = [max(0, v + rng.gauss(0, s)) for v, s in zip(best, step)]
        off = error(trial)
        if off < least:
            best, least = trial, off
        if turn % 200 == 0:
            step = [s * 0.65 for s in step]
    return best, least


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
    return mean(gaps), gaps[len(gaps) * 95 // 100], max(longest), sum(g > 16.67 for g in gaps) / len(gaps), sum(g > 33 for g in longest)


def report(path):
    rows, rings, worst, reveals = [], [], 0, 0
    for block in blocks(path.read_text()):
        if any(block.get(k, (0,))[0] != 1 for k in ("switch", "reveal")):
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
    costs, k = (copy, blend, setup, base), 0
    for n, ring in enumerate(rings):
        rings[n] = []
        for last, now, draw, prep, gap, _, at in ring:
            rings[n].append({"from": last, "to": now, "at": at, "prep": prep, "rest": draw - serial(stripes[k], *costs)})
            k += 1
    gaps = sorted(f[4] for f in rows)
    print("  gaps from 60 px on    mean   p95   max  over 60 Hz  reveals over 33 ms")
    late, k = [], 0
    for ring in rings:
        late.append(max(f[4] for f in rows[k : k + len(ring)]))
        k += len(ring)
    found = mean(gaps), gaps[len(gaps) * 95 // 100], gaps[-1], sum(g > 16.67 for g in gaps) / len(gaps), sum(g > 33 for g in late)
    for name, r in (("measured", found), ("replayed as it was", replay(rings, serial, costs)), ("replayed, shared", replay(rings, shared, costs))):
        print(f"  {name:20} {r[0]:5.1f} {r[1]:5.1f} {r[2]:5.1f} {r[3]:11.0%} {r[4]:6}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("log", type=Path, nargs="+")
    for log in parser.parse_args().log:
        report(log)
