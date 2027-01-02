import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "host"))
import iris_time
from iris_time import corrected, exits, poses, priced, replay, serial, shared, verdict

FRAMES = 20


def exit_block(rim_ms, slow=None, extra=0, last=14, reveals=1, length=420, waits=1, drop=(), put=None):
    """20 frames of prep 4, draw 10, gap 16 ms; `slow` draws `extra` ms longer. `drop` loses rows, `put` replaces lines."""
    rows = [("switch", 1, 45), ("reveal", reveals, length), ("reveal_lag", 1, 0), ("last_gap", 1, last), ("rim_wait", waits, rim_ms),
            ("first_draw", 1, 7), ("wipe_gap", FRAMES, 16 + extra)]
    for i in range(1, FRAMES + 1):
        more = extra if i == slow else 0
        rows += [(f"gap_{i:02d}", 1, 16 + more), (f"prep_{i:02d}", 1, 4), (f"draw_{i:02d}", 1, 10 + more)]
    lines = {name: f"{name} {n} {round(ms * 1000)} {round(ms * 1000)}\n" for name, n, ms in rows if name not in drop}
    body = "".join((lines | (put or {})).values())
    return f"since reset: 4.2 s\nspan n avg us max us\n{body}table cleared\n"


ORDINARY = "".join(exit_block(140, length=length) for length in range(412, 428))
MISS = {"rim_ms": 255, "slow": 14, "extra": 18}


def late(text):
    return iris_time.late(exits(text))


def result(text):
    return verdict(exits(text))


class Late(unittest.TestCase):
    def test_ordinary_exits_list_nothing(self):
        self.assertEqual(late(ORDINARY), ["16 complete exits, 0 incomplete; 0 listed late poses, 0 late but not listed; 0 with a gap over 33.0 ms"])

    def test_late_pose_names_its_frame(self):
        out = late(ORDINARY + exit_block(255, slow=14, extra=18))
        self.assertEqual(out[0], "17 complete exits, 0 incomplete; 1 listed late poses, 0 late but not listed; 1 with a gap over 33.0 ms")
        self.assertEqual(len(out), 3)
        block, rim, frame, _, prep, draw, gap, over, *why = out[2].split()
        self.assertEqual((block, rim, frame, prep, draw, gap, over), ("17", "255.0", "14", "4.0", "28.0", "34.0", "+18.0"))
        self.assertEqual(" ".join(why), "late pose, heavy, slowest")

    def test_late_pose_is_listed_when_it_is_fast(self):
        out = late(ORDINARY + exit_block(273))
        self.assertIn("1 listed late poses, 0 late but not listed; 0 with a gap", out[0])
        self.assertTrue(any(line.split()[2] == "14" and "late pose" in line for line in out[2:]))

    def test_heavy_frame_without_a_late_pose(self):
        out = late(ORDINARY + exit_block(190, slow=9, extra=9))
        self.assertIn("0 listed late poses, 0 late but not listed; 0 with a gap", out[0])
        self.assertEqual([line.split()[2] for line in out[2:]], ["9"])
        self.assertTrue(out[2].endswith("+9.0  heavy"))

    def test_limits_are_exclusive(self):
        self.assertIn("0 listed late poses, 0 late but not listed; 0 with a gap", late(ORDINARY + exit_block(230, slow=5, extra=17))[0])

    def test_last_gap_counts(self):
        out = late(exit_block(140, last=34))
        self.assertIn("1 with a gap over 33.0 ms", out[0])
        self.assertIn("a gap of 34.00 ms outside the frames", out[-1])

    def test_rejected_block_is_shown_and_keeps_the_numbers(self):
        out = late(ORDINARY + exit_block(261, reveals=2) + exit_block(**MISS))
        self.assertIn("17 complete exits, 1 incomplete; 1 listed late poses, 1 late but not listed; 1 with", out[0])
        self.assertEqual(out[2].split()[:2], ["17", "261.0"])
        self.assertIn("incomplete: reveal 2 times; longest known gap 16.00 ms", out[2])
        self.assertEqual(out[3].split()[0], "18")

    def test_unrebuilt_exits_are_named(self):
        gone = {f"{part}_{i:02d}": f"{part}_{i:02d} 0 0 0\n" for part in ("prep", "draw") for i in range(13, 21)}
        out = late(exit_block(255, put=gone) + exit_block(140, put=gone))
        self.assertIn("2 complete exits, 0 incomplete; 0 listed late poses, 1 late but not listed; 0 with a gap", out[0])
        self.assertTrue(out[1].endswith("blocks 1, 2"))
        self.assertIn("late but not listed: frames not rebuilt", out[-1])
        self.assertTrue(poses(exits(exit_block(140, put=gone)))[1].endswith("block 1"))


class Broken(unittest.TestCase):
    """A slow exit whose reply is damaged stays visible, stays a miss and is no late pose."""

    def damaged(self, block, fault, gap="34.00"):
        text = ORDINARY + block
        seen = exits(text)
        self.assertEqual([e.number for e in seen if e.fault], [17])
        self.assertIn(fault, seen[-1].fault)
        out = late(text)
        self.assertIn("16 complete exits, 1 incomplete; 0 listed late poses", out[0])
        self.assertTrue(any(f"longest known gap {gap} ms" in line for line in out))
        self.assertTrue(result(text).startswith("33 ms missed: 1 "), result(text))

    def test_counts_of_switch_and_reveal(self):
        for reveals in (0, 2):
            self.damaged(exit_block(**MISS, reveals=reveals), f"reveal {reveals} times")
        self.damaged(exit_block(**MISS, put={"switch": "switch 2 45000 45000\n"}), "switch 2 times")

    def test_lost_slow_row(self):
        self.damaged(exit_block(**MISS, drop=["gap_14"]), "numbered gaps and wipe_gap disagree")

    def test_skipped_number(self):
        self.damaged(exit_block(**MISS, put={"gap_07": "gap_07 0 0 0\n"}), "numbered gaps and wipe_gap disagree")

    def test_lost_tail(self):
        self.damaged(exit_block(**MISS, drop=[f"gap_{i:02d}" for i in range(14, 21)]), "numbered gaps and wipe_gap disagree")

    def test_lost_gaps(self):
        self.damaged(exit_block(**MISS, drop=[f"gap_{i:02d}" for i in range(1, 21)]), "numbered gaps and wipe_gap disagree")

    def test_garbled_rows(self):
        self.damaged(exit_block(**MISS, put={"gap_14": "gap_14 1 34\n"}), "rows missing: 1")
        self.damaged(exit_block(**MISS, put={"gap_14": "gap_14 1 3400 3400\n"}), "disagree")
        self.damaged(exit_block(**MISS, put={"gap_14": "gap_14 1 3400 34000\n"}), "a single sample with two values")

    def test_lost_wipe_gap(self):
        self.damaged(exit_block(**MISS, drop=["wipe_gap"]), "numbered gaps and wipe_gap disagree")

    def test_lost_last_gap(self):
        self.damaged(exit_block(**MISS, drop=["last_gap"]), "last_gap 0 times")

    def test_lost_wait(self):
        self.damaged(exit_block(**MISS, drop=["rim_wait"]), "rows missing: 1")

    def test_lost_end_and_start(self):
        self.damaged(exit_block(**MISS).replace("table cleared\n", ""), "no end")
        self.damaged(exit_block(**MISS).replace("since reset: 4.2 s\n", ""), "no start")

    def test_two_replies_run_together(self):
        text = ORDINARY + exit_block(140).replace("table cleared\n", "") + exit_block(**MISS).replace("since reset: 4.2 s\n", "")
        self.assertEqual(exits(text)[-1].fault, "a row twice")
        self.assertTrue(result(text).startswith("33 ms missed"))

    def test_missing_reply_leaves_a_trace(self):
        text = ORDINARY + "since reset: no answer\n" + exit_block(140)
        self.assertEqual([(e.number, e.fault) for e in exits(text) if e.fault], [(17, "no end, no rows")])
        self.assertEqual(len(exits(text)), 18)


class Result(unittest.TestCase):
    FIVE = ORDINARY + exit_block(255) * 5

    def test_held(self):
        self.assertEqual(result(self.FIVE), "33 ms held in these 21 exits, 5 listed late poses among them")

    def test_incomplete_exit_prevents_held(self):
        for block in (exit_block(140, reveals=0), exit_block(140, drop=["gap_07"]), "since reset: no answer\n"):
            self.assertTrue(result(self.FIVE + block).startswith("inconclusive: no gap over 33.0 ms is known, but 1 of 22"))

    def test_nothing_measured(self):
        self.assertTrue(result("").startswith("inconclusive"))

    def test_miss_wins(self):
        self.assertEqual(result(self.FIVE + exit_block(140, reveals=0) + exit_block(140, slow=3, extra=18)), "33 ms missed: 1 with a gap over 33.0 ms")

    def test_only_listed_poses_count(self):
        four = ORDINARY + exit_block(255) * 4
        for fifth in (exit_block(255, waits=2), exit_block(600)):
            seen = exits(four + fifth)
            self.assertIn("4 listed late poses, 1 late but not listed", poses(seen)[0])
            self.assertIn("4 listed late poses, 1 late but not listed", iris_time.late(seen)[0])
            self.assertEqual(verdict(seen), "inconclusive for the late pose: no gap over 33.0 ms, but 4 listed late poses of 5")


class Swaps(unittest.TestCase):
    """The swap's frame is found by the clock, and exits with a new label stand apart."""

    def rows(self, text):
        lines = iris_time.swaps(exits(text))
        return lines[0], {line[2:18].strip(): line[18:].replace("|", " ").split() for line in lines[2:]}

    def test_label_and_no_label(self):
        label = {"host_label": "host_label 1 2200 2200\n"}
        none = {"host_label": "host_label 0 0 0\n"}
        head, rows = self.rows("".join(exit_block(190, slow=9, extra=6, put=label) + exit_block(190, slow=9, extra=3, put=none) for _ in range(4)))
        self.assertEqual(head, "8 outlines found in 8 complete exits, 0 incomplete left out")
        self.assertEqual((rows["with a label"][0], rows["without"][0]), ("4", "4"))
        self.assertEqual((rows["with a label"][5], rows["without"][5]), ("16.0", "13.0"))
        self.assertEqual(rows["with a label"][8:11], ["2.0", "20.0", "22.0"])
        self.assertEqual(rows["other frames"][0], "0")

    def test_other_frames_at_the_radius(self):
        _, rows = self.rows(exit_block(190, slow=9, extra=6) * 9 + exit_block(206))
        self.assertEqual(rows["without"][0], "10")
        self.assertEqual(rows["other frames"][:1] + rows["other frames"][5:6], ["1", "10.0"])

    def test_a_slower_frame_elsewhere_is_not_the_swap(self):
        _, rows = self.rows(exit_block(190, slow=15, extra=18))
        self.assertEqual(rows["without"][5], "10.0")

    def test_exits_without_one_swap_are_counted(self):
        head, rows = self.rows(exit_block(190) + exit_block(190, waits=2) + exit_block(600) + exit_block(190, reveals=0))
        self.assertEqual(head, "1 outlines found in 3 complete exits, 1 incomplete left out")
        self.assertEqual(rows["with a label"], ["0"])


class Poses(unittest.TestCase):
    def test_speed_does_not_show(self):
        def shown(extra):
            return poses(exits(ORDINARY + exit_block(255, slow=20, extra=extra, length=420 + extra) + exit_block(140, slow=9, extra=extra, reveals=0)))

        self.assertEqual(shown(0), shown(30))
        self.assertEqual(shown(30), ["17 complete exits, 1 incomplete; 1 listed late poses, 0 late but not listed", "  block 18 incomplete: reveal 0 times"])


class Corrected(unittest.TestCase):
    def test_model_error_stays_in_the_result(self):
        costs, last, steps = (50, 250, 300, 2000), 0, []
        for i, radius, *_, at in exits(ORDINARY)[0].found:
            if radius > last:
                steps.append((last, radius, i, at))
            last = radius
        cuts = iris_time.cut([s[:2] for s in steps])
        ring = [(a, b, serial(c, *costs), 4, 16, i, at) for (a, b, i, at), c in zip(steps, cuts)]
        was = replay([priced(ring, cuts, costs)], serial, costs)[2]
        now = replay([priced(ring, cuts, costs)], shared, costs)[2]
        k = max(range(len(ring)), key=lambda n: ring[n][2])
        ring[k] = (*ring[k][:4], was + 2, *ring[k][5:])
        frame, gap, whole, alone = corrected(ring, cuts, [costs])
        self.assertEqual((frame, gap), (ring[k][5], was + 2))
        self.assertLess(now, was)
        self.assertAlmostEqual(whole[0], now + 2)
        self.assertAlmostEqual(alone[0], was + 2 - serial(cuts[k], *costs) + shared(cuts[k], *costs))


if __name__ == "__main__":
    unittest.main()
