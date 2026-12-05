"""Get a running build past the launcher dialogs: create a player "Test" if the first-run NEW
PLAYER dialog shows up, then press CONTINUE on the display settings dialog.

Usage: python -I tools/autostart.py [timeout_seconds] [--hard]   (finds breakout.exe by name)
--hard selects the HARDWARE renderer first.
"""
import ctypes
import ctypes.wintypes as wt
import subprocess
import sys
import time

u = ctypes.windll.user32
WM_SETTEXT, WM_COMMAND = 0x000C, 0x0111


def pid_of():
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq breakout.exe", "/FO", "CSV", "/NH"],
                         capture_output=True, text=True).stdout
    return int(out.split('","')[1]) if '","' in out else None


def windows(pid):
    found = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def cb(h, _):
        p = wt.DWORD()
        u.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid and u.IsWindowVisible(h):
            found.append(h)
        return True

    u.EnumWindows(cb, 0)
    return found


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    deadline = time.time() + (float(args[0]) if args else 60)
    acted, quiet = False, 0
    while time.time() < deadline:
        pid = pid_of()
        dialogs = [h for h in (windows(pid) if pid else []) if u.GetDlgItem(h, 1122) or u.GetDlgItem(h, 1029)]
        if not dialogs and acted:
            quiet += 1
            if quiet >= 6:
                return                                                     # no dialog for 3 s: in game
        else:
            quiet = 0
        for h in dialogs:
            if not u.IsWindowEnabled(h):
                continue
            if u.GetDlgItem(h, 1122):                                      # NEW PLAYER
                u.SendMessageW(u.GetDlgItem(h, 1122), WM_SETTEXT, 0, ctypes.c_wchar_p("Test"))
                u.PostMessageW(h, WM_COMMAND, 1123, 0)
                print("created player Test")
            else:                                                          # display settings
                if "--hard" in sys.argv:
                    u.SendMessageW(u.GetDlgItem(h, 1026), 0x00F5, 0, 0)    # BM_CLICK on HARDWARE
                    time.sleep(1)
                u.PostMessageW(h, WM_COMMAND, 1, 0)
                print("continue")
            acted = True
            time.sleep(2)
            break
        time.sleep(0.5)
    sys.exit("timed out")


if __name__ == "__main__":
    main()
