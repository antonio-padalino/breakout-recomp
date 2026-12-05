"""Capture a process's main window from the screen (what the user sees): python tools/screenshot.py PID out.png"""
import ctypes, ctypes.wintypes as wt, sys
from PIL import ImageGrab

u = ctypes.windll.user32
u.SetProcessDPIAware()
pid, out = int(sys.argv[1]), sys.argv[2]
found = []

@ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
def cb(h, l):
    p = wt.DWORD()
    u.GetWindowThreadProcessId(h, ctypes.byref(p))
    if p.value == pid and u.IsWindowVisible(h):
        found.append(h)
    return True

u.EnumWindows(cb, 0)
if not found:
    sys.exit("no visible window")
h = found[0]
r = wt.RECT()
u.GetClientRect(h, ctypes.byref(r))
pt = wt.POINT(0, 0)
u.ClientToScreen(h, ctypes.byref(pt))
ImageGrab.grab((pt.x, pt.y, pt.x + r.right, pt.y + r.bottom), all_screens=True).save(out)
print(out, r.right, "x", r.bottom)
