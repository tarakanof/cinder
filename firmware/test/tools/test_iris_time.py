import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "host"))
import iris_time
from iris_time import corrected, frames, late, priced, replay, serial, shared
from reveal_stats import blocks

FRAMES = 20


def exit_block(rim_ms, slow=None, extra=0, last=14, reveals=1, length=420):
    """20 frames of prep 4, draw 10, gap 16 ms; `slow` draws `extra` ms longer."""
    rows = [("switch", 1, 45), ("reveal", reveals, length), ("reveal_lag", 1, 0), ("last_gap", 1, last), ("rim_wait", 1, rim_ms)]
    for i in range(1, FRAMES + 1):
        more = extra if i == slow else 0
        rows += [(f"gap_{i:02d}", 1, 16 + more), (f"prep_{i:02d}", 1, 4), (f"draw_{i:02d}", 1, 10 + more)]
    body = "".join(f"{name} {n} {round(ms * 1000)} {round(ms * 1000)}\n" for name, n, ms in rows)
    return f"since reset: 4.2 s\nspan n avg us max us\n{body}table cleared\n"


ORDINARY = "".join(exit_block(140, length=length) for length in range(412, 428))


class Late(unittest.TestCase):
    def test_ordinary_exits_list_nothing(self):
        self.assertEqual(late(ORDINARY), ["16 exits, 0 with rim_wait over 230 ms, 0 with a gap over 33.0 ms"])

    def test_late_pose_names_its_frame(self):
        out = late(ORDINARY + exit_block(255, slow=14, extra=18))
        self.assertEqual(out[0], "17 exits, 1 with rim_wait over 230 ms, 1 with a gap over 33.0 ms")
        self.assertEqual(len(out), 3)
        block, rim, frame, _, prep, draw, gap, over, *why = out[2].split()
        self.assertEqual((block, rim, frame, prep, draw, gap, over), ("17", "255.0", "14", "4.0", "28.0", "34.0", "+18.0"))
        self.assertEqual(" ".join(why), "late pose, heavy, slowest")

    def test_late_pose_is_listed_when_it_is_fast(self):
        out = late(ORDINARY + exit_block(273))
        self.assertIn("1 with rim_wait over 230 ms, 0 with a gap", out[0])
        self.assertTrue(any(line.split()[2] == "14" and "late pose" in line for line in out[2:]))

    def test_heavy_frame_without_a_late_pose(self):
        out = late(ORDINARY + exit_block(190, slow=9, extra=9))
        self.assertIn("0 with rim_wait over 230 ms, 0 with a gap", out[0])
        self.assertEqual([line.split()[2] for line in out[2:]], ["9"])
        self.assertTrue(out[2].endswith("+9.0  heavy"))

    def test_limits_are_exclusive(self):
        self.assertIn("0 with rim_wait over 230 ms, 0 with a gap", late(ORDINARY + exit_block(230, slow=5, extra=17))[0])

    def test_last_gap_counts(self):
        out = late(exit_block(140, last=34))
        self.assertIn("1 with a gap over 33.0 ms", out[0])
        self.assertIn("a gap of 34.0 ms outside the frames", out[-1])

    def test_rejected_block_keeps_the_numbers(self):
        out = late(ORDINARY + exit_block(261, reveals=2) + exit_block(255, slow=14, extra=18))
        self.assertIn("17 exits, 1 with", out[0])
        self.assertEqual(out[2].split()[0], "18")


class Corrected(unittest.TestCase):
    def test_model_error_stays_in_the_result(self):
        costs, last, steps = (50, 250, 300, 2000), 0, []
        for i, radius, *_, at in frames(next(blocks(ORDINARY))):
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
