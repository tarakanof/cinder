#!/usr/bin/env python3
"""Read the knob's display and music-face timings over USB (CINDER1 {"op":"timing"}, cinder#297).

    firmware/tools/timing.py [--port /dev/cu.usbmodem1101] [--reset]

Prints one row per span: calls, average and maximum microseconds since boot or the last reset.
--reset clears the table after the read (the reply still holds the values read). Spans nest:
`update` holds the now-playing spans on the LVGL task, `label` holds `v15_render` and `arc_text`;
`cover_fetch` and `cover_decode` run on the ember task and `rim` on the rim task.

wx_bake times artwork preparation on the weather worker, including yields. wx_ready runs
from opening the weather page until its first paint is queued, before LVGL refresh.

On a bot opening, bot_setup starts at the frame timestamp and ends before pose rendering.
bot_pose includes the visible part of the pose update and bot_tick covers the view tick
(including the glint). first_draw covers just the LVGL refresh inside switch, on any page.

For a stepped page change, pre_nav runs to page_go, nav covers the page switch and
indicator dots, and fx covers the wipe step. wx_hide, wx_detach and wx_free measure
weather cleanup and may overlap nav. On opening ticks, poll covers input and weather
state, dispatch includes the print jump, moments covers mood and moments, and
pose_calc covers chase, rim and pose calculation. bot_bind runs from entry into the
bot page callback to the pose update. These are parts of bot_setup on a bot return.

For intermediate wipe frames, wipe_prep runs from the frame timestamp through the page
tick. wipe_wait runs from that point to LVGL refresh start. Background worker time can
overlap both intervals. wipe_one and wipe_multi group refreshes by flush count.
wipe_io sums time in the flush and wait callbacks. wipe_cpu is the rest of the elapsed
refresh time, including possible preemption. DMA may continue after a callback returns.
wipe_gap measures time between consecutive intermediate refresh completions, excluding
the initial artwork wait and final strip.

During active wipes after the opening, mid_start covers the work before the page tick.
mid_poll, mid_input, mid_moments and mid_calc follow the same boundaries as poll,
dispatch, moments and pose_calc. mid_bind, mid_pose, mid_tick and mid_fx cover bot
state binding, pose rendering, view tick and overlay effects. host_label times a label
redraw in any phase, label_ahead the letters of a label drawn before its mood shows. Stage maxima may come from different frames within a wipe.

Numbered rows track the first 24 intermediate refreshes (gap_NN 30) in display order. frame_NN
measures the interval between frame starts, prep_NN the page work, draw_NN the
refresh duration and gap_NN the interval between intermediate completions. gap_01
has no predecessor. Reset before and after one switch to correlate these values.

The display spans use LVGL refresh-ready as their endpoint. Large and full count refreshes
with at least 140,000 and 200,000 invalidated pixels respectively. Switch starts at the
page-change frame timestamp and ends at the first redraw. Wipe covers subsequent refreshes
while the wipe is active. wipe_last measures the first pixel refresh after the wipe
ends. last_prep and last_wait split the time from the final frame timestamp to
refresh start. last_io sums flush and wait callbacks. last_pose and last_plain group
final refresh durations by whether a pose update was requested. last_one and last_multi
group them by flush count. last_gap measures from the prior intermediate completion.
next_draw times the next pixel refresh and next_gap measures its completion interval
from the final strip. next_idle runs from final completion to the frame callback
that prepared the next pixel refresh, including any intervening callbacks.
next_prep and next_wait cover preparation and the wait for refresh start.
next_pose and next_plain group draw durations by pose update. next_empty
records elapsed time to a prepared refresh completing without pixels.
after_gap measures the interval to the second pixel refresh after the wipe. after_idle and
after_prep split it like next_idle and next_prep, and after_draw is that refresh, a sweep included.
A quiet page can leave long idle intervals here.
reveal runs from the page-change frame through that same refresh, including any
wait for artwork. Use isolated switches, since interruptions can cancel or replace a
wipe. These timings exclude physical scanout.

The iris reveal uses the same spans, counting refreshes that sent pixels; its gap_NN rows go
to 30. iris_keep times keeping the old page, inside switch. keep_paint is the part of it that painted the weather page
without LVGL; no such row: LVGL drew the page. switch runs from the start of the turn's frame to the first refresh that sends
pixels. The refresh before that one only prepares the new page and has no row of its own. reveal_lag is how long after the
turn the motion's clock starts: 0 up to a first frame of 60 ms, longer with a wait for artwork. iris_new covers LVGL drawing the new
page in memory and iris_mix the first core's share of mixing one draw buffer of stripes, with their byte swap and the painting
of Classic or Comet, without handing them to the panel. Builds up to fcdb66c swapped the bytes in the flush callback, so there
the swap counts in wipe_io and last_io, now in wipe_cpu, and Comet was painted in prep_NN, now in draw_NN. Across that change
compare gap_NN, or prep_NN and draw_NN added up, not iris_mix, wipe_io or wipe_cpu. wipe_px, wipe_sends and iris_new_px are not times:
pixels sent, transfers and pixels drawn per refresh. reveal_stats.py summarises a log of single
reveals.

face_step is one step of Sol or Comet with its text, face_draw one area drawn, and face_px the pixels
a step marked (not a time). Classic and Comet in a reveal: face_late is the time both cores together spent
painting them during a refresh, inside draw_NN, and face_draw holds only what LVGL draws; face_px counts the pixels.
wx_late is how long an opening weather page kept its face although the data already asked for another one or
another ring (count: how often). An ordinary return counts none; with one, a second wx_bake follows the arrival.
arrive_* cover the weather page's arrival after the reveal: arrive_frame from one frame's start to the next,
arrive_busy from the start of a frame that shows something to the panel, arrive_prep and arrive_draw its parts,
arrive_px its pixels (not a time), arrive_gap between two refreshes, rests with nothing to move included.
sweep times the areas Classic and the weather page send themselves after a refresh, inside its duration. rim_wait runs from a new
mood's outline being asked for to the frame that shows it, a held blink included.

The port is opened with raw termios and DTR/RTS left alone, so opening it does not reset
the knob. A CINDER1 message lowers the knob's log level to WARN for 30 s.
"""
import argparse
import json
import os
import select
import sys
import termios
import time


def open_port(port):
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    a = termios.tcgetattr(fd)
    a[0] &= ~(termios.IGNBRK | termios.BRKINT | termios.PARMRK | termios.ISTRIP | termios.INLCR |
              termios.IGNCR | termios.ICRNL | termios.IXON)
    a[1] &= ~termios.OPOST
    a[2] &= ~(termios.CSIZE | termios.PARENB | termios.HUPCL | termios.CRTSCTS)
    a[2] |= termios.CS8 | termios.CLOCAL | termios.CREAD
    a[3] &= ~(termios.ECHO | termios.ECHONL | termios.ICANON | termios.ISIG | termios.IEXTEN)
    termios.tcsetattr(fd, termios.TCSANOW, a)
    return fd


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/cu.usbmodem1101")
    ap.add_argument("--reset", action="store_true", help="clear the table after reading it")
    ap.add_argument("--timeout", type=float, default=5)
    args = ap.parse_args()

    req = {"id": 7002, "op": "timing"}
    if args.reset:
        req["reset"] = True
    fd = open_port(args.port)
    os.write(fd, b"CINDER1 " + json.dumps(req, separators=(",", ":")).encode() + b"\n")
    buf, msg, t0 = b"", None, time.monotonic()
    while msg is None and time.monotonic() - t0 < args.timeout:
        r, _, _ = select.select([fd], [], [], 0.5)
        if not r:
            continue
        try:
            buf += os.read(fd, 65536)
        except BlockingIOError:
            continue
        while b"\n" in buf and msg is None:
            line, buf = buf.split(b"\n", 1)
            if not line.startswith(b"CINDER1 "):
                continue
            try:
                m = json.loads(line[8:])
            except ValueError:
                continue
            if m.get("id") == 7002:
                msg = m
    os.close(fd)
    if msg is None:
        sys.exit("no answer from the knob")
    if msg.get("error"):
        sys.exit(f"knob: {msg['error']}")
    print(f"since {'reset' if args.reset else 'boot or the last reset'}: {msg['since_ms'] / 1000:.1f} s")
    print(f"{'span':<14}{'n':>8}{'avg us':>10}{'max us':>10}")
    for name, s in msg["spans"].items():
        print(f"{name:<14}{s['n']:>8}{s['avg_us']:>10}{s['max_us']:>10}")
    if args.reset:
        print("table cleared")


if __name__ == "__main__":
    main()
