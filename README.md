# Discworld Noir — Windows 10/11 fix

A small binary patch that lets the original 1999 PC release of **Discworld Noir** run
natively on Windows 10 and 11, without a virtual machine, ScummVM or admin rights.

It fixes three problems that only show up on modern Windows:

| Symptom | Cause | Fix |
|---|---|---|
| Game quits with **`Cannot change directory to C:\Discworld Noir`** (or exit code 21) | The game opens its registry settings under `HKEY_LOCAL_MACHINE` with full write access. Windows refuses that for normal users, so the game falls back to a hard-coded folder that doesn't exist. | Settings are read from and written to `HKEY_CURRENT_USER` instead. |
| Random crashes with **`ProcessSleep() error 2`**, `ProcessKill() error 3`, `ProcessDispatch() error 2`, etc. | Every script coroutine in the Tinsel engine runs on a ~2 KB private stack. Windows 9x fit in that; Windows 10/11 system calls overflow it and trip the engine's stack-guard assert. | Each of the 72 script processes gets its own 256 KB stack. |
| In fullscreen, the picture turns **magenta, speckled or half-width**, and other windows and desktop icons get squashed, after alt-tab or a notification | Exclusive 640×480 fullscreen switches your desktop resolution and colour depth. When the game loses and regains focus it keeps drawing 16-bit pixels onto a 32-bit screen. | The game never changes your resolution. It runs **borderless fullscreen**: the picture is scaled to fill your screen height at the correct shape, with black bars, and the mouse is mapped to match. |

It also adds **native Xbox controller support** (any XInput controller) with no extra
software:

| Control | Action |
|---|---|
| Left stick | Move the cursor (analogue) |
| D-pad | Move the cursor slowly |
| Left trigger (hold) | Slow, precise cursor |
| A or right trigger | Left click: walk, look, talk, select |
| B | Right click: notebook / cancel |
| X or right bumper (RB) | Double click: run |
| Y | F1 |
| Start or Back | Esc: game menu / skip |

The mouse and keyboard keep working alongside the controller.

And it replaces the blocky 640×432 stretch with **GPU upscaling filters**. Press **F11** in
game to cycle them; your choice is remembered:

| Filter | Look |
|---|---|
| Sharp (default) | Lanczos upscaling with anti-ringing: crisp, clean edges |
| Smooth | Soft bicubic (Mitchell) |
| Pixels | Original sharp pixels (nearest neighbour) |
| CRT | Scanlines and an aperture-grille mask |

This works on gameplay, menus and cutscenes. If OpenGL can't start, the game falls back to
the plain stretch.

### HD 3D characters (Shift+F12)

Lewton and the other 3D characters are redrawn by your graphics card at full screen
resolution instead of being stretched from 640×432. The game's own 3D renderer still runs,
but every polygon it draws is copied, then redrawn sharp and anti-aliased, with the
original textures filtered to stay crisp, extra sharpening and correct perspective. Scenery, text and the cursor
in front of a character still cover it, because the sharp version is only shown where
the game's own picture shows the character. Shadows stay as the game draws them.

It needs no extra files. Press **Shift+F12** to turn it on or off (remembered; it's on by
default). It is off with the Pixels filter. If it can't start, the game looks as before and
`HKEY_CURRENT_USER\SOFTWARE\Perfect Entertainment\Discworld Noir\HD3DStatus` says why.

**AI-upscaled character textures (optional).** The game saves each character texture it
uses to `remaster\textures\dump\` the first time it uses it. After playing a while, run

```bat
py -3 remaster\make_hd_textures.py "C:\DiscNoir" "C:\Tools\realesrgan\realesrgan-ncnn-vulkan.exe"
```

to upscale them 4× (a few seconds each); the game then uses them, lit by its own lighting,
so faces and clothes get finer detail. F12 toggles them with the other AI art.

### HD text (Shift+F11)

Subtitles, conversation choices and hover labels are redrawn sharp at full screen
resolution. Every letter the game draws is copied and rebuilt with smooth, curved outlines,
keeping its colour and dark outline, instead of being stretched from the 640×432 picture.
The cursor or anything else in front of the text still shows. Where the scene has an HD
background, the game's own blurry letters underneath are removed.

It needs no extra files. Press **Shift+F11** to turn it on or off (remembered; it's on by
default). It is off with the Pixels filter. If it can't start, text looks as before and
`HKEY_CURRENT_USER\SOFTWARE\Perfect Entertainment\Discworld Noir\HDTextStatus` says why.

### Optional: AI-upscaled HD backgrounds and cutscenes (F12)

The game's 306 background paintings and all 83 cutscenes (13,414 frames) can be extracted
from your own copy, upscaled with [Real-ESRGAN](https://github.com/xinntao/Real-ESRGAN),
and shown in game in place of the originals:

- **Backgrounds** are upscaled 4×. Characters, text and effects stay as the game draws
  them; each pixel that still shows the original background is replaced by the HD
  version, with soft edges. With the Sharp filter, characters drawn over an HD background
  get extra sharpening so they don't look soft next to it.
- **Cutscenes** are upscaled 2×. The renderer recognises each movie frame as it plays and
  shows the HD frame instead. Subtitles and the game's own audio are unaffected.
- **Menu art** (the F1 game menu, title-screen buttons and animation layers, icons,
  notebook entries) is upscaled 4× too, and drawn in place of the original wherever the
  game shows it. Any other 2D picture can be added the same way (`-ArtSources *` upscales
  all ~11,600 of them, which takes hours).
- Press **F12** to toggle all of them (remembered). The city map looks as before.

**Upscale what you see.** Most characters other than Lewton are 2D animations, not 3D
models, and the game has about 9,900 scene pictures, too many to upscale in one go. So the
game lists each picture it draws that has no HD version yet in
`remaster\sprites\wanted.txt`. After playing, run

```bat
py -3 remaster\make_hd_sprites.py "C:\DiscNoir" "C:\Tools\realesrgan\realesrgan-ncnn-vulkan.exe" ".\noir_extract.exe"
```

and those pictures are upscaled and used from then on. Run `make_hd_textures.py` the same
way for 3D character textures. A Steam launcher can run both after the game closes, so the
places and people you visit become HD the next time you play.

**Light glow and light rays (F9).** Lamps, windows and candles get a soft halo, and the
brightest lights send faint rays through the rain and fog. It is worked out from each frame,
so it needs no extra files. F9 turns it on and off; the setting is saved.

**Graphics menu.** The game's F1 menu has a **Graphics** entry above Quit Playing, in the
game's own style. It sets the picture smoothing (Pixel, Sharp or Smooth), the CRT look, HD
artwork, HD characters, HD text and the light glow. The hotkeys still work, and the menu and
the hotkeys share the same saved settings.

**Credits screen.** After the GT Interactive logo, a black screen credits this
project in the game's own font for 3 seconds. Esc skips it.

No upscaled art is included here. You build it from your own game files:

1. Build the tools (MSYS2 UCRT64, for example):
   `gcc -O2 -static -o noir_extract.exe remaster/noir_extract.c -lz` and
   `gcc -O2 -static -o bmv_extract.exe remaster/bmv_extract.c -lz`
2. Download `realesrgan-ncnn-vulkan-20220424-windows.zip` from the Real-ESRGAN v0.2.5.0
   release and unzip it.
3. Run it. Backgrounds take about 40 minutes and 1.1 GB; adding `-Movies` takes about 45
   more minutes and 7 GB, and `-Art` (menu art) about an hour and 250 MB. Close the game
   while it runs, since it shares the graphics card:

   ```bat
   powershell -ExecutionPolicy Bypass -File remaster\make_hd_backgrounds.ps1 -GameDir "C:\DiscNoir" -RealEsrgan "C:\Tools\realesrgan\realesrgan-ncnn-vulkan.exe" -Extractor ".\noir_extract.exe" -BmvDecoder ".\bmv_extract.exe" -Movies -Art
   ```

   For crisper backgrounds, also put `ultrasharp-4x.param` and `ultrasharp-4x.bin` (from
   [Upscayl's models](https://github.com/upscayl/upscayl/tree/main/resources/models)) in
   Real-ESRGAN's `models` folder and add `-DetailModel ultrasharp-4x`. The two upscales are
   blended half and half: the standard model alone smooths walls and wood into a plastic
   look, and UltraSharp alone is noisy. This adds about 30 minutes.

If HD backgrounds don't appear, the game writes a diagnostic line to
`HKEY_CURRENT_USER\SOFTWARE\Perfect Entertainment\Discworld Noir\HDStatus`.

See [TECHNICAL.md](TECHNICAL.md) for the reverse-engineering details.

**This repository contains no game files.** You need your own installed copy of the game.

## Requirements

- Discworld Noir installed (Full install recommended) with this `tin3_dxd.exe`:
  - size **560,160 bytes**
  - SHA-256 `ae0bcdd0d083f5682d42e11e3046a9ecb4b0b2ac2807cb0dca2703966568ead0`

  The patcher checks this and refuses to touch any other build. If yours differs,
  please [open an issue](../../issues) and include the hash it prints.
- **[dolomite](https://github.com/nathan-baggs/dolomite)** by Nathan Baggs: its `ddraw.dll`
  goes in the game folder. It is what makes the game's windowed renderer show correct
  colours on a modern desktop, which this patch's borderless mode relies on.
- [Python 3](https://www.python.org/downloads/) (any recent version, standard library only).
- One of the game discs, or a disc image (`.iso`). The game checks for a CD, and
  Windows 10/11 can mount an `.iso` as a virtual drive.

This patch does **not** remove or bypass copy protection.

## Install

1. **Install dolomite**: download its `ddraw.dll` from the
   [dolomite releases](https://github.com/nathan-baggs/dolomite/releases) and copy it into
   the game folder (next to `tin3_dxd.exe`).

2. **Patch the executable** (a backup is saved as `tin3_dxd.exe.orig`). Keep
   `noirext_blob.py` in the same folder as `patch_noir.py`:

   ```bat
   py -3 patch_noir.py "C:\DiscNoir\tin3_dxd.exe"
   ```

3. **Create per-user settings, a launcher and shortcuts**:

   ```bat
   powershell -ExecutionPolicy Bypass -File setup.ps1 -GameDir "C:\DiscNoir" -DiscImage "C:\Path\To\DWN_ENG_1.iso" -Shortcuts
   ```

   | Option | Meaning |
   |---|---|
   | `-GameDir` | Folder containing `tin3_dxd.exe` (required). |
   | `-DiscImage` | Your CD1 `.iso`. The launcher mounts it automatically. Leave it out if you use a real disc. |
   | `-Shortcuts` | Add "Discworld Noir" shortcuts to the Desktop and Start menu. |

4. Start the game from the shortcut, or run `Play Discworld Noir.bat` in the game folder.

## Notes

- The game fills your whole screen as a borderless window. Alt+Tab, the Windows key and
  notifications are all safe: your resolution never changes.
- Scaling uses DirectDraw's simple stretch, so pixels are sharp and blocky rather than
  smoothed.
- Saves made with the unpatched game may not load after patching. Starting a new game
  is the most reliable.
- Settings now live in `HKEY_CURRENT_USER\SOFTWARE\Perfect Entertainment\Discworld Noir`.
  The old "Start Windowed" setting no longer matters.

## Uninstall

```bat
py -3 patch_noir.py --restore "C:\DiscNoir\tin3_dxd.exe"
```

Then delete the `HKEY_CURRENT_USER\SOFTWARE\Perfect Entertainment` key, the shortcuts,
and `Play Discworld Noir.bat` if you like.

## Status

Tested on Windows 11 (64-bit) at 1920×1080 with a wired Xbox controller: boots, main menu, options menu, new game,
intro cutscene, walking and talking in the first scene, and minimise/restore. Reports
from longer playthroughs and other resolutions are welcome.

## Credits

- [dolomite](https://github.com/nathan-baggs/dolomite) by Nathan Baggs, for the
  windowed-mode DirectDraw fix this patch builds on.

## Legal

Discworld Noir © 1999 Perfect Entertainment / TWG. "Discworld" is a trademark of the
Pratchett estate. This project is unofficial and unaffiliated. It ships only a patch
script and documentation under the MIT license.
