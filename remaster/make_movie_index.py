"""
Package decoded + AI-upscaled cutscene frames for the in-game HD movie player
(controller/noirgfx.c).

    py -3 make_movie_index.py <decoded dir> <upscaled dir> <game dir>

<decoded dir> is bmv_extract's output (<movie>_<frame>.png + <movie>.sig),
<upscaled dir> holds the upscaled <movie>_<frame>.jpg files.  Writes into
<game dir>/remaster:

    movies.bin          "NMV1", u32 count, then per frame (movies in name order,
                        frames in order): char name[32], u32 sample[256]
    movies/sd/*.png     original frames (per-pixel match reference)
    movies/hd/*.jpg     upscaled frames
"""
import os
import shutil
import struct
import sys

FRAME_SIG = 256 * 4


def main(sd_dir, hd_dir, game_dir):
    out = os.path.join(game_dir, "remaster")
    os.makedirs(os.path.join(out, "movies", "sd"), exist_ok=True)
    os.makedirs(os.path.join(out, "movies", "hd"), exist_ok=True)
    entries = []
    for sig_file in sorted(f for f in os.listdir(sd_dir) if f.endswith(".sig")):
        movie = sig_file[:-4]
        data = open(os.path.join(sd_dir, sig_file), "rb").read()
        frames = len(data) // FRAME_SIG
        missing = 0
        for n in range(frames):
            name = f"{movie}_{n:05d}"
            hd = os.path.join(hd_dir, name + ".jpg")
            sd = os.path.join(sd_dir, name + ".png")
            if not (os.path.exists(hd) and os.path.exists(sd)) or len(name) > 31:
                missing += 1
                continue
            entries.append((name, data[n * FRAME_SIG:(n + 1) * FRAME_SIG]))
            shutil.copyfile(sd, os.path.join(out, "movies", "sd", name + ".png"))
            shutil.copyfile(hd, os.path.join(out, "movies", "hd", name + ".jpg"))
        print(f"  {movie}: {frames - missing}/{frames} frames")
    with open(os.path.join(out, "movies.bin"), "wb") as f:
        f.write(b"NMV1" + struct.pack("<I", len(entries)))
        for name, sig in entries:
            f.write(name.encode("ascii").ljust(32, b"\0") + sig)
    print(f"{len(entries)} cutscene frames packaged into {out}")


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    main(*sys.argv[1:])
