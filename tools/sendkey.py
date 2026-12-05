"""Post a key press to the game window: python -I tools/sendkey.py VK [sys]   (e.g. 0x7A for F11)"""
import ctypes, ctypes.wintypes as wt, subprocess, sys
u = ctypes.windll.user32
out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq breakout.exe", "/FO", "CSV", "/NH"], capture_output=True, text=True).stdout
pid = int(out.split('","')[1])
hs = []
@ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
def cb(h, _):
    p = wt.DWORD(); u.GetWindowThreadProcessId(h, ctypes.byref(p))
    c = ctypes.create_string_buffer(64); u.GetClassNameA(h, c, 64)
    if p.value == pid and c.value == b"Breakout": hs.append(h)
    return True
u.EnumWindows(cb, 0)
vk = int(sys.argv[1], 0)
down, up = (0x104, 0x105) if len(sys.argv) > 2 else (0x100, 0x101)
u.PostMessageW(hs[0], down, vk, 1 | (1 << 29 if len(sys.argv) > 2 else 0))
u.PostMessageW(hs[0], up, vk, 1 | (3 << 30))
print("sent", hex(vk))
