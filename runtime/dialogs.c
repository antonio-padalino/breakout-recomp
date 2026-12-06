/* Win32 dialogs with guest dialog procedures, and resources from the game exe.
 *
 * The game exe is loaded into the host process as a resource-only module (LOAD_LIBRARY_AS_DATAFILE
 * works for a 32-bit PE in a 64-bit process), so Windows itself finds the dialog templates and the
 * bitmaps/icons that controls reference. Guest code passes its own hInstance (0x400000); calls
 * that take an hInstance swap in that module.
 *
 * Dialog procedures run through a host trampoline. Messages with plain values are forwarded;
 * WM_INITDIALOG's lParam is the guest's own DialogBoxParam argument. Messages that carry host
 * pointers (WM_NOTIFY, WM_DRAWITEM, ...) are not forwarded yet: the default handling applies.
 */
#include <stdio.h>
#include <windows.h>

#include "runtime.h"

#define GUEST_HINSTANCE 0x00400000u
#define MAX_DLGS 16

HMODULE game_resources(void) {
#ifndef _WIN32
    return (HMODULE)(uintptr_t)0x10000;    /* no PE resources on Linux: dialogs run headless */
#endif
    static HMODULE m;
    if (!m) {
        char full[MAX_PATH];
        GetFullPathNameA(g_exe_host_path, sizeof full, full, NULL);
        m = LoadLibraryExA(full, NULL, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
        if (!m) fatal(t_ctx, "cannot load resources from %s (error %lu)", full, GetLastError());
    }
    return m;
}

static HINSTANCE hinst_arg(uint32_t h) {
    return h == GUEST_HINSTANCE || h == 0 ? game_resources() : (HINSTANCE)(uintptr_t)h;
}

/* resource names: an integer ID below 0x10000, otherwise a guest string */
static LPCSTR res_name(uint32_t n) { return n < 0x10000 ? (LPCSTR)(uintptr_t)n : gstr(n); }

static struct { HWND hwnd; uint32_t proc; } dlgs[MAX_DLGS];
static uint32_t pending_proc;

static uint32_t dlg_proc_of(HWND h) {
    for (int i = 0; i < MAX_DLGS; i++)
        if (dlgs[i].hwnd == h) return dlgs[i].proc;
    return 0;
}

static void dlg_forget(HWND h) {
    for (int i = 0; i < MAX_DLGS; i++)
        if (dlgs[i].hwnd == h) dlgs[i].hwnd = NULL;
}

static int dlg_scalar(UINT m) {
    switch (m) {
    case WM_INITDIALOG: case WM_COMMAND: case WM_SYSCOMMAND: case WM_TIMER: case WM_CLOSE: case WM_DESTROY:
    case WM_SHOWWINDOW: case WM_ACTIVATE: case WM_SETFOCUS: case WM_KILLFOCUS: case WM_HSCROLL: case WM_VSCROLL:
    case WM_KEYDOWN: case WM_KEYUP: case WM_CHAR: case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_MOUSEMOVE:
    case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_PAINT: case WM_ENABLE: case WM_SIZE: case WM_MOVE:
    case WM_CTLCOLORMSGBOX: case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: case WM_CTLCOLORBTN:
    case WM_CTLCOLORDLG: case WM_CTLCOLORSCROLLBAR: case WM_CTLCOLORSTATIC:
        return 1;
    default:
        return m >= WM_USER && m < 0xC000;
    }
}

static INT_PTR CALLBACK host_dlgproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    uint32_t proc = dlg_proc_of(hwnd);
    if (!proc && pending_proc) {                   /* first message of a new dialog */
        for (int i = 0; i < MAX_DLGS; i++)
            if (!dlgs[i].hwnd) { dlgs[i].hwnd = hwnd; dlgs[i].proc = pending_proc; break; }
        proc = pending_proc;
        pending_proc = 0;
    }
    if (!proc) return FALSE;
    INT_PTR r = FALSE;
    if (dlg_scalar(msg)) {
        uint32_t args[4] = {(uint32_t)(uintptr_t)hwnd, msg, (uint32_t)wp, (uint32_t)lp};
        r = (INT_PTR)(int32_t)guest_call(t_ctx, proc, 4, args);
    }
    /* refresh: skip the launcher (settings.ini [launcher] skip = 1, the default) by pressing
     * CONTINUE once it is set up; hold Shift while starting to see it. Without a player profile,
     * CONTINUE opens the game's NEW PLAYER dialog as usual. */
    if (msg == WM_INITDIALOG && GetDlgItem(hwnd, 1029) && setting_int("launcher", "skip", 1) &&
        !(GetAsyncKeyState(VK_SHIFT) & 0x8000)) {
        static int skipped;
        if (!skipped++) {
            /* [display] hardware=1 (default): the Direct3D renderer, drawn at the window's resolution */
            int hard = setting_int("display", "hardware", 1);
            HWND radio = GetDlgItem(hwnd, hard ? 1026 : 1025);
            if (radio) {
                CheckRadioButton(hwnd, 1025, 1026, hard ? 1026 : 1025);
                PostMessageA(hwnd, WM_COMMAND, MAKEWPARAM(hard ? 1026 : 1025, BN_CLICKED), (LPARAM)radio);
            }
            PostMessageA(hwnd, WM_COMMAND, IDOK, 0);
        }
    }
    if (msg == WM_NCDESTROY) dlg_forget(hwnd);
    return r;
}

IMPORT(USER32, DialogBoxParamA) {
    /* hInstance, template, parent, dlgproc, initParam */
    pending_proc = ARG(3);
    logf_("[user32] DialogBoxParamA(\"%s\", proc %08X)\n", ARG(1) < 0x10000 ? "#id" : gstr(ARG(1)), ARG(3));
    INT_PTR r = DialogBoxParamA(hinst_arg(ARG(0)), res_name(ARG(1)), (HWND)(uintptr_t)ARG(2), host_dlgproc,
                                (LPARAM)ARG(4));
    pending_proc = 0;
    if (r == -1) logf_("[user32] DialogBoxParamA failed (error %lu)\n", GetLastError());
    logf_("[user32] dialog closed -> %d\n", (int)r);
    RETURN_STDCALL(5, (uint32_t)r);
}

IMPORT(USER32, EndDialog) { RETURN_STDCALL(2, EndDialog((HWND)(uintptr_t)ARG(0), (INT_PTR)(int32_t)ARG(1))); }

/* -------------------------------------------- messages carrying strings */

/* lParam is a string (in) or buffer (out) for these list/combo/edit messages */
static int string_lparam(UINT m) {
    switch (m) {
    case WM_SETTEXT: case WM_GETTEXT:
    case CB_ADDSTRING: case CB_INSERTSTRING: case CB_FINDSTRING: case CB_FINDSTRINGEXACT: case CB_SELECTSTRING:
    case CB_GETLBTEXT: case CB_DIR:
    case LB_ADDSTRING: case LB_INSERTSTRING: case LB_FINDSTRING: case LB_FINDSTRINGEXACT: case LB_SELECTSTRING:
    case LB_GETTEXT: case LB_DIR:
    case EM_REPLACESEL:
        return 1;
    default:
        return 0;
    }
}

static int pointer_lparam(UINT m) {         /* other pointer messages: refuse loudly */
    switch (m) {
    case EM_GETSEL: case EM_GETRECT: case EM_SETRECT: case EM_GETLINE: case LB_GETSELITEMS: case LB_GETITEMRECT:
    case CB_GETDROPPEDCONTROLRECT: case WM_NOTIFY:
        return 1;
    default:
        return 0;
    }
}

static LRESULT send_translated(HWND h, UINT m, uint32_t wp, uint32_t lp) {
    if (string_lparam(m) && lp) return SendMessageA(h, m, wp, (LPARAM)(RAM + lp));
    /* a NULL input string (the launcher adds names of missing save slots) crashes 64-bit user32 */
    if (string_lparam(m) && m != WM_GETTEXT && m != CB_GETLBTEXT && m != LB_GETTEXT)
        return SendMessageA(h, m, wp, (LPARAM)"");
    if (pointer_lparam(m)) fatal(t_ctx, "SendMessage(%04X) with a pointer argument not supported", m);
    return SendMessageA(h, m, wp, (LPARAM)(int32_t)lp);
}

IMPORT(USER32, SendMessageA) {
    RETURN_STDCALL(4, (uint32_t)send_translated((HWND)(uintptr_t)ARG(0), ARG(1), ARG(2), ARG(3)));
}

IMPORT(USER32, SendDlgItemMessageA) {
    HWND item = GetDlgItem((HWND)(uintptr_t)ARG(0), (int)ARG(1));
    RETURN_STDCALL(5, (uint32_t)send_translated(item, ARG(2), ARG(3), ARG(4)));
}

/* --------------------------------------------------------- resources */

IMPORT(USER32, LoadImageA) {
    /* hInstance, name, type, cx, cy, flags */
    uint32_t flags = ARG(5);
    HINSTANCE hi = (flags & LR_LOADFROMFILE) ? NULL : hinst_arg(ARG(0));
    char host[MAX_PATH * 2];
    LPCSTR name = res_name(ARG(1));
    if (flags & LR_LOADFROMFILE) {
        if (!vfs_host_path(gstr(ARG(1)), host, sizeof host)) RETURN_STDCALL(6, 0);
        name = host;
    }
    HANDLE h = LoadImageA(hi, name, ARG(2), (int)ARG(3), (int)ARG(4), flags);
    if (h && (flags & LR_LOADFROMFILE)) tex_note_bitmap(h, gstr(ARG(1)));
    logf_("[user32] LoadImageA(%s%s) -> %p\n", ARG(1) < 0x10000 ? "#" : "", ARG(1) < 0x10000 ? "" : gstr(ARG(1)),
          (void *)h);
    RETURN_STDCALL(6, (uint32_t)(uintptr_t)h);
}
