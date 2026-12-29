#!/usr/bin/env python3
"""RGB565 frames from shots.c to PNG: one file each, and a contact sheet at full and reduced panel brightness."""
import pathlib
import struct
import sys
import zlib

N = 466
SHEET = ["idle", "working", "waiting", "done", "error", "sleepy", "alert", "working-bottom"]
DIM = 0.35


def png(path, w, h, rows):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    raw = b"".join(b"\0" + r for r in rows)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def load(path, gain=1.0):
    px = struct.unpack(f"<{N * N}H", path.read_bytes())
    five = [int(i * 255 / 31 * gain) for i in range(32)]
    six = [int(i * 255 / 63 * gain) for i in range(64)]
    return [bytes(v for p in px[y * N:(y + 1) * N] for v in (five[p >> 11], six[p >> 5 & 63], five[p & 31])) for y in range(N)]


def main():
    src, out = map(pathlib.Path, sys.argv[1:3])
    for f in sorted(src.glob("*.565")):
        png(out / f"{f.stem}.png", N, N, load(f))
    half = len(SHEET) // 2
    for name, gain in (("sheet", 1.0), ("sheet-dimmed", DIM)):
        faces = [load(src / f"{s}.565", gain) for s in SHEET]
        rows = [b"".join(f[y] for f in faces[r:r + half]) for r in (0, half) for y in range(N)]
        png(out / f"{name}.png", N * half, N * 2, rows)


if __name__ == "__main__":
    main()
