# breakout-recomp

Static recompilation of *Breakout* (PC, 2000, Hasbro Interactive / Atari) to a modern native
executable, followed by a "refresh": high resolution with anti-aliasing, HD textures, a redrawn
font, an F9 effects menu (CRT scanlines, curvature, bloom...), borderless fullscreen and CD music
streamed from the disc image. Windows, 64-bit.

**Bring your own disc.** This repository contains **code only**: no code, data or art from the
game. Your own disc image goes under `game/` (ignored by git), as does everything extracted or
derived from it; the steps below build the game from it.

## Target

| | |
|---|---|
| Binary | `breakout.exe` — **inside** `data1.cab` (the disc-root `HSBR-ATARI.exe` is an MFC promo/launcher, not the game) |
| Build | 2000-09-05, MSVC 6 (linker 6.0), image base `0x400000`, entry `0x49BDEF`, `.text` 652 KB |
| Renderer | `SRx.dll` (1999, base `0x10000000`, 29 KB code) — a **software rasterizer** (`SRx_DrawPolygon`, `SRx_DrawSprite`, …) drawing into DirectDraw surfaces. No Direct3D. |
| APIs | DirectDraw 7 (`DirectDrawCreateEx`), DirectInput 7 (`DirectInputCreateEx`), DirectPlay (`DPLAYX` #1, multiplayer), COM (`CoCreateInstance`, likely DirectSound), WinMM (MCI CD audio, mmio WAV loading), GDI, registry |
| Data | `Graphics/` (24 MB BMP/TGA), `Sound_Effects/` (9 MB WAV), `Level_Data/` (7 worlds: `.lev/.brk/.con`, `bats.anm`), `Language_Files/` (`*pc.dat` text, 7 languages) |
| Music | Red Book CD audio: the image is a 41 MB ISO 9660 data track followed by ~629 MB (~59.5 min) of raw audio. Keep `game/Breakout.iso`: `tools/cd_tracks.py` finds the tracks, `runtime/mci.c` streams them. |

## Layout

```
game/Breakout.iso        your disc image (data track + appended CD audio)
game/iso/                files of the data track (7-Zip)
game/installed/          the installer's file groups, decoded (tools/is5_extract.py)
analysis/                CFG output (derived from game code)
tools/                   pipeline (analyze/lift/recomp/ copied from ../taz-wanted-recomp)
```

## Pipeline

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

## CFG pass results (no Ghidra seeds needed)

| | `breakout.exe` | `SRx.dll` |
|---|---|---|
| Functions | 1,770 | 126 |
| Instructions / blocks | 194,270 / 32,319 | 9,450 / 1,851 |
| Coverage of code | 97.3% | 97.3% |
| Switch tables | 117 | 32 |
| Unresolved jumps | 5 — CRT `memcpy`/`memset` tables and SEH glue (replace natively, as in Taz) | 2 |
| Decode errors | 0 | 0 |

## Running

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

## Status / roadmap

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
11. Refresh, still open:
   - **Controllers**: the game reads joysticks through DirectInput 7 (bindings `joy1`-`joy4`
     in the registry); the host DirectInput sees XInput pads, so they should work, but this
     is untested (no pad was connected). Found controllers are logged.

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
