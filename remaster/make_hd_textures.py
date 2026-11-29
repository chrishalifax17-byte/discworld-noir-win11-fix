"""
make_hd_textures.py - AI-upscaled textures for the 3D characters.

The patched game saves every 256x256 texture page its 3D renderer uses to
<GameDir>\\remaster\\textures\\dump\\<hash>.bin (65536 8-bit texel indices, then
the model's 22x256 shade table of 16-bit RGB565 colours).  For each page that
has no HD version yet, this script:

  1. turns it into a picture using the reference shade row (the brightest
     row), brightened so its brightest colour is 240 - Noir's palettes are dark
     and the upscaler works best on a well-exposed picture; the game uses the
     same rules to light the HD texture.  Index 0 (transparent) is filled from
     neighbouring colours so the upscaler doesn't blend dark rims into edges;
  2. upscales it 4x with Real-ESRGAN (realesrgan-x4plus);
  3. writes <GameDir>\\remaster\\textures\\hd\\<hash>.png (1024x1024).

Usage:
  py -3 make_hd_textures.py <GameDir> <realesrgan-ncnn-vulkan.exe>

Play a little first, so the game has met the characters you want.
"""
import os
import struct
import subprocess
import sys
import tempfile
import zlib

ROWS = 22


def rgb565(c):
    r, g, b = (c >> 11) & 31, (c >> 5) & 63, c & 31
    return ((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2))


def ref_row(shade):
    """Brightest shade row (first of equals). Must match ref_row() in controller/noirgfx.c."""
    lum = [sum(sum(rgb565(shade[r * 256 + i])) for i in range(256)) for r in range(ROWS)]
    return lum.index(max(lum))


def ref_gain(shade, ref):
    """Brightening so the row's brightest colour is 240. Must match ref_gain()."""
    mx = max(max(rgb565(shade[ref * 256 + i])) for i in range(1, 256))
    g = 240.0 / mx if mx else 1.0
    return min(max(g, 1.0), 8.0)


def write_png(path, w, h, rgba):
    raw = b"".join(b"\0" + bytes(rgba[y * w * 4:(y + 1) * w * 4]) for y in range(h))

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(raw, 6)))
        f.write(chunk(b"IEND", b""))


def page_picture(data):
    idx = data[:65536]
    shade = struct.unpack("<%dH" % (ROWS * 256), data[65536:65536 + ROWS * 512])
    ref = ref_row(shade)
    gain = ref_gain(shade, ref)
    pal = [tuple(min(255, int(round(v * gain))) for v in rgb565(shade[ref * 256 + i])) for i in range(256)]
    rgb = [pal[i] for i in idx]
    known = [i != 0 for i in idx]
    for _ in range(8):                      # spread colours into transparent texels
        nxt = known[:]
        changed = False
        for y in range(256):
            for x in range(256):
                k = y * 256 + x
                if known[k]:
                    continue
                s = [0, 0, 0]
                n = 0
                for dy in (-1, 0, 1):
                    for dx in (-1, 0, 1):
                        j = ((y + dy) & 255) * 256 + ((x + dx) & 255)   # pages wrap
                        if known[j]:
                            c = rgb[j]
                            s[0] += c[0]; s[1] += c[1]; s[2] += c[2]
                            n += 1
                if n:
                    rgb[k] = (s[0] // n, s[1] // n, s[2] // n)
                    nxt[k] = True
                    changed = True
        known = nxt
        if not changed:
            break
    out = bytearray(65536 * 4)
    for k in range(65536):
        r, g, b = rgb[k]
        out[4 * k:4 * k + 4] = bytes((r, g, b, 0 if idx[k] == 0 else 255))
    return out, ref


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    game, esrgan = sys.argv[1], sys.argv[2]
    dump = os.path.join(game, "remaster", "textures", "dump")
    hd = os.path.join(game, "remaster", "textures", "hd")
    os.makedirs(hd, exist_ok=True)
    work = tempfile.mkdtemp(prefix="noir-tex-")
    names = sorted(f[:-4] for f in os.listdir(dump) if f.endswith(".bin"))
    todo = [n for n in names if not os.path.exists(os.path.join(hd, n + ".png"))]
    print(f"{len(names)} texture pages saved by the game, {len(todo)} to upscale")
    for n in todo:
        data = open(os.path.join(dump, n + ".bin"), "rb").read()
        if len(data) < 65536 + ROWS * 512:
            continue
        rgba, ref = page_picture(data)
        sd = os.path.join(work, n + ".png")
        write_png(sd, 256, 256, rgba)
        out = os.path.join(hd, n + ".png")
        r = subprocess.run([esrgan, "-i", sd, "-o", out, "-n", "realesrgan-x4plus", "-s", "4"],
                           capture_output=True, text=True)
        ok = r.returncode == 0 and "failed" not in (r.stdout + r.stderr) and os.path.exists(out)
        if not ok and os.path.exists(out):
            os.remove(out)
        print(f"  {n}: reference row {ref}, {'done' if ok else 'FAILED'}")


if __name__ == "__main__":
    main()
