"""Publish the current build as the playable snapshot that the Steam shortcut starts.

Run only after a build has been verified playable: Steam always starts play/breakout.exe (in
the project folder, where game/ is), so work-in-progress builds in build/ never break it.

Usage: python -I tools/publish_build.py "short description of what is new"
(adapted from the Taz recomp's tool of the same name)
"""
import datetime
import os
import shutil
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main():
    note = " ".join(sys.argv[1:]) or "(no description)"
    src = os.path.join(ROOT, "build", "breakout.exe")
    if not os.path.exists(src):
        sys.exit("build/breakout.exe not found - build first")
    play = os.path.join(ROOT, "play")
    os.makedirs(play, exist_ok=True)
    shutil.copy2(src, os.path.join(play, "breakout.exe"))
    built = datetime.datetime.fromtimestamp(os.path.getmtime(src)).strftime("%Y-%m-%d %H:%M")
    stamp = f"{datetime.datetime.now():%Y-%m-%d %H:%M}  built {built}  -  {note}\n"
    history = os.path.join(play, "BUILDS.txt")
    old = open(history).read() if os.path.exists(history) else ""
    with open(history, "w") as f:
        f.write(stamp + old)                       # newest first
    print(f"published play/breakout.exe: {stamp.strip()}")


if __name__ == "__main__":
    main()
