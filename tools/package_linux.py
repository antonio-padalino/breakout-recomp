"""Assemble a self-contained Linux folder (e.g. for the Steam Deck) from a Linux build.

    python3 tools/package_linux.py --build BUILD_DIR --dxvk DXVK_NATIVE_PREFIX --out OUT_DIR [--with-game]

OUT_DIR gets:
    breakout         the runtime (RPATH $ORIGIN/lib)
    lib/             libdxvk_d3d9.so.0 (DXVK-native)
    breakout.sh      starts the game from its own folder (what Steam runs)
    add_to_steam.sh  adds the folder, wherever it is, to Steam as a non-Steam game, with the
                     library art of tools/steam_art.py if steam_art/ is there (add_to_steam.py)
    steam_art/       game/steam_art, if you made it (derived from your game files)
    icon.png         the shortcut's icon (from steam_art/icon.png)
    game/            with --with-game: your game - game/c_drive (the installed game, with your
                     registry.txt and save), game/iso (the disc's files), game/Breakout.iso and
                     game/cd_tracks.txt (the CD music), game/settings.ini and game/textures/hd
The folder needs no install: move it anywhere, then run add_to_steam.sh again.
"""
import argparse
import os
import shutil
import stat

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

RUN_SH = """#!/bin/sh
# Breakout (2000), recompiled: starts the game from its own folder. Its log is last_run.log.
cd "$(dirname "$(readlink -f "$0")")" || exit 1
exec ./breakout "$@"
"""

ADD_TO_STEAM_SH = """#!/bin/sh
# Adds Breakout to Steam as a non-Steam game, with its library art, from wherever this folder is
# now. Run it once after copying the folder to its final place. Steam is closed for a moment
# (it keeps its shortcuts in memory) and started again.
cd "$(dirname "$(readlink -f "$0")")" || exit 1
D=$(pwd)
if command -v python3 >/dev/null 2>&1; then
    exec python3 add_to_steam.py --exe "$D/breakout.sh" --start "$D" --art "$D/steam_art" --restart-steam
fi
echo "In Steam: Games > Add a Non-Steam Game to My Library > Browse, and pick:"
echo "    $D/breakout.sh"
"""


def copy_tree(src, dst):
    for d, _, files in os.walk(src):
        out = os.path.join(dst, os.path.relpath(d, src))
        os.makedirs(out, exist_ok=True)
        for f in files:
            s, t = os.path.join(d, f), os.path.join(out, f)
            if not os.path.exists(t) or os.path.getsize(t) != os.path.getsize(s) \
                    or os.path.getmtime(t) < os.path.getmtime(s):
                shutil.copy2(s, t)


def copy_file(s, t):
    if not os.path.exists(t) or os.path.getsize(t) != os.path.getsize(s) or os.path.getmtime(t) < os.path.getmtime(s):
        shutil.copy2(s, t)


def write_exec(path, text):
    with open(path, "w", newline="\n") as f:
        f.write(text)
    os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", required=True, help="Linux build directory (contains breakout)")
    ap.add_argument("--dxvk", required=True, help="DXVK-native prefix (contains lib/libdxvk_d3d9.so.0)")
    ap.add_argument("--out", required=True)
    ap.add_argument("--with-game", action="store_true", help="copy your game (game/...) into the folder")
    a = ap.parse_args()

    out = a.out
    os.makedirs(os.path.join(out, "lib"), exist_ok=True)
    shutil.copy2(os.path.join(a.build, "breakout"), os.path.join(out, "breakout"))
    shutil.copyfile(os.path.realpath(os.path.join(a.dxvk, "lib", "libdxvk_d3d9.so.0")),
                    os.path.join(out, "lib", "libdxvk_d3d9.so.0"))
    write_exec(os.path.join(out, "breakout.sh"), RUN_SH)
    write_exec(os.path.join(out, "add_to_steam.sh"), ADD_TO_STEAM_SH)
    shutil.copy2(os.path.join(ROOT, "tools", "add_to_steam.py"), os.path.join(out, "add_to_steam.py"))

    art = os.path.join(ROOT, "game", "steam_art")
    if os.path.isdir(art):
        os.makedirs(os.path.join(out, "steam_art"), exist_ok=True)
        for f in ("capsule.png", "wide.png", "hero.png", "logo.png", "icon.png"):
            if os.path.exists(os.path.join(art, f)):
                copy_file(os.path.join(art, f), os.path.join(out, "steam_art", f))
        shutil.copy2(os.path.join(art, "icon.png"), os.path.join(out, "icon.png"))
    else:
        print("no game/steam_art (tools/steam_art.py, on Windows): Steam shows no library art")

    if a.with_game:
        g, og = os.path.join(ROOT, "game"), os.path.join(out, "game")
        os.makedirs(og, exist_ok=True)
        for d in ("c_drive", "iso"):
            copy_tree(os.path.join(g, d), os.path.join(og, d))
        for f in ("Breakout.iso", "cd_tracks.txt", "settings.ini"):
            if os.path.exists(os.path.join(g, f)):
                copy_file(os.path.join(g, f), os.path.join(og, f))
            else:
                print(f"no game/{f}")
        hd = os.path.join(g, "textures", "hd")
        if os.path.isdir(hd):
            copy_tree(hd, os.path.join(og, "textures", "hd"))
    for d, _, files in os.walk(out):
        for f in files:
            if f.endswith((".sh", "breakout")):
                p = os.path.join(d, f)
                os.chmod(p, os.stat(p).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    print(f"-> {out}")


if __name__ == "__main__":
    main()
