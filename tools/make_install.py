"""Recreate the installed layout under game/c_drive/Breakout (hard links, so no extra disk use).

The InstallShield script puts each file group's folder into the install directory:
    Graphics/graphics -> graphics, Sound_Effects/sound -> sound, Level_Data/level_data -> level data,
    Language_Files/* -> ., Program_Executable_Files/* -> .
"""
import os
import sys

SRC = "game/installed"
DST = "game/c_drive/Breakout"
GROUPS = {
    "Program_Executable_Files": "",
    "Language_Files": "",
    "Graphics": "",
    "Sound_Effects": "",
    "Level_Data": "",
}


def main():
    n = 0
    for group, prefix in GROUPS.items():
        root = os.path.join(SRC, group)
        for dirpath, _, files in os.walk(root):
            rel = os.path.relpath(dirpath, root)
            # unshield turned spaces into underscores in folder names ("level data" -> "level_data")
            rel = "" if rel == "." else rel.replace("level_data", "level data")
            for name in files:
                out = os.path.join(DST, prefix, rel, name)
                os.makedirs(os.path.dirname(out), exist_ok=True)
                if not os.path.exists(out):
                    os.link(os.path.join(dirpath, name), out)
                    n += 1
    os.makedirs(os.path.join(DST, "savegame"), exist_ok=True)     # the empty SaveGames group
    print(f"{n} files linked into {DST}")


if __name__ == "__main__":
    sys.exit(main())
