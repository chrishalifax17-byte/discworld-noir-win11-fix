"""
make_hd_sprites.py - AI-upscale the 2D pictures you have actually seen.

While you play, the patched game notes every 2D picture it draws that has no HD
version yet (characters drawn as 2D animation, objects, effects...) in
<GameDir>\\remaster\\sprites\\wanted.txt.  This script, which the Steam
launcher runs after the game closes:

  1. extracts all the game's pictures once (noir_extract --sprites) into a
     cache folder (%LOCALAPPDATA%\\noir-hd\\sprites, ~11,600 PNGs);
  2. upscales each wanted picture 4x with Real-ESRGAN (realesrgan-x4plus), one
     at a time;
  3. installs the original and HD versions into <GameDir>\\remaster\\sprites\\
     (sd\\, hd\\), where the game picks them up next time.

Usage:
  py -3 make_hd_sprites.py <GameDir> <realesrgan-ncnn-vulkan.exe> <noir_extract.exe>
"""
import os
import shutil
import subprocess
import sys


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    game, esrgan, extractor = sys.argv[1:]
    sprites = os.path.join(game, "remaster", "sprites")
    wanted_path = os.path.join(sprites, "wanted.txt")
    if not os.path.exists(wanted_path):
        print("nothing wanted")
        return
    wanted = []
    for line in open(wanted_path, encoding="ascii", errors="ignore"):
        h = line.strip().lower()
        if len(h) == 8 and h not in wanted:
            wanted.append(h)
    sd_dir, hd_dir = os.path.join(sprites, "sd"), os.path.join(sprites, "hd")
    os.makedirs(sd_dir, exist_ok=True)
    os.makedirs(hd_dir, exist_ok=True)
    todo = [h for h in wanted if not os.path.exists(os.path.join(hd_dir, h + ".png"))]
    print(f"{len(wanted)} pictures wanted, {len(todo)} to upscale")
    if todo:
        cache = os.path.join(os.environ.get("LOCALAPPDATA", os.environ.get("TEMP", ".")), "noir-hd", "sprites")
        if not os.path.exists(os.path.join(cache, "sprites.json")):
            os.makedirs(cache, exist_ok=True)
            print("extracting the game's pictures (once)...")
            subprocess.run([extractor, "--sprites", game, cache], check=True, capture_output=True)
        work = os.path.join(cache, "..", "hd-work")
        os.makedirs(work, exist_ok=True)
        for h in todo:
            src = os.path.join(cache, h + ".png")
            if not os.path.exists(src):
                print(f"  {h}: not found in the game files")
                continue
            out = os.path.join(work, h + ".png")
            r = subprocess.run([esrgan, "-i", src, "-o", out, "-n", "realesrgan-x4plus", "-s", "4"],
                               capture_output=True, text=True)
            if r.returncode != 0 or "failed" in (r.stdout + r.stderr) or not os.path.exists(out):
                print(f"  {h}: upscaling failed")
                continue
            shutil.copy(src, sd_dir)
            shutil.move(out, os.path.join(hd_dir, h + ".png"))
            print(f"  {h}: done")
    os.remove(wanted_path)


if __name__ == "__main__":
    main()
