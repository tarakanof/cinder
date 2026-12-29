#!/usr/bin/env python3
"""compare.py SHOTS OUT.png: reference.html above the renderer's bare-*.png above their difference x4, and the numbers.

Needs Chrome or Chromium (CHROME, default the macOS app)."""
import base64
import json
import os
import pathlib
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

REFERENCE = pathlib.Path(__file__).resolve().parents[4] / "docs/bot-comet/reference.html"
CHROME = os.environ.get("CHROME", "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome")
FACES = {"idle": 0, "working": 1, "waiting": 2, "done": 3, "error": 4, "sleepy": 5, "alert": 6}
PAGE = """<body style="margin:0;background:#000;color:#fff;font:15px monospace"><pre id=o style="margin:8px;height:140px"></pre><div id=d
style="display:grid;grid-template-columns:repeat(7,300px)"></div><script>
const faces = %s
onload = async () => {
  const load = async src => { const i = new Image; i.src = src; await i.decode(); return i }
  const face = i => { const c = document.createElement('canvas'); c.width = c.height = 466; c.style.width = '300px'
    const x = c.getContext('2d'); if (i) x.drawImage(i, 0, 0, 466, 466, 0, 0, 466, 466); return c }
  const rows = [[], [], []]
  let text = ''
  for (const [name, ref, own] of faces) {
    const a = face(await load(ref)), b = face(await load(own)), c = face()
    const [p, q] = [a, b].map(f => f.getContext('2d').getImageData(0, 0, 466, 466).data)
    const out = c.getContext('2d').createImageData(466, 466)
    let sum = 0, n = 0, over = 0
    for (let i = 0; i < p.length; i += 4) {
      const x = i / 4 %% 466 - 232.5, y = Math.floor(i / 4 / 466) - 232.5
      let top = 0
      out.data[i + 3] = 255
      if (x * x + y * y >= 232 * 232) continue
      for (let j = 0; j < 3; j++) { const d = Math.abs(p[i + j] - q[i + j]); sum += d; top = Math.max(top, d); out.data[i + j] = d * 4 }
      n++; over += top > 32
    }
    c.getContext('2d').putImageData(out, 0, 0)
    rows[0].push(a); rows[1].push(b); rows[2].push(c)
    text += `${name.padEnd(8)} mean difference ${(sum / n / 3).toFixed(2)} of 255, over 32: ${over} of ${n} px\\n`
  }
  document.getElementById('d').append(...rows.flat())
  document.getElementById('o').textContent = text
}</script>"""


def chrome(profile, *args):
    subprocess.run([CHROME, "--headless=new", f"--user-data-dir={profile}", "--no-first-run", "--hide-scrollbars",
                    "--force-color-profile=srgb", "--force-device-scale-factor=1", "--virtual-time-budget=5000", *args],
                   check=False, capture_output=True, timeout=60)


def uri(path):
    return "data:image/png;base64," + base64.b64encode(path.read_bytes()).decode()


def main():
    shots, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]).resolve()
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
        tmp = pathlib.Path(tmp)

        def reference(item):
            name, state = item
            chrome(tmp / f"profile-{name}", "--window-size=600,466", f"--screenshot={tmp / name}.png",
                   f"{REFERENCE.as_uri()}?state={state}&ms=900&text=0")
        with ThreadPoolExecutor(3) as pool:
            list(pool.map(reference, FACES.items()))
        page = tmp / "page.html"
        page.write_text(PAGE % json.dumps([[n, uri(tmp / f"{n}.png"), uri(shots / f"bare-{n}.png")] for n in FACES]))
        chrome(tmp / "profile", "--window-size=2100,1060", f"--screenshot={out}", page.as_uri())
    print(f"wrote {out}")


if __name__ == "__main__":
    main()
