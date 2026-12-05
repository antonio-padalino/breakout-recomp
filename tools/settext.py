"""Set the text of a control in a process's visible dialog: python -I tools/settext.py PID CONTROL_ID TEXT"""
import ctypes
import ctypes.wintypes as wt
import sys

user32 = ctypes.windll.user32
WNDENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
pid, cid, text = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]


def cb(h, _):
    p = wt.DWORD()
    user32.GetWindowThreadProcessId(h, ctypes.byref(p))
    if p.value == pid and user32.IsWindowVisible(h) and user32.GetDlgItem(h, cid):
        user32.SetDlgItemTextW(h, cid, text)
        print("set", cid)
    return True


user32.EnumWindows(WNDENUMPROC(cb), 0)
