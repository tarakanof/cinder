import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from reveal_stats import frames, summary


def block(gaps, reveal=1):
    rows = "".join(f"gap_{i + 2:02d} 1 {g} {g}\n" for i, g in enumerate(gaps))
    return f"since reset: 1.1 s\nspan n avg us max us\nswitch 1 30000 30000\nreveal {reveal} 420000 420000\nwipe_px 2 100 150\n{rows}table cleared\n"


class RevealStats(unittest.TestCase):
    def test_intervals(self):
        out = "\n".join(summary(block([10000] * 18 + [20000]) + block([40000])))
        self.assertIn("2 reveals, 0 rejected", out)
        self.assertIn("n 20, mean 12.00, p95 20.00, max 40.00; 2 over 16.7, 1 over 20.0, 1 over 22.2, 1 over 25.0, 1 over 33.3", out)
        self.assertIn("wipe_px: mean 100.00, max 150.00 px", out)

    def test_frames(self):
        out = frames(block([10000, 20000]) + block([30000]) + block([90000], reveal=2))
        self.assertEqual([line.split() for line in out[1:]], [["2", "20.0", "/", "30.0"], ["3", "20.0", "/", "20.0"]])

    def test_mixed_block(self):
        self.assertEqual(summary(block([10000], reveal=2)), ["0 reveals, 1 rejected"])


if __name__ == "__main__":
    unittest.main()
