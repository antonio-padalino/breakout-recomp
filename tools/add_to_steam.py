"""Add the recompiled Breakout to Steam as a non-Steam game, with its library art.

Writes an entry for play/breakout.exe (start folder: the project, where game/ is) into the
signed-in Steam user's userdata/<id>/config/shortcuts.vdf (binary VDF; a backup is kept as
shortcuts.vdf.bak), or updates the entry named "Breakout" if there is one, and copies the art
from tools/steam_art.py (game/steam_art) into config/grid under the shortcut's app id:
  <id>p.png capsule, <id>.png wide capsule, <id>_hero.png, <id>_logo.png (+ <id>.json: where
  the logo sits on the hero), <id>_icon.png (the shortcut's icon)

Steam keeps its own copy of the shortcuts while it runs and writes it back on exit, so it must
be closed first: the tool refuses while Steam runs (on Linux, --restart-steam shuts it down,
writes the entry and starts it again).

Usage: python -I tools/add_to_steam.py [--name "Breakout"] [--art game/steam_art]
Linux (the packaged folder's add_to_steam.sh runs it from there):
       python3 add_to_steam.py --exe DIR/breakout.sh --start DIR --art DIR/steam_art [--restart-steam]
"""
import argparse
import binascii
import os
import shutil
import struct
import subprocess
import sys
import time

if sys.platform == "win32":
    import winreg

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


# ------------------------------------------------------------ binary VDF
def parse(data, i=0):
    out = {}
    while True:
        t = data[i]; i += 1
        if t == 0x08:
            return out, i
        end = data.index(b"\0", i)
        key = data[i:end].decode("utf-8", "replace"); i = end + 1
        if t == 0x00:
            out[key], i = parse(data, i)
        elif t == 0x01:
            end = data.index(b"\0", i)
            out[key] = data[i:end].decode("utf-8", "replace"); i = end + 1
        elif t == 0x02:
            out[key] = ("i32", struct.unpack_from("<i", data, i)[0]); i += 4
        elif t == 0x03:
            out[key] = ("f32", struct.unpack_from("<f", data, i)[0]); i += 4
        elif t == 0x07:
            out[key] = ("u64", struct.unpack_from("<Q", data, i)[0]); i += 8
        else:
            raise ValueError(f"unknown VDF type {t:#x} at {i - 1}")


def dump(d):
    b = bytearray()
    for k, v in d.items():
        kb = k.encode("utf-8") + b"\0"
        if isinstance(v, dict):
            b += b"\x00" + kb + dump(v)
        elif isinstance(v, str):
            b += b"\x01" + kb + v.encode("utf-8") + b"\0"
        elif v[0] == "i32":
            b += b"\x02" + kb + struct.pack("<i", v[1])
        elif v[0] == "f32":
            b += b"\x03" + kb + struct.pack("<f", v[1])
        elif v[0] == "u64":
            b += b"\x07" + kb + struct.pack("<Q", v[1])
    return bytes(b + b"\x08")


# ------------------------------------------------------------ Steam
def steam_dir():
    if sys.platform != "win32":
        for d in ("~/.local/share/Steam", "~/.steam/steam", "~/.var/app/com.valvesoftware.Steam/data/Steam"):
            d = os.path.realpath(os.path.expanduser(d))
            if os.path.isdir(os.path.join(d, "userdata")):
                return d
        sys.exit("no Steam installation found")
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam") as k:
        return winreg.QueryValueEx(k, "SteamPath")[0].replace("/", "\\")


def steam_user(steam):
    if sys.platform != "win32":
        users = [u for u in os.listdir(os.path.join(steam, "userdata")) if u.isdigit() and u != "0"]
        if not users:
            sys.exit("no Steam user found")
        return max(users, key=lambda u: os.path.getmtime(os.path.join(steam, "userdata", u)))
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam\ActiveProcess") as k:
            uid = winreg.QueryValueEx(k, "ActiveUser")[0]
        if uid:
            return str(uid)
    except OSError:
        pass
    users = [u for u in os.listdir(os.path.join(steam, "userdata")) if u.isdigit() and u != "0"]
    if not users:
        sys.exit("no Steam user found")
    return max(users, key=lambda u: os.path.getmtime(os.path.join(steam, "userdata", u)))


def steam_running():
    if sys.platform != "win32":
        return subprocess.run(["pgrep", "-x", "steam"], capture_output=True).returncode == 0
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq steam.exe", "/NH"], capture_output=True, text=True).stdout
    return "steam.exe" in out.lower()


def shortcut_appid(exe, name):
    """the id Steam gives a non-Steam shortcut: crc32 of the quoted exe and the name, top bit set"""
    return (binascii.crc32((exe + name).encode("utf-8")) & 0xFFFFFFFF) | 0x80000000


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--name", default="Breakout")
    ap.add_argument("--art", default=os.path.join(ROOT, "game", "steam_art"))
    ap.add_argument("--exe", help="program to start (default: play/breakout.exe)")
    ap.add_argument("--start", help="its start folder (default: the project)")
    ap.add_argument("--restart-steam", action="store_true", help="Linux: shut Steam down first, start it after")
    a = ap.parse_args()
    restart = False
    if steam_running():
        if not (a.restart_steam and sys.platform != "win32"):
            sys.exit("Steam is running: close it (Steam > Exit) and run this again")
        print("shutting Steam down...")
        subprocess.run(["steam", "-shutdown"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(60):
            if not steam_running():
                break
            time.sleep(1)
        else:
            sys.exit("Steam did not exit: close it and run this again")
        time.sleep(2)
        restart = True
    exe_path = os.path.abspath(a.exe) if a.exe else os.path.join(ROOT, "play", "breakout.exe")
    if not os.path.exists(exe_path):
        sys.exit(f"{exe_path} missing" + ("" if a.exe else ": run tools/publish_build.py first"))
    exe = f'"{exe_path}"'
    start = (os.path.abspath(a.start) if a.start else ROOT) + os.sep   # unquoted, as Steam's own entries
    appid = shortcut_appid(exe, a.name)

    steam = steam_dir()
    cfg = os.path.join(steam, "userdata", steam_user(steam), "config")
    vdf = os.path.join(cfg, "shortcuts.vdf")
    root = {"shortcuts": {}}
    if os.path.exists(vdf):
        data = open(vdf, "rb").read()
        root, _ = parse(data, 0)
        shutil.copy2(vdf, vdf + ".bak")
    shortcuts = root.setdefault("shortcuts", {})

    grid = os.path.join(cfg, "grid")
    os.makedirs(grid, exist_ok=True)
    icon = os.path.join(grid, f"{appid}_icon.png")
    entry = {
        "appid": ("i32", struct.unpack("<i", struct.pack("<I", appid))[0]),
        "AppName": a.name,
        "Exe": exe,
        "StartDir": start,
        "icon": icon,
        "ShortcutPath": "",
        "LaunchOptions": "",
        "IsHidden": ("i32", 0),
        "AllowDesktopConfig": ("i32", 1),
        "AllowOverlay": ("i32", 1),
        "OpenVR": ("i32", 0),
        "Devkit": ("i32", 0),
        "DevkitGameID": "",
        "DevkitOverrideAppID": ("i32", 0),
        "LastPlayTime": ("i32", 0),
        "FlatpakAppID": "",
        "sortas": "",
        "tags": {},
    }
    key = next((k for k, v in shortcuts.items() if isinstance(v, dict) and v.get("AppName") == a.name), None)
    if key is None:
        key = str(max([int(k) for k in shortcuts if k.isdigit()], default=-1) + 1)
        print(f"adding shortcut #{key}: {a.name}")
    else:
        old = shortcuts[key]
        entry["LastPlayTime"] = old.get("LastPlayTime", entry["LastPlayTime"])
        entry["tags"] = old.get("tags", {})
        print(f"updating shortcut #{key}: {a.name}")
    shortcuts[key] = entry
    with open(vdf, "wb") as f:
        f.write(dump(root))

    for src, dst in (("capsule.png", f"{appid}p.png"), ("wide.png", f"{appid}.png"), ("hero.png", f"{appid}_hero.png"),
                     ("logo.png", f"{appid}_logo.png"), ("icon.png", f"{appid}_icon.png")):
        shutil.copy2(os.path.join(a.art, src), os.path.join(grid, dst))
    with open(os.path.join(grid, f"{appid}.json"), "w") as f:      # the logo in the hero's upper left
        f.write('{"nVersion":1,"logoPosition":{"pinnedPosition":"UpperLeft","nWidthPct":24,"nHeightPct":47}}')
    print(f"app id {appid}; art in {grid}")
    if restart:
        print("starting Steam again")
        # a transient user service: outlives the terminal (or SSH session) this runs from
        if subprocess.run(["systemd-run", "--user", "--collect", "steam"], stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL).returncode:
            subprocess.Popen(["setsid", "steam"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                             stdin=subprocess.DEVNULL, start_new_session=True)


if __name__ == "__main__":
    main()
