import pathlib
import struct
import sys
import zlib


def chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


for name in sys.argv[1:]:
    src = pathlib.Path(name)
    _, size, _, px = src.read_bytes().split(b"\n", 3)
    w, h = map(int, size.split())
    rows, last = [], bytes(3 * w)
    for y in range(h):
        row = px[3 * w * y : 3 * w * (y + 1)]
        rows.append(b"\2" + bytes((a - b) & 255 for a, b in zip(row, last)))
        last = row
    head = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
    src.with_suffix(".png").write_bytes(
        b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", head) + chunk(b"IDAT", zlib.compress(b"".join(rows), 9)) + chunk(b"IEND", b"")
    )
    src.unlink()
