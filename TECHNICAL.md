# Technical notes

Analysis was done in Ghidra on `tin3_dxd.exe` (Borland C++ 5, image base `0x400000`,
SHA-256 `ae0bcdd0…ead0`). Addresses below are virtual addresses in that build.

## 1. Script-process stack overflow (`ProcessSleep() error 2`)

The Tinsel 3 engine (`..\source\process.c`, `..\pc\winsched.c`) runs scripts as
cooperative coroutines built on `setjmp`/`longjmp` (`setjmp` is `0x41abd8`, `longjmp` is `0x41abf5`).

- **Pool init** (`0x45c0a0`): allocates `"processList"`, 0x258C0 bytes, filled with `'S'`
  and split into **72 slots of 0x858 bytes**. The pool pointer is stored at `0x5c8a18`.
- **ProcessCreate** (`0x45c310`): takes a free slot, writes a guard byte `'w'` at
  `pProc+0x58`, calls `setjmp(pProc+4)`, then sets the process up via `0x43fdb4`.
- **Stack set-up** (`0x43fcf0`): stores the coroutine's initial ESP into the jmp_buf:

  ```asm
  43fd57  lea  eax, [ebx+0x857]
  43fd5d  and  eax, 0xfffffffc
  43fd60  mov  [ebx+0x20], eax      ; jmp_buf.esp
  ```

  So the stack grows down from the top of the 0x858-byte slot toward the header,
  leaving about **2 KB**.
- **ProcessCheckStack** (`0x45c80c`) returns `pProc[0x58] == 'w'`. It is called by
  ProcessSleep, ProcessKill, ProcessDispatch, etc. When the stack overflows into the
  header the guard is gone and the engine asserts, e.g. `ProcessSleep() error 2`.

Win9x `user32`/`kernel32` thunks were shallow enough to fit. On Windows 10/11, calls
made from script processes into `user32`, `ntdll`, DirectSound and DirectDraw use far
more stack, so the guard gets trampled.

**Patch:** append a section `.noirstk` (RWX, 0x200 bytes raw plus about 18.3 MB
uninitialised). It holds a code cave, and the 12 bytes at `0x43fd57` become
`jmp cave; nop×7`. The cave does:

```asm
push edx / push ecx
mov  eax, ebx
sub  eax, [0x5c8a18]          ; offset into pool
xor  edx, edx
mov  ecx, 0x858
div  ecx                       ; slot index 0..71
inc  eax
shl  eax, 18                   ; (index+1) * 256 KB
add  eax, stacks_base - 16
mov  [ebx+0x20], eax
pop  ecx / pop edx
jmp  0x43fd63
```

Each process now gets a private 256 KB stack. The guard byte is never touched again
because the stack no longer lives inside the slot. Nothing else refers to a process's
stack location: saves store process state, not stacks.

## 2. Registry access (`Cannot change directory to C:\Discworld Noir`)

Three helpers (read `0x43f814`, write `0x43f704`, and the `\Stats` helper) call

```c
RegCreateKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Perfect Entertainment\\Discworld Noir",
                0, "", 0, KEY_ALL_ACCESS, NULL, &hKey, NULL);
```

A standard user can't get `KEY_ALL_ACCESS` on HKLM, and registry virtualisation
doesn't reliably cover it. The read then returns the default `"Moving Targets"`.
The path set-up routine (`0x440320`) treats that as "no HD Path", writes and uses the
built-in `C:\Discworld Noir`, fails `SetCurrentDirectoryA`, shows the message box and
exits.

**Patch:** the three `push 0x80000002` instructions become `push 0x80000001`
(`HKEY_CURRENT_USER`). `setup.ps1` creates the matching per-user key.

## 3. Display: borderless scaled fullscreen

`0x47b24c` is the fullscreen flag (1 = exclusive 640×480, 0 = windowed). In exclusive
mode the desktop switches to 640×480×16. After a focus change on Windows 10/11 the game
restores its surfaces but keeps writing 16-bit pixels into what is now a 32-bit
surface. The result is a magenta, half-width picture, and Windows also squashes other
windows to fit 640×480.

The windowed path works (with dolomite's `ddraw.dll` providing the colour
conversion), and it already copies the 640×432 back buffer to a destination rectangle
`{L,T,R,B}` at `0x5bdf7c`, recomputed on `WM_MOVE`/`WM_SIZE` (WndProc `0x448234`) from
`GetClientRect` + `ClientToScreen`. DirectDraw `Blt` stretches to that rectangle.

Patches:

| Address | Original | Patched |
|---|---|---|
| `0x47b24c` (data) | `1` | `0`: always start in the windowed renderer |
| `0x446744` | `and eax,0x7fffffff; or eax,0xc60000` | `and eax,0xff00ffff; or eax,0x80000000`: `WS_POPUP`, no caption or frame |
| `0x44675f` | `push 432; push 640` (before `SetRect`) | `call cave`: pushes `GetSystemMetrics(SM_CYSCREEN/SM_CXSCREEN)` |
| `0x4467c8` | `push 0x16` (SetWindowPos flags) | `push 0x34`: move to 0,0 and `SWP_FRAMECHANGED` |
| `0x446855` | `push 0x15` (work-area adjust) | `push 0x17`: keep the window at 0,0 |
| `0x448258` | `jmp 0x448737` | `jmp cave`: shrink the rectangle to the largest centred 640:432 area |
| `0x43fb61` | `ScreenToClient(hwnd, &cursor)` | `jmp cave`: `cursor = (screen − origin) × 640/432 ÷ extent`, clamped |
| `0x448506` | `mov [0x47b24c], edx` (Alt+Enter toggle) | NOPs: never enter exclusive mode |
| `0x4487db` | `WNDCLASS.hbrBackground = NULL` | `= COLOR_WINDOWTEXT+1`: black bars |

The cursor is read in one place (`0x43fb3c`, `GetCursorPos` → `0x479fd8/0x479fdc`), and
clicks use the same stored position, so one mapping covers all mouse input.

## 4. Controller support (XInput)

The game only reads input through Windows messages (`WM_MOUSE*`, `WM_KEY*`) and
`GetCursorPos`. Both message loops (`0x43f597` main loop, `0x447f19`) call `PeekMessageA`
through the import thunk at `0x464b9d` (`jmp [0x5ca4f0]`). The patch replaces that
thunk with `jmp pad_hook`, which saves all registers, calls `pad_poll`, restores the
registers and jumps on to the real `PeekMessageA`.

`pad_poll` is written in C ([controller/noirpad.c](controller/noirpad.c)), compiled
freestanding for i386 and linked at `0x5d6200` inside `.noirstk`
([controller/build.sh](controller/build.sh) generates `noirext_blob.py`). It:

- calls only functions the game already imports, through its IAT (`GetModuleHandleA`,
  `GetProcAddress`, `GetCursorPos`, `SetCursorPos`, `PostMessageA`,
  `GetForegroundWindow`, `timeGetTime`), and resolves `LoadLibraryA` and
  `XInputGetState` (`xinput1_4` / `1_3` / `9_1_0`) at runtime;
- keeps its state in `.bss`, linked into the zero-filled part of the section (`0x5e4000`);
- moves the real cursor with `SetCursorPos`, time-based and clamped to the picture
  rectangle, so the game's own mouse code (and the display patch's mapping) applies;
- posts `WM_LBUTTON*` / `WM_RBUTTON*` / `WM_LBUTTONDBLCLK` / `WM_KEYDOWN VK_ESCAPE` to the
  game window on button edges. The game's handlers use the stored cursor position,
  not `lParam`;
- only acts while the game window has focus, and polls a disconnected controller at
  most once a second, since XInput is slow on empty slots.

## 5. GPU upscaling filters

Every frame, including movie frames, reaches the window through one call in `0x4472ec`:
`primary->Blt(&dest_rect, backbuffer, NULL, DDBLT_ASYNC, NULL)` at `0x447315`
(`mov edx,[edx]; mov eax,[edx+0x14]; call eax`). The patch turns those 7 bytes into
`call gfx_present` ([controller/noirgfx.c](controller/noirgfx.c)), which takes the same
stdcall arguments:

- The first call resolves Win32/GDI/OpenGL by name, reads the saved filter from
  `HKCU\SOFTWARE\Perfect Entertainment\Discworld Noir\Filter` and starts a render thread.
  The thread creates an OpenGL context on the game window (pixel format, context,
  GLSL 1.10 program, 640×432 texture, vsync). Rendering on its own thread keeps
  driver code off the game's script-coroutine stacks.
- Each frame, `gfx_present` locks the back buffer and converts it to BGRA through a
  65,536-entry lookup table, writes it into a triple buffer, and signals the thread.
  With dolomite, `Lock` describes a 32-bit surface whose rows hold the game's 16-bit
  pixels, so the 16-bit masks come from `GetPixelFormat`, with RGB565 as the fallback.
- The thread uploads the newest frame and draws it into the aspect-correct `dest_rect`
  from the display patch, using one fragment shader. Sharp is a 4×4 Lanczos-2 with
  min/max anti-ringing clamping; Smooth is Mitchell–Netravali bicubic; Pixels is
  nearest; CRT is Lanczos plus a scanline beam profile, an RGB mask and vignetting.
- `gfx_poll`, called from the controller hook, cycles the filter on F11 and saves it.
- If the GL setup fails, `gfx_present` calls the original `Blt`.

Section layout after patching: `+0x0000` small caves, `+0x0200` compiled code (about
31 KB), `+0xE000` `.bss`, `+0x10000` the 72 × 256 KB script stacks.

### HD backgrounds

Noir backgrounds are 640×432 uncompressed RGB565 blocks (draw type `0x08`/`0x48`; ScummVM
`t3WrtAll`). They are referenced by 16-byte `IMAGE` records (`w, h, anioffX, anioffY,
hImgBits, isRLE, colorFlags`) inside the LZSS-compressed scene files. `hImgBits` is
`file index << 25 | offset`, and the file index comes from the `index` file.
[remaster/noir_extract.c](remaster/noir_extract.c) decompresses each scene (a port of
ScummVM's `noir/lzss.cpp`), scans for screen-sized non-RLE `IMAGE` records whose pixels lie
in the same file, and writes them as PNG.

With `-DetailModel` (e.g. `ultrasharp-4x`), `make_hd_backgrounds.ps1` upscales the
backgrounds a second time with that model and averages the two results. realesrgan-x4plus
removes most painted texture (wood grain, brickwork); UltraSharp keeps it but adds
blocky noise. The 50/50 mix keeps x4plus's clean edges with much of the texture, and
the average brightness stays within one level of the original.

[remaster/make_index.py](remaster/make_index.py) records 256 sample pixels per background on
a 16×16 grid, expanded from 565 exactly as the renderer expands the game's frame, in
`remaster/index.bin`.

At runtime the render thread compares each new frame's sample points with every
background, which is an exact-equality score. It takes the best above 80 of 256, with
hysteresis. When the background changes it decodes `sd/<name>.png` and the upscaled
`hd/<name>.png` with GDI+ into texture units 1 and 2, the HD one mipmapped. Paths are built
from the game's HD path (`0x5b9d4c`) because the game changes its current directory during
the CD check. In the shader, each source texel that equals the original background (within
2%) counts as background. The bilinear blend of those matches becomes the mix factor
between the filtered frame and the HD texture, so sprites, the 3D characters, text, fades and
other overlays fall back to the normal path.

### HD cutscenes

Noir's `.bmv` movies (Tinsel 3 variant: 640×432, 16-bit, 12 fps) are decoded by
[remaster/bmv_extract.c](remaster/bmv_extract.c), a port of ScummVM's `t3PrepBMV`. Each
frame is a partial palette update followed by a nibble-coded stream of DELTA / RAW / RUN
operations; packets are walked as in `DoBMVFrame`, and audio is skipped. Alongside the
PNG frames it writes a `.sig` file with the same 256-point fingerprint per frame that
backgrounds use. `make_movie_index.py` packs these into `remaster/movies.bin`, with each
movie's frames in order.

Movies reach the screen through the same frame Blt as everything else, so no hook into
the movie player is needed. For each new frame the render thread first tries the next few
frames after the last match, then a hash table keyed on 16 of the sample points, then
(while a movie is playing) a ±48-frame window around the last match. A frame needs 200 of
256 points to match, which lets subtitles cover a few. A matched frame's original PNG and
HD JPEG go through the same texture path and per-pixel mask as the backgrounds, so the
subtitles the game draws over the movie stay intact.

### HD menu art and other 2D pictures

`noir_extract --sprites` scans every file listed in `index` for `IMAGE` records of any size
whose bitmap lies in the same file, decodes them (plain 16-bit, or Tinsel 3 RLE rows: u16
counts, bit 15 = run of one colour, else literal pixels; ScummVM `t3WrtNonZero`), keeps only
those that decode exactly, and writes RGBA PNGs named by image handle (`0xF81F` →
transparent). Transparent pixels get the average colour of their opaque neighbours,
spread outwards eight pixels; with black there, the upscaler blended a dark rim into every
edge. The menu art lives in `dw3.scn` (the global file: the F1 game-menu panel,
icons, cursor parts), `title.scn` (title-screen animation layers, menu buttons) and
`english.scn` (notebook entries). Pictures only a few pixels wide are too small for
Real-ESRGAN and keep their original look. `make_hd_backgrounds.ps1 -Art` upscales the
chosen ones with Real-ESRGAN one at a time, because batches of transparent images
exhausted video memory, and copies them to `remaster\sprites\{sd,hd}\<handle>.png`.

At run time, the draw-type table entries for plain pictures (`0x01/0x02/0x08` and their
clipped `+0x40` versions) go through stubs in
[controller/noirsprite.c](controller/noirsprite.c) that record the image handle (`+0x14`)
and the picture's origin and size; full-screen backgrounds are skipped. The render thread
looks each new handle up in a hash table. A loader thread decodes the SD and HD PNGs with
GDI+ (or marks the handle missing), so the game never waits; the render thread uploads them,
keeps up to 640 MB of HD textures and evicts pictures not drawn for 100 frames. As with
letters, pictures still on screen (at least half of their opaque pixels match the frame) are
kept between frames. Each is drawn from the HD texture (mipmapped) where the frame still
shows the original's pixel. The outline is a B-spline of the original's coverage cut at one
half, and anything covering the picture is cut out softly (bilinear blend of the
per-texel test). The overlay mask from the HD text pass also hides the low-res pictures. F12
toggles this with the other AI art; `HDArtStatus` has the counters.

When the loader finds no HD file for a picture bigger than 12×12, it appends the handle to
`remaster\sprites\wanted.txt`. [remaster/make_hd_sprites.py](remaster/make_hd_sprites.py)
extracts all pictures once into `%LOCALAPPDATA%\noir-hd\sprites`, upscales the wanted ones
and installs them. Full-screen backgrounds drawn as pictures are listed too, and are reported
as not found, since they have their own HD path.

Translucent overlays (the conversation menu's tinted panel) can leave scattered texels that
still equal the original by chance, mostly dark ones. So a texel only counts as shown if its
whole 3×3 neighbourhood is (each bilinear corner takes the maximum of its neighbourhood's
"not shown" flags), and the still-on-screen check ignores near-black pixels.

### Light glow and light rays

A post-process in the render thread, run only while a background or movie frame is
recognised (so not on menus), on the game frame at 160×108:

1. a 4×4 box downsample;
2. a bright pass that keeps pixels both bright (luma 0.28–0.6 ramp) and much brighter than
   their surroundings (a 5×5 sparse mean, ±40 game pixels), so lamps glow but a page of the
   notebook does not; letters in the HD text mask are excluded;
3. two separable Gaussian blurs, at 160×108 and 40×27, for a tight and a wide halo;
4. the bright pass is read back (`glReadPixels`), summed in 8×8 blocks, and up to four
   brightest blocks (with neighbours suppressed) become light positions; a radial blur of
   the bright pass towards each one (24 samples, decay 0.96) gives the rays.

The three are screen-blended (`GL_ONE, GL_ONE_MINUS_SRC_COLOR`) over the finished picture,
after the HD pictures and text. F9 toggles it (HKCU `Glow`).

### Graphics menu

Noir's option menus are tables of 40-byte boxes `{type, function, text method, text, x, y,
w, h, value*, image}` behind a 24-byte header `{x, y, extra window, boxes, count, heading}`
(the Tinsel `CONFBOX`/`CONFINIT`, without the size fields and the separate text pointer).
PopUpConf (`0x43D368`) chooses the header by menu number. The F1 menu (number 0) uses
`0x479058` (five buttons) or, with debug flag 4 at `0x5B0960`, `0x479160` (six buttons; the fifth
has function 9, "open menu 6", the developer scene hopper). The patch:

- makes PopUpConf always pick the six-button menu (`0x43D52D` `jnz` → `jmp`). The Escape
  handler recognises both box tables as the main menu, so the six-button table is edited
  in place;
- turns its fifth box into "Graphics" (text method 0: the text field is a `char *`);
- points menu 6 at the header in [controller/noirgfx.c](controller/noirgfx.c) (`0x43D486`)
  and gives menu 6 the large panel picture of the Sound menu (jump-table entry `0x478C18`);
- hooks SysString (`0x45E628`) and LoadStringRes (`0x45E4E8`), so string indices 100 and up
  become ids `0x7FFF0064…`, which return our own labels.

The page uses the game's own controls: a slider (type 4, max 2) for the smoothing, and tick
boxes (type 7) whose value pointers are the renderer's settings. The game flips `*value`
itself; `menu_poll` in the main-thread hook maps the slider and CRT box to the filter number,
follows F11 the other way, and saves when anything changes.

### Credits screen

The title scene shows three full-screen pictures in turn: GT Interactive
(`0x0A32CC18`), Perfect Entertainment and TWG. `spr_capture` records the handle of the last
640-wide opaque picture drawn, before it checks whether capture is on. When that handle
changes away from the GT logo, `gfx_present` (on the game thread, before it converts the
new frame) builds the credits frame:

- The menu font's handle is at `0x5C265C`. The patch locks it through the game's own LockMem
  (`0x440F70`, register call). The font is `{xSpacing, ySpacing, xShadow, yShadow,
  spaceSize, baseColour, OBJ_INIT[6], fontDef[]}`, and `fontDef[c]` is the image handle of
  character `c`.
- Each letter is a 16-byte `IMAGE` (with `anioffY` giving the baseline) and Tinsel 3 RLE
  bits. The letters keep the font's own colours.
- The letters are written into the frame and into the HD text slot, as if the game had drawn
  them, so the render thread draws them with the HD text shader on black.

The game thread then waits up to 3 seconds. Esc ends the wait: it is read from the
thread's keyboard messages, which are removed so the game doesn't skip the next logo. After
that the frame continues as normal.

### Character sharpening

With the Sharp filter and an HD background or movie frame loaded, pixels that don't match
the original (the 3D characters, sprites and text) get extra sharpening:
`col + 0.9 × (lanczos − mitchell)`, clamped and weighted by the mismatch mask. Where the
HD 3D characters below are drawn, they replace this.

### HD 3D characters

The "Spriter" renders 3D characters in software straight into the 640×432 work buffer
(`[0x4772f4]`, pitch 640; set up by `0x4066f8` → `0x409938`), with a 32-bit depth buffer
at `[0x49ec00]`. Per model: `0x40f1f8` transforms vertices into 28-byte records
(`sx, sy, view z, K/z, …, clip flags`), and `0x40e724` walks the mesh parts. Part types
0/1 (colour tri/quad) and 2/3 ("solid") go through `0x40ae58`/`0x40b0a4` to `0x40cbb0`,
which only halves the pixels under it: these are the shadow meshes. Types 4/5 (textured
tri/quad, `0x40fa04`/`0x4100d0`) call `0x40b31c`/`0x40b5dc`. Those fill one global
polygon record at `0x49ec04`, clip it (`0x407744`) and call a span filler: `0x40c218`,
or `0x40ba00` when `[0x472da4]` is 0 (it is 1). Record layout, 8 vertices max:

| Offset | Contents |
|---|---|
| `+0x14` | texture page 0–3 |
| `+0x18` | vertex count |
| `+0x1c` | `u8[8]` shade row |
| `+0x2c`, `+0x4c` | `float[8]` screen x, y (work-buffer pixels) |
| `+0x6c` | `float[8]` view-space depth, interpolated linearly for the z test |
| `+0x8c`, `+0xac` | `float[8]` texel u, v (0–256) |

The fillers are affine. A texel is `page[(u>>16) + (v>>16)*256]` from 256×256 8-bit pages
at `[0x49ebd0] + page*0x10000` (index 0 = transparent). Its colour is
`shades[shade*256 + texel]` from a 22-row table of 16-bit colours at `0x49bfd0`. The FPU
runs in truncate mode, so pixel *p* of a span is filled when `left < p ≤ right`, i.e.
sampled at x = *p*, and row *r* at about y = *r* + 0.5.

Capture ([controller/noir3d.c](controller/noir3d.c)): the four calls to the fillers
(`0x40b5bc`, `0x40b5d2`, `0x40b8c1`, `0x40b8d7`) go to two stubs that save all registers,
copy the record into the capture slot of the frame being drawn and jump to the original
filler. On the first polygon of each model (keyed by texture base) in a frame, the slot
also gets that model's shade table and, per page used, the 64 KB page. Up to 3,000
polygons and 4 models per frame. This is plain memory copying on the game's thread, with no
FPU or system calls. Slots belong to the frame triple buffer: `gfx_present` publishes a
slot with its frame and hands the next one to the capture code.

Redraw (render thread, `r3d_*` in [controller/noirgfx.c](controller/noirgfx.c)), using
framebuffer objects:

1. **lo** (640×432 + depth): the polygons exactly as the game draws them (w = 1, nearest
   texel, stepped shade), giving what the game's picture should contain.
2. **hi** (2× the output picture + depth): the same polygons with w = view depth, so
   texturing is perspective-correct, a manual bilinear filter over the palette-resolved
   texels (alpha from transparent texels) and shade rows blended smoothly. Where texels
   are magnified, the bilinear weights are steepened so the blend between neighbours spans
   about half a texel or one screen pixel (`fwidth`), which keeps texture detail crisp.
3. **vis** (640×432): per game texel, `g` = the game's pixel is exactly (within one
   neighbouring texel) the colour **lo** predicts and is not the scene background, and
   `r` = the same thing dilated by a texel where **lo** has no coverage. Anything the game
   draws over a character, such as scenery occluders, text or the cursor, fails the test.
4. The composite adds `hi` (premultiplied, alpha = coverage, so the 2× supersampling
   anti-aliases edges) weighted by `vis.r`. Except with the Smooth filter, `hi` first gets
   an unsharp mask (0.6 against its 4 neighbours) where it and its neighbours are fully
   covered, so the outline gets no halo. With an HD background, game character pixels
   outside the HD silhouette (`vis.g × (1 − hi.a)`) are replaced by the background.

A frame without polygons keeps the previous list for 50 frames; a new background clears
it. Shift+F12 toggles (`HD3D` in the settings key); `HD3DStatus` has the counters.

### HD character textures

`r3t_*` in [controller/noirgfx.c](controller/noirgfx.c) identifies each 256×256 texture page
by an FNV-1a hash of its 65,536 indices. A page seen for the first time is written to
`remaster\textures\dump\<hash>.bin` (indices, then the model's 22×256 RGB565 shade
table). [remaster/make_hd_textures.py](remaster/make_hd_textures.py) turns a page into a
picture using the reference row: the brightest shade row, brightened so its brightest colour
is 240. Noir's palettes are dark (Lewton's brightest row averages 65 of 255) and the
upscaler works best on a well-exposed picture. Transparent index 0 is filled from neighbouring
colours, the page is upscaled 4× with Real-ESRGAN, and the result goes to
`remaster\textures\hd\<hash>.png`. The game computes the same reference row and
brightening from the shade table.

When a page with an HD picture is in use, it is copied into a 1024×16384 atlas (one
1024² cell per page slot). In the high-resolution pass, the colour becomes
`hd / brightening × rowRatio[shade]`, where `rowRatio` is, per model, shade row and channel,
the sum of that row's palette over the reference row's. Using one smooth factor per
lighting level, not a per-colour ratio, avoids blotches from rounding in dark 16-bit
colours. Transparency and the low-res pass still come from the original indices. F12
toggles the HD pages with the other AI art; `HD3DStatus` counts pages saved (`saved=`) and
loaded (`hdtex=`).

### HD text

Text is a chain of objects, one per character, whose images are small 16-bit bitmaps:
`0xF81F` is transparent, and pixels equal to the font's base colour (`[0x5c8f10]`) are
replaced by the text colour. `DrawObject` (`0x423524`, object in `eax`/`ebp`) looks up the
pixel writer in a table indexed by draw type, `[type*4 + 0x47f5e4]`. Text is type `0x05`
(writer `0x4163ba`) or `0x45` with clipping (`0x41640d`); for these it loads the text colour
from `[obj+0x08]` into `ebx`. The game's object layout is: `+0x00` flags (type in the low
byte), `+0x0c` width, `+0x10` height (already reduced by the bottom clip), `+0x14` image
handle, `+0x1c/+0x20/+0x24/+0x28` left/right/top/bottom clip, and `+0x2c/+0x2e` the clipped
x/y. At the writer call, `esi` points at the letter's pixels.

Capture ([controller/noirtext.c](controller/noirtext.c)): the two table entries point at
stubs that save all registers and record the letter's origin (clipped x/y minus the
left/top clip), size, pixels, base colour and text colour into the frame's capture slot,
then jump to the original writer. A letter drawn once per dirty rectangle is recorded once.

Redraw (`txt_*` in [controller/noirgfx.c](controller/noirgfx.c)): text is often not
redrawn every frame, so the render thread keeps a list of letters on screen. Each frame,
the newly drawn letters and the previous ones are kept only if at least half of their
opaque pixels still match the frame exactly. The letters go into a 1024×1024 atlas, each
with a two-texel clear border; fill pixels (text colour) get alpha 255 and other letter
pixels (outline/shadow) 254. Then:

1. **mask** (640×432): game texels that show a letter pixel. With an HD background, the
   composite replaces them by the background, so the low-res letters don't show as a halo.
2. The letters are drawn over the picture with premultiplied blending. A cubic B-spline
   over 4×4 texels reconstructs coverage of the whole letter and of its fill, and each is
   cut at one half with an edge about one output pixel wide (`fwidth`). The outer edge and
   the fill/outline boundary both become smooth curves. Where any texel of the 2×2
   footprint isn't shown by the frame (cursor or anything in front), nothing is drawn.

Shift+F11 toggles (`HDText` in the settings key); `HDTextStatus` has the counters.

## 6. CD check (not patched)

If `CD Path` isn't set, `0x440320` scans drive letters C–Z for `DRIVE_CDROM` and looks
for the disc's `volume` file. A mounted `.iso` satisfies this. The launcher created by
`setup.ps1` mounts one automatically.
