"""Check weather-to-bot refresh intervals in concatenated timing.py --reset output."""

import argparse
from pathlib import Path
from statistics import mean


def returns(log):
    samples = []
    rejected = 0
    for block in log.split("since reset:")[1:]:
        rows = {}
        complete = False
        duplicate = False
        for line in block.splitlines():
            if line.startswith("since "):
                break
            if line == "table cleared":
                complete = True
                break
            parts = line.split()
            if len(parts) == 4 and all(v.isdigit() for v in parts[1:]):
                if parts[0] in rows:
                    duplicate = True
                    continue
                rows[parts[0]] = tuple(map(int, parts[1:]))
        if not any(rows.get(key, (0,))[0] for key in ("wx_hide", "bot_setup")):
            continue
        required = ("wx_hide", "bot_setup", "switch", "wipe_last", "next_gap", "after_gap")
        if (not complete or duplicate or any(rows.get(key, (0,))[0] != 1 for key in required)
                or any(rows[key][2] <= 0 for key in ("next_gap", "after_gap"))):
            rejected += 1
            continue
        samples.append((rows["next_gap"][2], rows["after_gap"][2]))
    return samples, rejected


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--min-returns", type=int, default=30)
    parser.add_argument("--min-first-pct", type=int, default=75)
    parser.add_argument("--min-both-pct", type=int, default=40)
    args = parser.parse_args()
    if args.min_returns < 1 or not all(0 <= p <= 100 for p in (args.min_first_pct, args.min_both_pct)):
        parser.error("require a positive sample count and percentages in 0..100")
    samples, rejected = returns(args.log.read_text())
    n = len(samples)
    print(f"{n} isolated returns, {rejected} rejected")
    if n < args.min_returns:
        parser.error(f"need at least {args.min_returns} isolated returns")
    counts = []
    for label, gaps in zip(("first", "second"), zip(*samples)):
        counts.append(sum(us * 60 <= 1_000_000 for us in gaps))
        print(f"{label}: {counts[-1]}/{n} on time, mean {mean(gaps)/1000:.2f} ms, max {max(gaps)/1000:.2f} ms")
    both = sum(max(pair) * 60 <= 1_000_000 for pair in samples)
    print(f"both on time: {both}/{n}")
    if counts[0] * 100 < n * args.min_first_pct or both * 100 < n * args.min_both_pct:
        raise SystemExit("below the requested on-time percentage")


if __name__ == "__main__":
    main()
