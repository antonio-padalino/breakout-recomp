"""Post WM_COMMAND(id) to the visible dialog of a process: python -I tools/click.py PID CONTROL_ID"""
import ctypes
import ctypes.wintypes as wt
import sys

user32 = ctypes.windll.user32
WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
pid, cid = int(sys.argv[1]), int(sys.argv[2])
found = []


def cb(h, _):
    p = wt.DWORD()
    user32.GetWindowThreadProcessId(h, ctypes.byref(p))
    if p.value == pid and user32.IsWindowVisible(h) and user32.GetDlgItem(h, cid):
        found.append(h)
    return True


user32.EnumWindows(WNDENUMPROC(cb), 0)
for h in found:
    user32.PostMessageW(h, 0x0111, cid, user32.GetDlgItem(h, cid))     # WM_COMMAND, BN_CLICKED
print(f"clicked {cid} in {len(found)} window(s)")
