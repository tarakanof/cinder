#!/usr/bin/env python3
"""Summarise page reveals from concatenated `timing.py --reset` output, one reveal per reset.

    firmware/tools/reveal_stats.py LOG [LOG ...]

Each log should hold one kind of page change (entry, exit, other pages). A block counts when it has exactly one
switch and one reveal. The intervals are gap_02 to gap_30 and last_gap: LVGL refresh completions, not panel scanout.
"""

import argparse
from pathlib import Path
from statistics import mean

BUDGETS = ((60, 16667), (50, 20000), (45, 22222), (40, 25000), (30, 33300))
PARTS = ("gap", "prep", "draw")


def blocks(log):
    for block in log.split("since reset:")[1:]:
        rows = {}
        for line in block.split("table cleared")[0].splitlines():
            parts = line.split()
            if len(parts) == 4 and all(v.isdigit() for v in parts[1:]):
                rows[parts[0]] = tuple(map(int, parts[1:]))
        if rows:
            yield rows


def percentile(values, p):
    ordered = sorted(values)
    return ordered[max(0, -(-len(ordered) * p // 100) - 1)]


def summary(log):
    reveals, rejected = [], 0
    for rows in blocks(log):
        if any(rows.get(k, (0,))[0] != 1 for k in ("switch", "reveal")):
            rejected += 1
            continue
        reveals.append(rows)
    lines = [f"{len(reveals)} reveals, {rejected} rejected"]
    if not reveals:
        return lines
    gaps = [r[k][2] for r in reveals for k in r if (k.startswith("gap_") or k == "last_gap") and r[k][0] == 1]
    if gaps:
        late = ", ".join(f"{sum(g > us for g in gaps)} over {us / 1000:.1f}" for _, us in BUDGETS)
        lines.append(f"interval ms: n {len(gaps)}, mean {mean(gaps) / 1000:.2f}, p95 {percentile(gaps, 95) / 1000:.2f}, "
                     f"max {max(gaps) / 1000:.2f}; {late}")
    for key, scale, unit in (("switch", 1000, "ms"), ("iris_keep", 1000, "ms"), ("keep_paint", 1000, "ms"), ("first_draw", 1000, "ms"),
                             ("reveal_lag", 1000, "ms"), ("reveal", 1000, "ms"), ("wx_ready", 1000, "ms"),
                             ("wipe_prep", 1000, "ms"), ("wipe", 1000, "ms"), ("iris_new", 1000, "ms"), ("iris_new_px", 1, "px"),
                             ("iris_mix", 1000, "ms"), ("wipe_px", 1, "px"),
                             ("wipe_sends", 1, ""), ("wipe_last", 1000, "ms"), ("next_gap", 1000, "ms"), ("after_gap", 1000, "ms"),
                             ("after_prep", 1000, "ms"), ("after_draw", 1000, "ms"), ("rim_wait", 1000, "ms"), ("wx_late", 1000, "ms"),
                             ("arrive_frame", 1000, "ms"), ("arrive_gap", 1000, "ms"), ("arrive_busy", 1000, "ms"), ("arrive_prep", 1000, "ms"),
                             ("arrive_draw", 1000, "ms"), ("arrive_px", 1, "px")):
        seen = [r[key] for r in reveals if r.get(key, (0,))[0]]
        if seen:
            avg = sum(n * a for n, a, _ in seen) / sum(n for n, _, _ in seen)
            lines.append(f"{key}: mean {avg / scale:.2f}, max {max(m for _, _, m in seen) / scale:.2f} {unit}".rstrip())
    return lines


def frames(log):
    """Mean and worst of each numbered frame over the reveals: where in the reveal time goes."""
    reveals = [r for r in blocks(log) if all(r.get(k, (0,))[0] == 1 for k in ("switch", "reveal"))]
    lines = ["frame   " + "".join(f"{p + ' mean/max ms':>20}" for p in PARTS)]
    for i in range(1, 31):
        cells = []
        for part in PARTS:
            seen = [r[f"{part}_{i:02d}"][2] / 1000 for r in reveals if r.get(f"{part}_{i:02d}", (0,))[0]]
            cells.append(f"{mean(seen):.1f} / {max(seen):.1f}" if seen else "")
        if any(cells):
            lines.append(f"{i:5}   " + "".join(f"{c:>20}" for c in cells).rstrip())
    return lines


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("log", type=Path, nargs="+")
    parser.add_argument("--frames", action="store_true", help="also list every frame of the reveal")
    args = parser.parse_args()
    for path in args.log:
        print(path.name)
        text = path.read_text()
        print("\n".join("  " + line for line in summary(text) + (frames(text) if args.frames else [])))
