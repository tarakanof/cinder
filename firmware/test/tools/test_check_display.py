import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

CHECK = Path(__file__).resolve().parents[2] / "tools" / "check_display.py"


def sample(first=16666, second=16666):
    return f"""since reset: 1.1 s
span                 n    avg us    max us
switch 1 11000 11000
bot_setup 1 3500 3500
wx_hide 1 300 300
wipe_last 1 2400 2400
next_gap 1 {first} {first}
after_gap 1 {second} {second}
table cleared
"""


class DisplayCheck(unittest.TestCase):
    def check_log(self, log, *args):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "timings"
            path.write_text(log)
            return subprocess.run([sys.executable, str(CHECK), str(path), *args], capture_output=True, text=True)

    def test_frame_deadline(self):
        result = self.check_log(sample() * 29 + sample(16667))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("first: 29/30", result.stdout)
        self.assertIn("second: 30/30", result.stdout)

    def test_mixed_and_incomplete_returns(self):
        weather = "since reset: 1.1 s\nwx_bake 1 320000 320000\ntable cleared\n"
        mixed = sample().replace("next_gap 1", "next_gap 2")
        incomplete = sample().split("after_gap")[0]
        result = self.check_log((weather + sample()) * 29 + mixed + incomplete)
        self.assertEqual(result.returncode, 2)
        self.assertIn("29 isolated returns, 2 rejected", result.stdout)

    def test_extra_read_cannot_replace_a_reset_sample(self):
        extra = sample().replace("since reset:", "since boot or the last reset:").replace("table cleared", "")
        result = self.check_log((sample(22000) + extra) * 30)
        self.assertEqual(result.returncode, 1)
        self.assertIn("first: 0/30", result.stdout)

    def test_duplicate_span_cannot_hide_a_mixed_window(self):
        mixed = sample().replace("next_gap 1", "next_gap 2 15000 25000\nnext_gap 1")
        result = self.check_log(sample() * 29 + mixed)
        self.assertEqual(result.returncode, 2)
        self.assertIn("29 isolated returns, 1 rejected", result.stdout)

    def test_moving_delay_to_second_frame_fails(self):
        result = self.check_log(sample(11000, 23000) * 30)
        self.assertEqual(result.returncode, 1)
        self.assertIn("both on time: 0/30", result.stdout)

    def test_first_frame_regression_fails_even_when_both_threshold_met(self):
        result = self.check_log(sample() * 20 + sample(20000) * 10)
        self.assertEqual(result.returncode, 1)
        self.assertIn("both on time: 20/30", result.stdout)
