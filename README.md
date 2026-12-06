<p align="center"><img src="docs/banner.svg" alt="a 3D corridor seen from behind a red bat, with bricks at the far end and the ball in flight"></p>

<h1 align="center">Breakout — Native PC Recompilation</h1>

<p align="center"><b>Atari's 2000 3D <i>Breakout</i> for Windows, statically recompiled from x86 to C and rebuilt as a modern 64-bit program for Windows and Linux, Steam Deck included</b><br>
high resolution · 4x anti-aliasing · HD textures · CRT effects · borderless fullscreen · CD music · built from your own disc</p>

<p align="center">
<a href="https://github.com/antonio-padalino/breakout-recomp/releases/latest"><img src="https://img.shields.io/github/v/release/antonio-padalino/breakout-recomp?color=7b5cff" alt="latest release"></a>
<img src="https://img.shields.io/badge/platform-Windows%20x64%20%7C%20Linux-38b6ff" alt="Windows x64 and Linux">
<img src="https://img.shields.io/badge/Steam%20Deck-60%20fps-b67cff" alt="Steam Deck: 60 fps">
<img src="https://img.shields.io/badge/license-MIT-3ddc97" alt="MIT license">
</p>

The 2000 reimagining of *Breakout* (Hasbro Interactive, under the Atari name) takes the classic
bat-and-ball game into 3D, across themed worlds such as a castle, ancient Egypt, a factory and
outer space. It was built for Windows 9x: a software renderer, DirectDraw 7, CD audio and a 640x480
screen. Here it runs **without emulation**: every function of `breakout.exe` and its renderer
`SRx.dll` is translated to C by the lifter in `tools/`, and a runtime in `runtime/` stands in for
Windows, DirectDraw, Direct3D, DirectInput, DirectSound and the CD drive.

On top of the faithful port comes a refresh that keeps the game's look and its 4:3 framing:

| | Original (2000) | This recompilation |
|---|---|---|
| Resolution | 640x480 | your screen's: 1440x1080 on 1080p, 2880x2160 on 4K |
| Edges | aliased | 4x MSAA, FXAA, alpha-to-coverage |
| Textures | 256x256 pages | AI-upscaled 4x (Real-ESRGAN), made locally from your disc |
| Text | bitmap font | redrawn with Saira, a close open-source match |
| Display | exclusive fullscreen | borderless fullscreen or a resizable window (F11), three scaling modes (F10) |
| Look | as is | F9 effects menu: presets Original, Clean, Modern and Retro, CRT scanlines and curvature, bloom, pixelate, grain... |
| Letterbox | black bars | slow animated side bands (or black) |
| Music | CD drive needed | streamed from the disc image, with smooth fades |
| Platform | 32-bit Windows 9x | 64-bit Windows and Linux, Steam Deck included (60 fps at 1280x800) |
| Controllers | keyboard, DirectInput joysticks | also any game controller on Linux, the Steam Deck's own controls included |
| Launch | launcher dialog each time | straight into the game; an optional Steam shortcut with library art |

This repository contains **code only**: no code, data or art from the game. You need your own
copy of the original PC disc as an image; everything is built from it on your PC.

## Quick start (Windows)

1. Install [Python 3.10+](https://www.python.org), [MSYS2](https://www.msys2.org) (then, in an
   MSYS2 shell, `pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake
   mingw-w64-ucrt-x86_64-ninja`), [7-Zip](https://www.7-zip.org) and
   [unshield](https://github.com/twogood/unshield). In this folder:
   `python -m venv .venv && .venv/Scripts/python -m pip install iced-x86 numpy pillow`.
2. Put your disc image (data track plus the CD audio) at `game/Breakout.iso`.
3. Extract, analyse, lift and build: steps 1-4 under [Pipeline](#pipeline) (a few minutes).
4. Lay out the installed game and find the music tracks, once:
   `python -I tools/make_install.py` and
   `python -I tools/cd_tracks.py game/Breakout.iso game/cd_tracks.txt`.
5. Play: `build/breakout.exe`, started from this folder. The first start asks for a player name.
   Optional: HD textures with `tools/hd_textures.py update` then `tools/hd_font.py` (see
   [HD textures](#hd-textures)), and `tools/add_to_steam.py` for a Steam shortcut.

| Key | |
|---|---|
| F9 | effects menu (pauses the game; arrows to choose and change, F9 or Esc to close) |
| F10 | scaling: sharp integer, sharp fit, smooth |
| F11 or Alt+Enter | fullscreen / window |
| Shift while starting | show the original launcher dialog |

## Quick start (Linux and Steam Deck)

SteamOS has no compiler, so for a Steam Deck you build on any Linux PC (WSL2 Ubuntu on Windows
works) and copy the result over.

1. Do the Windows steps 1-4 first, or at least have their results: the lifted C in `gen/`, the
   installed game in `game/`, and `runtime/linux/shaders.h` (precompiled with
   `python -I tools/gen_shaders.py` on Windows; the repository already has it).
2. On Linux, with GCC, CMake, Ninja, SDL2 (`libsdl2-dev`) and
   [DXVK-native](https://github.com/doitsujin/dxvk) 3.1.1 (`dxvk-native-*-steamrt-sniper.tar.gz`
   from its releases):

   ```
   cmake -S . -B build-linux -G Ninja -DDXVK_NATIVE_DIR=<dxvk-native>/usr && cmake --build build-linux
   python3 tools/package_linux.py --build build-linux --dxvk <dxvk-native>/usr --out dist/Breakout --with-game
   ```
3. Copy `dist/Breakout` where you want it (on a Deck, e.g. `~/Games/Breakout`) and run
   `add_to_steam.sh` there once: it adds the game to Steam with its library art (Steam closes for
   a moment and starts again). Or just run `breakout.sh`.

| Controller | Keyboard | |
|---|---|---|
| D-pad / left stick | arrows | move the bat, menus |
| A | Enter | use power-up, select |
| B | F1 | change camera, back |
| X | P | change power-up |
| Y | B | change bat mode |
| View | C | change bat character |
| LB / LT | Q / A | slight / medium angle left |
| RB / RT | W / S | slight / medium angle right |
| Start | Esc | menu |
| R3 | F9 | effects menu |

## Under the hood

The rest of this page is the technical record: what the game is made of, how it is
recompiled, and what each part of the refresh does.

### Target

| | |
|---|---|
| Binary | `breakout.exe` — **inside** `data1.cab` (the disc-root `HSBR-ATARI.exe` is an MFC promo/launcher, not the game) |
| Build | 2000-09-05, MSVC 6 (linker 6.0), image base `0x400000`, entry `0x49BDEF`, `.text` 652 KB |
| Renderer | `SRx.dll` (1999, base `0x10000000`, 29 KB code) — a **software rasterizer** (`SRx_DrawPolygon`, `SRx_DrawSprite`, …) drawing into DirectDraw surfaces. No Direct3D. |
| APIs | DirectDraw 7 (`DirectDrawCreateEx`), DirectInput 7 (`DirectInputCreateEx`), DirectPlay (`DPLAYX` #1, multiplayer), COM (`CoCreateInstance`, likely DirectSound), WinMM (MCI CD audio, mmio WAV loading), GDI, registry |
| Data | `Graphics/` (24 MB BMP/TGA), `Sound_Effects/` (9 MB WAV), `Level_Data/` (7 worlds: `.lev/.brk/.con`, `bats.anm`), `Language_Files/` (`*pc.dat` text, 7 languages) |
| Music | Red Book CD audio: the image is a 41 MB ISO 9660 data track followed by ~629 MB (~59.5 min) of raw audio. Keep `game/Breakout.iso`: `tools/cd_tracks.py` finds the tracks, `runtime/mci.c` streams them. |

### Layout

```
game/Breakout.iso        your disc image (data track + appended CD audio)
game/iso/                files of the data track (7-Zip)
game/installed/          the installer's file groups, decoded (tools/is5_extract.py)
analysis/                CFG output (derived from game code)
tools/                   pipeline (analyze/lift/recomp/ copied from ../taz-wanted-recomp)
```

### Pipeline

```sh
# 1. Data track -> files
"/c/Program Files/7-Zip/7z.exe" x -ogame/iso game/Breakout.iso

# 2. InstallShield 5 cabinet -> installed layout. unshield 1.6 cannot extract the files stored
#    with the "obfuscated" flag (breakout.exe, SRx.dll, language files), and the cabinet holds
#    literal 8.3 names (METEOR~1.wav) that alias long names on Windows — so dump raw, in two sets:
U=$LOCALAPPDATA/Programs/unshield/bin/unshield.exe
$U l game/iso/data1.hdr | awk 'NF>=2 && $1~/^[0-9]+$/{print $NF}' > names.txt   # (names with spaces: see is5_extract.py docstring)
grep '~'  names.txt | tr '\n' '\0' | xargs -0 $U -r -d raw_t x game/iso/data1.hdr
grep -v '~' names.txt | tr '\n' '\0' | xargs -0 $U -r -d raw_l x game/iso/data1.hdr
python -I tools/is5_extract.py game/installed raw_t raw_l     # 337/337 files, sizes verified

# 3. Control-flow recovery (no seeds needed: an empty seeds file for the DLL)
E=game/installed/Program_Executable_Files
: > none.txt
.venv/Scripts/python -I tools/analyze.py $E/breakout.exe
.venv/Scripts/python -I tools/analyze.py $E/SRx.dll --out analysis/srx/cfg.json --seeds none.txt

# 4. Lift both modules to C (gen/), then configure and build
.venv/Scripts/python -I tools/lift.py $E/breakout.exe --all --module $E/SRx.dll:analysis/srx/cfg.json
cmake -S . -B build -G Ninja && cmake --build build      # MSYS2 UCRT64 GCC on the PATH
```

Checked from a fresh clone: steps 3-4 regenerate `gen/` byte for byte and it builds. The exe
icon (`assets/breakout.ico`, made from the game's art by `tools/steam_art.py`) is not in the
repository; without it the exe simply has no icon. HD textures need Real-ESRGAN
(`realesrgan-ncnn-vulkan` with the `realesrgan-x4plus-anime` model) in `third_party/realesrgan`.

Python deps: `python -m venv .venv && .venv/Scripts/python -m pip install iced-x86`.

### CFG pass results (no Ghidra seeds needed)

| | `breakout.exe` | `SRx.dll` |
|---|---|---|
| Functions | 1,770 | 126 |
| Instructions / blocks | 194,270 / 32,319 | 9,450 / 1,851 |
| Coverage of code | 97.3% | 97.3% |
| Switch tables | 117 | 32 |
| Unresolved jumps | 5 — CRT `memcpy`/`memset` tables and SEH glue (replace natively, as in Taz) | 2 |
| Decode errors | 0 | 0 |

### Running

```
tools/make_install.py                 # once: lay out game/c_drive/Breakout from game/installed
python -I tools/cd_tracks.py game/Breakout.iso game/cd_tracks.txt   # once: find the music tracks
cmake --build build
build/breakout.exe                    # from the repo root (paths are relative)
```

`breakout.exe` is a Windows (GUI) program: started from Explorer or Steam it opens no console
and writes its log to `last_run.log`; a redirected stderr (`build/breakout.exe 2> run.log`, as
in test runs) still gets it.

**Steam.** `play/breakout.exe` is the playable snapshot (`tools/publish_build.py "what is new"`
copies a verified build there; work in `build/` never breaks it). `tools/add_to_steam.py` adds
it to Steam as a non-Steam game named Breakout (start folder: the project), with library art
made by `tools/steam_art.py` from the game's own title painting and logo, upscaled 4x with
Real-ESRGAN: portrait and wide capsules, hero banner, transparent logo and the ball icon (the
publisher logos painted out of the painting; the art goes to the git-ignored `game/steam_art`
since it is derived from the game's files, and `assets/breakout.ico` is the exe's icon). Steam
must be closed while the tool writes `shortcuts.vdf` (it keeps a `.bak`).

On the first start the game asks for a player name. After that the launcher dialog is skipped
(hold **Shift** while starting to see it). The game opens in borderless fullscreen; F11 switches
to a resizable window at the largest whole-number scale that fits (640x480 -> 1280x960 on 1080p)
and the choice is remembered (`[display] fullscreen`, default 1).

The game uses its **hardware (Direct3D) renderer** by default, drawn on the GPU at the size of the
picture: 1440x1080 in fullscreen on 1080p, 1280x960 in the default window, 2880x2160
on 4K, with 4x anti-aliasing. Set `[display] hardware=0` in `game/settings.ini` for the original
software renderer (SRx.dll, 640x480).

On top of that, by default:
- **HD textures**: AI-upscaled (4x, Real-ESRGAN) versions of all of the game's texture pages, made
  once with `tools/hd_textures.py update` (see "HD textures" below); `[display] hd_textures=0`
  shows the originals.
- **Post-processing**: the Taz recomp's default ("Clean") preset as far as it applies here:
  FXAA (`[effects] fxaa`) and alpha-to-coverage for cut-outs under MSAA (`[effects] atoc`).
  Its other half, ink outlines and character shadows, needs the scene's depth and 3D geometry;
  this game only ever sends flat, already projected triangles without a depth buffer.
  More in the F9 menu (below).
- **Animated side bands** instead of black bars around the 4:3 picture: slow drifting stripes
  on a deep blue-violet, with a soft glow along the picture (`[display] bands=0` for black).
  Both renderers.

| Key | Refresh feature |
|---|---|
| F11 or Alt+Enter | borderless fullscreen on/off |
| F10 | scaling: sharp integer -> sharp fit -> smooth (sharp-bilinear, the default) |
| F9 | effects menu (pauses the game; arrows to choose and change, F9 or Esc to close) |

**F9 effects menu** (ported from the Taz recomp, `runtime/post9.c`): presets Original, Clean
(default), Modern, Retro, or each effect on its own: FXAA, alpha-to-coverage, bloom, vivid
colours, sharpen, vignette, film grain, chromatic aberration, **CRT scanlines** (with an
aperture grille; 240 lines, or one per line of the pixelated picture), CRT screen curvature,
pixelate + dither (480 / 360 / 240 lines), and black or animated side bands. Retro is an arcade
monitor: the game's own 480 lines, scanlines, curvature, a little grain and colour fringing.
The effects other than FXAA work on the picture as presented, so both renderers get them. The
game is paused while the menu is open (its frame is shown again; its clocks leave the pause
out, and input made in the menu is dropped). Choices are saved in `[effects]` / `[display]
bands`; `RECOMP_FX="key=level,...,preset=N"` overrides them for a run (not saved), and
`RECOMP_FX_MENU=N` opens the menu at frame N and dumps it to `shots/` (tests).

The picture always keeps the game's 4:3 aspect with black bars. It is scaled on the GPU
(Direct3D 9 `StretchRect`, `runtime/present_d3d9.c`, under 1 ms per frame; `RECOMP_GDI=1` uses
GDI instead). Choices persist in `game/settings.ini` (`[display] fullscreen, scaling, hardware,
antialias` (0/2/4/8 samples, default 4), `[launcher] skip`). In hardware mode the 3D is always
drawn at the output size; the scaling modes then only change the picture size.
Settings and player profiles persist in `game/c_drive/registry.txt`; saves in
`game/c_drive/Breakout/savegame/`. Delete both for a fresh first run.

### HD textures

The game's textures are 116 BMP files (`graphics/<world>/tpageN.bmp`, atlases of 256x256). The
runtime names each texture after the file it was loaded from (`runtime/texkeys.c`: LoadImageA ->
BitBlt -> the next texture written with Lock), e.g. `castle_tpage3`, and binds
`game/textures/hd/<name>.dds` instead when it exists (`runtime/d3d7.c`). The game makes alpha 0
exactly where a page is pure black (checked against the pages the runtime dumps while playing),
so the whole game is done offline, without visiting every world:

```
.venv/Scripts/python -I tools/hd_textures.py update     # import -> extract -> upscale -> pack
```

That is the Taz pipeline (`tools/hd_textures.py`, Real-ESRGAN `realesrgan-x4plus-anime` in
`third_party/realesrgan`, copied from the Taz project): 105 pages (11 are blank) in under a minute
on an RTX 4060. Adapted to atlases: alpha is AI-upscaled (crisp letters and sprites) but may only
spill into clear texels in an inner corner of a shape, never across a straight edge into the next
cell; the pages are sampled at full size only (smaller mips blend neighbouring cells) with the
game's own point/linear choice (bilinear on the font page showed the next glyph row's outline).

The font is redrawn afterwards from a real typeface instead of the AI upscale (which made the
small letters thin and over-crisp): `tools/hd_font.py` draws Saira (SIL OFL,
`third_party/fonts/`, the closest free match to the game's wide techno lettering) at weight 620,
width 125 into each original glyph's box on the large, medium and small font pages, with the
original's 1-pixel dark outline and a slight softness. Re-run it after `hd_textures.py update`.

Debug switches: `RECOMP_SHOT_EVERY=N` (dump every Nth frame to `shots/`; with `RECOMP_SHOT_HD=1`
at the hardware renderer's full resolution, plus `RECOMP_SHOT_SCREEN=1` for the whole presented
picture with bands and FXAA), `RECOMP_D3D_STATS=1` (DirectDraw/Direct3D calls per
600 frames), `RECOMP_KEYS=
"frame:KEY[*hold],..."` (scripted keyboard, works unfocused), `RECOMP_CALL_RING=1` (last guest
functions on exit/crash), `RECOMP_TRACE_IMPORTS=1`.

### Linux and Steam Deck

The same lifted game code builds as a native Linux program. Only the runtime's host side
changes: `runtime/linux` (from the [Taz: Wanted recomp](https://github.com/antonio-padalino/taz-wanted-recomp))
implements the Win32 calls the runtime makes on POSIX and SDL2 - case-insensitive files under
Windows paths, threads, timers, the window, keyboard and controllers, DirectSound and the CD
music's waveOut over SDL audio, the GDI bitmaps the game loads its textures with - and Direct3D 9
is DXVK-native, so the hardware renderer, HD textures, the font and the F9 effects match the
Windows build. Verified on a Steam Deck (SteamOS 3.9): 60 fps at 1280x800 (a 1066x800 picture)
with 4x MSAA and HD textures.

- **Dialogs run headless** (`runtime/linux/breakout_host.c`): Linux has no dialog templates (they
  are resources in the Windows exe), so a dialog is an invisible window that keeps its controls'
  text, check marks and list entries. The launcher is skipped as on Windows; the NEW PLAYER dialog
  of a first start takes its name from `game/settings.ini` (`[launcher] name`, default PLAYER).
- **Controllers** (`runtime/linux/input_sdl.c`) play the game's default keys (table above): the
  game's own joystick mode needs its controller dialog. On a Deck under Steam, the built-in
  controls arrive as Steam Input's virtual pad.
- **Shaders**: the post effects are compiled at start-up with d3dcompiler on Windows; Linux uses
  bytecode precompiled by `tools/gen_shaders.py` into `runtime/linux/shaders.h`. Re-run it after
  editing a shader.
- **`dist/Breakout`** (`tools/package_linux.py`): `breakout` (finds `lib/` next to itself),
  `lib/libdxvk_d3d9.so.0`, `breakout.sh`, `add_to_steam.sh` (+ `add_to_steam.py`, `steam_art/`
  when you made the art) and, with `--with-game`, your `game/` (the save is
  `game/c_drive/Breakout/savegame`). It needs no install: move it anywhere, then run
  `add_to_steam.sh` again. The log is `last_run.log`.
- Build on a distribution whose glibc is not newer than the target's (Ubuntu 24.04 has 2.39,
  SteamOS 3.9 has 2.43).

### Status / roadmap

1. ~~Disc survey, extraction, identify the real executable~~ ✅
2. ~~CFG recovery for exe + renderer DLL~~ ✅
3. ~~Lift both modules to C and build with MSYS2 GCC~~ ✅ (MMX added to the lifter)
4. ~~Runtime~~ ✅ — emulated DirectDraw 7 (surfaces in guest memory, client-memory surfaces,
   private data, StretchDIBits presentation) with an IDirect3D7/RGB-device stub that satisfies
   the statically linked D3DX; DirectInput 7 over the host `dinput.dll`; DirectSound (Taz);
   mmio in guest memory; launcher dialogs from the exe's own resources; persistent registry.
5. ~~First boot -> menus -> level~~ ✅ (2026-12-03): intro, main menu, new game, story
   cutscene, first level and the pause/hints menus all render correctly through SRx.dll.
   Not yet: a full played-through level, mouse play, DirectPlay (multiplayer returns an error).
6. ~~CD music~~ ✅ (2026-12-03): `tools/cd_tracks.py` finds the 48 audio tracks after the data
   track by their ~3.4 s silent gaps (`game/cd_tracks.txt`); `runtime/mci.c` streams the
   requested TMSF range from the image to waveOut on its own thread, with pause/resume, the
   game's per-frame aux volume (fades) and MCI notifications. The game loops a track itself
   by polling the drive mode. Track 49 (title theme) is 2:38 here though the game plays it
   "to 2:59": the image may be missing the last ~20 s of audio.
   Hardened (2026-12-05): 27 ms buffers (14 queued), the aux volume applied as a per-buffer
   ramp (fades no longer step and click), disc reads outside the lock, a time-critical player
   thread, and underruns logged. `tools/proc_capture.c` records only the game's audio to a WAV
   (process loopback) for checking.
7. Fixed original bug (`runtime/fixes.c`): a new player profile was saved before its options,
   so music and effects volume loaded as 0 (silent game until changed in Options).
8. ~~Refresh, presentation~~ ✅ (2026-12-03): resizable window, borderless fullscreen, three
   scaling modes on the GPU, launcher skip.
9. ~~Refresh, high resolution~~ ✅ (2026-12-05): the game's hardware renderer runs on Direct3D 9
   (`runtime/d3d7.c`, chosen by default through the launcher's HARDWARE option). The game only
   draws pre-transformed triangle fans (XYZRHW, diffuse, specular, one texture) with alpha
   blend/test and no Z-buffer, so it keeps its 640x480 screen space while its render target lives
   on the GPU at the output size: vertices are scaled on the way in, giving full-resolution
   geometry plus MSAA. Textures are uploaded from guest memory when their pixels change. GDI text
   and other CPU drawing on the back buffer read the target back at 640x480 and draw only the
   changed pixels over it. Window resizes reset the device; the picture and the game's states
   are restored. Steady 60 fps (the game's cap).
   **Widescreen: decided against.** The game projects to its 4:3 screen space itself, its
   menus are fixed 4:3 layouts, and play happens in closed arenas framed for 4:3 (the
   corridor fills the screen): a wider view would show past the level's edges or stretch the
   play area for nothing. Animated side bands fill the letterbox instead.
10. ~~Refresh, HD textures and post-processing~~ ✅ (2026-12-05): see "HD textures" and the list
   under Running (HD pages, FXAA, alpha-to-coverage, animated bands; `runtime/post9.c`), then
   the F9 effects menu with CRT scanlines and curvature, and a Steam shortcut with library art
   (same day).
11. ~~Native Linux and Steam Deck port~~ ✅ (2026-12-06): see "Linux and Steam Deck" above;
   controllers play the default keys there.
12. Still open:
   - **Controllers on Windows**: the game reads joysticks through DirectInput 7 (bindings
     `joy1`-`joy4` in the registry); the host DirectInput sees XInput pads, so they should work,
     but this is untested (no pad was connected). Found controllers are logged.

In software mode the game draws everything through SRx.dll; D3D draws from D3DX's probing devices
are dropped (only the HAL device on the screen's back buffer renders on the GPU).

## License

The code is MIT-licensed (`LICENSE`). `third_party/fonts/Saira.ttf` is under the SIL Open Font
License (`third_party/fonts/OFL.txt`).

## Legal

This is an unofficial fan project for preservation and research. It is not affiliated with or
endorsed by Atari, Hasbro Interactive or the game's developers. *Breakout* is a trademark of its
respective owner. The repository contains no code, data or art from the game: everything is
built locally from a disc you own.
