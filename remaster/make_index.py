"""
Package extracted + AI-upscaled backgrounds for the in-game HD background
compositor (controller/noirgfx.c).

    py -3 make_index.py <extracted dir> <upscaled dir> <game dir>

<extracted dir> holds the original 640x432 PNGs from noir_extract, <upscaled
dir> the AI-upscaled PNGs with the same names.  Writes into <game dir>/remaster:

    index.bin       "NBG1", u32 count, then per background:
                    char name[32], u32 sample[256] (0xFFRRGGBB)
    sd/<name>.png   original background (per-pixel match reference)
    hd/<name>.png   upscaled background

Samples are taken on a 16x16 grid (x = 20 + 40*i, y = 13 + 27*j), with RGB565
values expanded the same way the renderer expands the game's frame, so the
renderer can recognise which background is on screen by exact comparison.
"""
import os
import shutil
import struct
import sys
import zlib

GRID = [(20 + 40 * i, 13 + 27 * j) for j in range(16) for i in range(16)]


def read_png_rgb(path):
    data = open(path, "rb").read()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", path
    pos, idat, w = 8, b"", 0
    while pos < len(data):
        n, t = struct.unpack_from(">I4s", data, pos)
        body = data[pos + 8:pos + 8 + n]
        if t == b"IHDR":
            w, h, depth, ctype = struct.unpack_from(">IIBB", body)
            assert depth == 8 and ctype in (2, 6), f"{path}: unsupported PNG"
            bpp = 3 if ctype == 2 else 4
        elif t == b"IDAT":
            idat += body
        pos += 12 + n
    raw = zlib.decompress(idat)
    stride = w * bpp
    rows, prev, off = [], bytearray(stride), 0
    for _ in range(h):
        f = raw[off]
        line = bytearray(raw[off + 1:off + 1 + stride])
        off += 1 + stride
        for x in (range(stride) if f else ()):
            a = line[x - bpp] if x >= bpp else 0
            b = prev[x]
            c = prev[x - bpp] if x >= bpp else 0
            if f == 1: line[x] = (line[x] + a) & 255
            elif f == 2: line[x] = (line[x] + b) & 255
            elif f == 3: line[x] = (line[x] + ((a + b) >> 1)) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(bytes(line))
        prev = line
    return w, h, bpp, rows


def main(sd_dir, hd_dir, game_dir):
    out = os.path.join(game_dir, "remaster")
    os.makedirs(os.path.join(out, "sd"), exist_ok=True)
    os.makedirs(os.path.join(out, "hd"), exist_ok=True)
    entries = []
    for fn in sorted(os.listdir(sd_dir)):
        if not fn.endswith(".png"):
            continue
        name = fn[:-4]
        hd = os.path.join(hd_dir, fn)
        if not os.path.exists(hd):
            print(f"  {name}: no upscaled version, skipped")
            continue
        w, h, bpp, rows = read_png_rgb(os.path.join(sd_dir, fn))
        if (w, h) != (640, 432) or len(name) > 31:
            continue
        sig = []
        for x, y in GRID:
            r, g, b = rows[y][x * bpp:x * bpp + 3]
            sig.append(0xFF000000 | (r << 16) | (g << 8) | b)
        entries.append((name, sig))
        shutil.copy2(os.path.join(sd_dir, fn), os.path.join(out, "sd", fn))
        shutil.copy2(hd, os.path.join(out, "hd", fn))
    with open(os.path.join(out, "index.bin"), "wb") as f:
        f.write(b"NBG1" + struct.pack("<I", len(entries)))
        for name, sig in entries:
            f.write(name.encode("ascii").ljust(32, b"\0"))
            f.write(struct.pack("<256I", *sig))
    print(f"{len(entries)} backgrounds packaged into {out}")


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    main(*sys.argv[1:])
