#!/usr/bin/env python3
"""Where the time of an iris frame goes on the knob, from saved `timing.py --reset` logs.

    firmware/test/host/iris_time.py [--late | --poses | --bands | --swaps] LOG [LOG ...]

Rebuilds the clock of each reveal, so every numbered frame gets its radius, cuts the ring with the real iris.c
and fits a model of the two cores and the wire to draw_NN. It then prices the same frames for a pipeline in which
stripes share the draw buffers and their bytes are swapped while they are mixed. Logs of departures to Weather fit
best: that page does nothing else during a reveal. The model leaves out what a page draws, so on returns it puts that
into its base. It ranks pipelines; it does not replace a knob run. The first pipeline is that of fcdb66c, so fit logs
of that build or older ones only.

--late fits nothing and takes logs of any build. For each log it counts the exits, those with a gap over 33 ms and the late
poses (rim_wait over 230 ms), and lists, with block, radius, prep, draw and gap: the slowest frame of each exit with a gap
over 30 ms, the frame that shows a late pose, and each frame that draws at least 6 ms longer than the median of other exits'
frames within 8 px of radius. The last line is the result over all logs given.

--poses counts the complete exits and the listed late poses as --late does, and shows no time: use it to decide on more exits.

--bands fits nothing either. For each log it gives the frames of the complete exits by radius: how many, in how many exits, their
mean radius, prep, draw (mean, median, p95, largest) and prep + draw. Every frame counts once. Compare two builds in the same band,
not by frame number: a faster build draws more frames. An exit that is incomplete or not rebuilt is left out and counted.

--swaps fits nothing either and is for Classic. It finds the frame in which the new outline shows, from rim_wait and the rebuilt
clock and never from how slow the frame is, and gives its prep, draw, idle and gap, apart for exits that drew a new label
(host_label) and those that did not: a label costs time, so compare only like with like. Idle is the gap less prep and draw: the
wait for the 16 ms frame timer after a short frame, plus about 0.15 ms before the refresh. Beside them stand the other frames of
the same exits within 8 px of the median radius of the swaps. Exits without exactly one outline, or with no frame at that time, are counted.

An exit is complete when its reply has a start, an end and every row its log usually has, one switch, one reveal, one
last_gap, and numbered gaps that agree with wipe_gap in number and maximum. Any other reply is incomplete. It is named with
its longest known gap, which counts as a miss over 33 ms, and it keeps the result from being "held". A late pose is listed
when its exit is complete, had one rim_wait and could be rebuilt with a frame at that time. Nothing else counts as one.
"""

import argparse
import os
import random
import subprocess
import sys
import tempfile
from pathlib import Path
from statistics import mean, median
from typing import NamedTuple

HERE = Path(__file__).resolve().parent
FIRMWARE = HERE.parents[1]
WIRE_NS, SWAP_NS, SWAP_MIXING_NS = 50, 13, 13
BUFFER_PX = 472 * 60
LATE_POSE_MS, LIMIT_MS, LISTED_MS, HEAVY_MS, POSES = 230, 33, 30, 6, 5
BANDS = ((0, 59), (60, 119), (120, 189), (190, 214), (215, 229), (230, 245), (246, 262), (263, 275))
NEAR_PX, NEAR_MIN, SWAP_AFTER_MS, SWAP_OFF_MS = 8, 5, 23, 4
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
    if any(ms(k) is None for k in ("switch", "reveal", "first_draw", "last_gap")) or not seen or any(ms(f"gap_{i:02d}") is None or ms(f"prep_{i:02d}") is None for i in seen):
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


class Exit(NamedTuple):
    """One reply in a log. `fault` says why it is incomplete; `pose` is the frame that shows a listed late pose. Times in ms."""
    number: int
    fault: str
    found: list
    worst: float
    waits: int
    wait: float
    pose: tuple | None
    swap: tuple | None
    labels: int

    @property
    def unlisted(self):
        return self.wait > LATE_POSE_MS and not self.pose


def replies(text):
    """[rows, faults] of everything that looks like a reply of timing.py --reset, broken ones included."""
    out, ended = [], True
    for line in text.splitlines():
        name, *values = line.split() or [""]
        if "since reset:" in line:
            out.append([{}, ["no end"]])
            ended = False
        elif "table cleared" in line:
            if ended:
                out.append([{}, ["no start"]])
            else:
                out[-1][1].remove("no end")
            ended = True
        elif len(values) == 3 and all(v.isdigit() for v in values):
            if ended:
                out.append([{}, ["no start", "no end"]])
                ended = False
            rows, faults = out[-1]
            row = tuple(map(int, values))
            if name in rows:
                row = max(row, rows[name], key=lambda r: r[2])
                if "a row twice" not in faults:
                    faults.append("a row twice")
            rows[name] = row
    return out


def row_faults(rows, usual):
    if not rows:
        return ["no rows"]
    out = [f"{k} {rows.get(k, (0,))[0]} times" for k in ("switch", "reveal", "last_gap") if rows.get(k, (0,))[0] != 1]
    gaps = {i: rows[f"gap_{i:02d}"] for i in range(1, 31) if rows.get(f"gap_{i:02d}", (0,))[0]}
    count, _, worst = rows.get("wipe_gap", (0, 0, 0))
    if not gaps or list(gaps) != list(range(1, count + 1)) or any(g[0] != 1 for g in gaps.values()) or max(g[2] for g in gaps.values()) != worst:
        out.append("numbered gaps and wipe_gap disagree")
    if usual - rows.keys():
        out.append(f"rows missing: {len(usual - rows.keys())}")
    if any(n == 1 and avg != most for n, avg, most in rows.values()):
        out.append("a single sample with two values")
    return out


def exits(text):
    read = replies(text)
    names = [k for rows, _ in read for k in rows]
    usual = {k for k in set(names) if 2 * names.count(k) >= sum(bool(rows) for rows, _ in read)}
    out = []
    for number, (rows, faults) in enumerate(read, 1):
        fault = ", ".join(faults + row_faults(rows, usual))
        found = [] if fault else frames(rows)
        worst = max((v[2] / 1000 for k, v in rows.items() if v[0] and (k.startswith("gap_") or k in ("last_gap", "wipe_gap"))), default=0)
        waits, _, wait = rows.get("rim_wait", (0, 0, 0))
        wait, swap = wait / 1000, None
        if found and waits == 1:
            near = min(found, key=lambda f: abs(f[5] - wait - SWAP_AFTER_MS))
            swap = near if abs(near[5] - wait - SWAP_AFTER_MS) <= SWAP_OFF_MS else None
        pose = swap if wait > LATE_POSE_MS else None
        out.append(Exit(number, fault, found, worst, waits, wait, pose, swap, rows.get("host_label", (0, 0, 0))[0]))
    return out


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


def blocks_of(some):
    return f"block{'s' if len(some) > 1 else ''} {', '.join(str(e.number) for e in some)}"


def counts(seen):
    whole = [e for e in seen if not e.fault]
    return (f"{len(whole)} complete exits, {len(seen) - len(whole)} incomplete; {sum(bool(e.pose) for e in seen)} listed late poses, "
            f"{sum(e.unlisted for e in seen)} late but not listed")


def not_rebuilt(seen):
    some = [e for e in seen if not e.fault and not e.found]
    return [f"  frames not rebuilt, so no radius, late pose or heavy frame: {blocks_of(some)}"] if some else []


def poses(seen):
    return [counts(seen)] + [f"  block {e.number} incomplete: {e.fault}" for e in seen if e.fault] + not_rebuilt(seen)


def late(seen):
    drawn = [(e.number, f) for e in seen for f in e.found]

    def over(n, f):
        near = [g[3] for m, g in drawn if m != n and abs(g[1] - f[1]) <= NEAR_PX]
        return f[3] - median(near) if len(near) >= NEAR_MIN else None

    rows = []
    for e in seen:
        why = {}
        if e.pose:
            why.setdefault(e.pose, []).append("late pose")
        for f in e.found:
            if (over(e.number, f) or 0) >= HEAVY_MS:
                why.setdefault(f, []).append("heavy")
        slowest = max(e.found, key=lambda f: f[4], default=None)
        if slowest and (e.wait > LATE_POSE_MS or e.worst > LISTED_MS):
            why.setdefault(slowest, []).append("slowest")
        for f in sorted(why):
            extra = over(e.number, f)
            rows.append(f"  {e.number:5} {e.wait:8.1f} {f[0]:5} {f[1]:6} {f[2]:5.1f} {f[3]:5.1f} {f[4]:5.1f} {'?' if extra is None else f'{extra:+.1f}':>6}  {', '.join(why[f])}")
        lead = f"  {e.number:5} {e.wait:8.1f}     ?  "
        if e.fault:
            rows.append(f"{lead}incomplete: {e.fault}; longest known gap {e.worst:.2f} ms")
        elif e.worst > LISTED_MS and (not slowest or e.worst > slowest[4]):
            rows.append(f"{lead}a gap of {e.worst:.2f} ms outside the frames rebuilt here")
        if e.unlisted and not e.fault:
            rows.append(f"{lead}late but not listed: " + (f"{e.waits} mood changes" if e.waits > 1 else
                                                          "its frame is not known" if e.found else "frames not rebuilt"))
    lines = [f"{counts(seen)}; {sum(e.worst > LIMIT_MS for e in seen)} with a gap over {LIMIT_MS}.0 ms"] + not_rebuilt(seen)
    if rows:
        lines += ["  block rim_wait frame radius  prep  draw   gap   over  why"] + rows
    return lines


def bands(seen):
    bad, lost = sum(bool(e.fault) for e in seen), sum(not e.fault and not e.found for e in seen)
    lines = [f"{len(seen) - bad - lost} exits used, {bad} incomplete and {lost} not rebuilt left out", "  radius    frames exits  mean |  prep |  draw median   p95   max | prep + draw"]
    for low, high in BANDS:
        hit = [(e.number, f) for e in seen if not e.fault for f in e.found if low <= f[1] <= high]
        if not hit:
            continue
        draw = sorted(f[3] for _, f in hit)
        lines.append(f"  {low:3}-{high:3} {len(hit):8} {len({n for n, _ in hit}):5} {mean(f[1] for _, f in hit):5.1f} | {mean(f[2] for _, f in hit):5.2f} |"
                     f" {mean(draw):5.2f} {median(draw):6.2f} {draw[len(draw) * 95 // 100]:5.2f} {draw[-1]:5.2f} | {mean(f[2] + f[3] for _, f in hit):11.2f}")
    return lines


def swaps(seen):
    whole = [e for e in seen if not e.fault]
    shown = [e for e in whole if e.swap]
    lines = [f"{len(shown)} outlines found in {len(whole)} complete exits, {len(seen) - len(whole)} incomplete left out",
             "                     n radius |  prep   p95   max |  draw   p95   max |  idle | prep + draw |   gap   p95   max  over 30  over 33"]

    def row(name, hit):
        if not hit:
            return f"  {name:16} {0:4}"
        def three(values):
            values = sorted(values)
            return f"{mean(values):5.1f} {values[len(values) * 95 // 100]:5.1f} {values[-1]:5.1f}"
        gaps = [f[4] for f in hit]
        return (f"  {name:16} {len(hit):4} {mean(f[1] for f in hit):6.0f} | {three(f[2] for f in hit)} | {three(f[3] for f in hit)} | {mean(f[4] - f[2] - f[3] for f in hit):5.1f} |"
                f" {mean(f[2] + f[3] for f in hit):11.1f} | {three(gaps)} {sum(g > LISTED_MS for g in gaps):8} {sum(g > LIMIT_MS for g in gaps):8}")

    middle = median(e.swap[1] for e in shown) if shown else 0
    near = [f for e in shown for f in e.found if f is not e.swap and abs(f[1] - middle) <= NEAR_PX]
    return lines + [row("with a label", [e.swap for e in shown if e.labels]), row("without", [e.swap for e in shown if not e.labels]), row("other frames", near)]


def verdict(seen):
    slow, broken, listed = sum(e.worst > LIMIT_MS for e in seen), sum(bool(e.fault) for e in seen), sum(bool(e.pose) for e in seen)
    if slow:
        return f"{LIMIT_MS} ms missed: {slow} with a gap over {LIMIT_MS}.0 ms"
    if broken or not seen:
        return f"inconclusive: no gap over {LIMIT_MS}.0 ms is known, but {broken} of {len(seen)} exits are incomplete"
    if listed < POSES:
        return f"inconclusive for the late pose: no gap over {LIMIT_MS}.0 ms, but {listed} listed late poses of {POSES}"
    return f"{LIMIT_MS} ms held in these {len(seen)} exits, {listed} listed late poses among them"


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
    rows, rings, numbers, skipped, worst, reveals = [], [], [], [], 0, 0
    for e in exits(path.read_text()):
        last, ring = 0, []
        for i, r, prep, draw, gap, at in e.found:
            if r > last:
                ring.append((last, r, draw, prep, gap, i, at))
            last = r
        if not ring:
            skipped.append(e)
            continue
        reveals += 1
        span = [min(b, 236) ** 2 - max(a - 42, 0) ** 2 for a, b, *_ in ring]
        worst += max(ring, key=lambda f: f[4])[5] == ring[span.index(max(span))][5]
        ring = [f for f in ring if f[1] >= 60]
        rows += ring
        rings.append(ring)
        numbers.append(e.number)
    print(f"{path}: {reveals} reveals, the longest gap is in the widest ring's frame in {worst}")
    if skipped:
        print(f"  left out, incomplete or not rebuilt: {blocks_of(skipped)}")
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
    only = parser.add_mutually_exclusive_group()
    only.add_argument("--late", action="store_true", help="only count and list late poses and slow or heavy frames, with the result")
    only.add_argument("--poses", action="store_true", help="only count complete exits and late poses, without any time")
    only.add_argument("--bands", action="store_true", help="only give prep and draw by radius")
    only.add_argument("--swaps", action="store_true", help="only give the cost of the frame that shows Classic's new outline")
    args = parser.parse_args()
    every = []
    for log in args.log:
        if not (args.late or args.poses or args.bands or args.swaps):
            report(log)
            continue
        seen = exits(log.read_text())
        every += seen
        print(f"{log}: " + "\n".join(late(seen) if args.late else bands(seen) if args.bands else swaps(seen) if args.swaps else poses(seen)))
    if args.late:
        print(f"Result: {verdict(every)}")
    elif args.poses:
        print(f"All: {counts(every)}")
