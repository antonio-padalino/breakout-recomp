/* Win32 imports first needed by Breakout: handle- and plain-struct-based calls passed through,
 * plus small emulations (hooks, DirectX setup, DirectPlay). */
#include <stdio.h>
#include <windows.h>

#include "com.h"

#define H(i) ((HWND)(uintptr_t)ARG(i))
#define U(x) ((uint32_t)(uintptr_t)(x))

/* ----------------------------------------------------------------- KERNEL32 */

IMPORT(KERNEL32, SetPriorityClass) { RETURN_STDCALL(2, 1); }      /* leave the host process alone */
IMPORT(KERNEL32, lstrlenA)  { RETURN_STDCALL(1, ARG(0) ? (uint32_t)strlen(gstr(ARG(0))) : 0); }
IMPORT(KERNEL32, lstrcmpiA) { RETURN_STDCALL(2, (uint32_t)lstrcmpiA(gstr(ARG(0)), gstr(ARG(1)))); }

/* GlobalAlloc: fixed memory only (GMEM_MOVEABLE handles would need GlobalLock emulation) */
IMPORT(KERNEL32, GlobalAlloc) {
    uint32_t flags = ARG(0), size = ARG(1);
    if (flags & GMEM_MOVEABLE) fatal(t_ctx, "GlobalAlloc(GMEM_MOVEABLE) not supported");
    uint32_t p = guest_alloc(size ? size : 1);
    if (p && (flags & GMEM_ZEROINIT)) memset(RAM + p, 0, size);
    RETURN_STDCALL(2, p);
}
IMPORT(KERNEL32, GlobalFree) { if (ARG(0)) guest_free(ARG(0)); RETURN_STDCALL(1, 0); }

/* ----------------------------------------------------------------- ADVAPI32 */
/* RegDeleteValueA lives in advapi32.c with the rest of the in-memory registry. */

/* ------------------------------------------------------------------- USER32 */

/* WH_KEYBOARD hook (0x460120) only swallows Tab/Esc/F4 so Windows does not act on them; the game
 * reads the keyboard through DirectInput. Not installed: a fake handle is enough. */
IMPORT(USER32, SetWindowsHookExA)   { RETURN_STDCALL(4, 0x00EE0001u); }
IMPORT(USER32, UnhookWindowsHookEx) { RETURN_STDCALL(1, 1); }
IMPORT(USER32, CallNextHookEx)      { RETURN_STDCALL(4, 0); }

IMPORT(USER32, ShowWindow)    { RETURN_STDCALL(2, ShowWindow(H(0), (int)ARG(1))); }
IMPORT(USER32, UpdateWindow)  { RETURN_STDCALL(1, UpdateWindow(H(0))); }
IMPORT(USER32, EnableWindow)  { RETURN_STDCALL(2, EnableWindow(H(0), ARG(1))); }
IMPORT(USER32, GetParent)     { RETURN_STDCALL(1, U(GetParent(H(0)))); }
IMPORT(USER32, GetDlgItem)    { RETURN_STDCALL(2, U(GetDlgItem(H(0), (int)ARG(1)))); }
IMPORT(USER32, GetCursor)     { RETURN_STDCALL(0, U(GetCursor())); }
IMPORT(USER32, KillTimer)     { RETURN_STDCALL(2, KillTimer(H(0), ARG(1))); }
IMPORT(USER32, GetWindowTextA) { RETURN_STDCALL(3, (uint32_t)GetWindowTextA(H(0), gstr(ARG(1)), (int)ARG(2))); }
IMPORT(USER32, SetDlgItemTextA) { RETURN_STDCALL(3, SetDlgItemTextA(H(0), (int)ARG(1), gstr(ARG(2)))); }
IMPORT(USER32, GetDlgItemTextA) {
    RETURN_STDCALL(4, GetDlgItemTextA(H(0), (int)ARG(1), gstr(ARG(2)), (int)ARG(3)));
}

/* SetTimer without a callback posts WM_TIMER, which reaches the guest window procedure */
IMPORT(USER32, SetTimer) {
    if (ARG(3)) fatal(t_ctx, "SetTimer with a TIMERPROC (%08X) not supported", ARG(3));
    RETURN_STDCALL(4, (uint32_t)SetTimer(H(0), ARG(1), ARG(2), NULL));
}

IMPORT(USER32, ClipCursor) { RETURN_STDCALL(1, ClipCursor(ARG(0) ? GP(0) : NULL)); }

IMPORT(USER32, SetWindowLongA) {
    int idx = (int)ARG(1);
    if (idx == GWLP_WNDPROC || idx == GWLP_HINSTANCE)
        fatal(t_ctx, "SetWindowLongA(%d) (guest pointer) not supported", idx);
    RETURN_STDCALL(3, (uint32_t)SetWindowLongA(H(0), idx, (LONG)ARG(2)));
}

IMPORT(USER32, GetMessageA) {
    MSG m;
    BOOL r = GetMessageA(&m, H(1), ARG(2), ARG(3));
    if (r != -1) {
        M32(ARG(0)) = U(m.hwnd); M32(ARG(0) + 4) = m.message; M32(ARG(0) + 8) = (uint32_t)m.wParam;
        M32(ARG(0) + 12) = (uint32_t)m.lParam; M32(ARG(0) + 16) = m.time;
        M32(ARG(0) + 20) = (uint32_t)m.pt.x; M32(ARG(0) + 24) = (uint32_t)m.pt.y;
    }
    RETURN_STDCALL(4, (uint32_t)r);
}

IMPORT(USER32, DrawTextA) {
    RETURN_STDCALL(5, (uint32_t)DrawTextA((HDC)(uintptr_t)ARG(0), gstr(ARG(1)), (int)ARG(2), GP(3), ARG(4)));
}

/* wsprintfA(buf, fmt, ...): cdecl; same conversions as wvsprintfA (user32.c) */
void imp_USER32_wvsprintfA(Ctx *c);
IMPORT(USER32, wsprintfA) {
    /* build a wvsprintfA call frame: [ret][buf][fmt][va_list -> the variadic args] */
    uint32_t buf = ARG(0), fmt = ARG(1), va = c->esp.d + 12;
    uint32_t sp = c->esp.d;
    c->esp.d -= 16;
    M32(c->esp.d) = 0; M32(c->esp.d + 4) = buf; M32(c->esp.d + 8) = fmt; M32(c->esp.d + 12) = va;
    imp_USER32_wvsprintfA(c);               /* pops its 16 bytes */
    c->esp.d = sp + 4;                      /* cdecl: caller cleans the arguments */
}

/* -------------------------------------------------------------------- GDI32 */

#define HD(i) ((HDC)(uintptr_t)ARG(i))
IMPORT(GDI32, BitBlt) {
    tex_note_blit(HD(5), (int)ARG(3), (int)ARG(4));       /* texture page loads (texkeys.c) */
    RETURN_STDCALL(9, BitBlt(HD(0), (int)ARG(1), (int)ARG(2), (int)ARG(3), (int)ARG(4), HD(5), (int)ARG(6),
                             (int)ARG(7), ARG(8)));
}
IMPORT(GDI32, StretchBlt) {
    RETURN_STDCALL(11, StretchBlt(HD(0), (int)ARG(1), (int)ARG(2), (int)ARG(3), (int)ARG(4), HD(5), (int)ARG(6),
                                  (int)ARG(7), (int)ARG(8), (int)ARG(9), ARG(10)));
}
IMPORT(GDI32, CreateRectRgn) { RETURN_STDCALL(4, U(CreateRectRgn((int)ARG(0), (int)ARG(1), (int)ARG(2), (int)ARG(3)))); }
IMPORT(GDI32, OffsetRgn)     { RETURN_STDCALL(3, (uint32_t)OffsetRgn((HRGN)(uintptr_t)ARG(0), (int)ARG(1), (int)ARG(2))); }
IMPORT(GDI32, SelectClipRgn) { RETURN_STDCALL(2, (uint32_t)SelectClipRgn(HD(0), (HRGN)(uintptr_t)ARG(1))); }
IMPORT(GDI32, GetPaletteEntries) {
    RETURN_STDCALL(4, GetPaletteEntries((HPALETTE)(uintptr_t)ARG(0), ARG(1), ARG(2), GP(3)));
}
/* GetObjectA: BITMAP has a pointer (bmBits) at the end: 24 bytes on 32-bit, 32 on 64-bit */
IMPORT(GDI32, GetObjectA) {
    HGDIOBJ h = (HGDIOBJ)(uintptr_t)ARG(0);
    if (GetObjectType(h) == OBJ_BITMAP && ARG(2)) {
        BITMAP bm;
        int r = GetObjectA(h, sizeof bm, &bm);
        if (r) {
            uint32_t g = ARG(2);
            M32(g) = (uint32_t)bm.bmType; M32(g + 4) = (uint32_t)bm.bmWidth; M32(g + 8) = (uint32_t)bm.bmHeight;
            M32(g + 12) = (uint32_t)bm.bmWidthBytes; M16(g + 16) = bm.bmPlanes; M16(g + 18) = bm.bmBitsPixel;
            M32(g + 20) = 0;                /* host bits are not in guest memory */
        }
        RETURN_STDCALL(3, r ? 24 : 0);
    }
    RETURN_STDCALL(3, (uint32_t)GetObjectA(h, (int)ARG(1), GP(2)));
}

/* --------------------------------------------------------------- DirectX misc */

/* DSETUP ordinal 3: DirectXSetupGetVersion(DWORD *version, DWORD *revision) -> DirectX 7.0a */
IMPORT(DSETUP, _3) {
    if (ARG(0)) M32(ARG(0)) = 0x00040007;
    if (ARG(1)) M32(ARG(1)) = 0x00000700;
    RETURN_STDCALL(2, 1);
}

/* DPLAYX ordinal 1: DirectPlayCreate(guid, ppDP, outer). Multiplayer is not emulated yet. */
IMPORT(DPLAYX, _1) {
    logf_("[dplay] DirectPlayCreate: not available\n");
    if (ARG(1)) M32(ARG(1)) = 0;
    RETURN_STDCALL(3, 0x80004005u /* DPERR_GENERIC */);
}

/* -------------------------------------------------------------------- OLE32 */

IMPORT(OLE32, CoInitialize) { RETURN_STDCALL(1, 0); }

uint32_t ds_create_for_guest(void);     /* dsound.c: a host DirectSound wrapped for the guest */

IMPORT(OLE32, CoCreateInstance) {
    /* clsid, outer, ctx, iid, ppv */
    static const GUID CLSID_DS = {0x47d4d946, 0x62e8, 0x11cf, {0x93, 0xbc, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
    const GUID *clsid = (const GUID *)(RAM + ARG(0));
    uint32_t ppv = ARG(4);
    if (IsEqualGUID(clsid, &CLSID_DS)) {
        uint32_t ds = ds_create_for_guest();
        M32(ppv) = ds;
        logf_("[ole32] CoCreateInstance(CLSID_DirectSound) -> %08X\n", ds);
        RETURN_STDCALL(5, ds ? 0 : 0x80004005u);
    }
    logf_("[ole32] CoCreateInstance({%08lX-...}) -> class not available\n", clsid->Data1);
    M32(ppv) = 0;
    RETURN_STDCALL(5, 0x80040111u /* CLASS_E_CLASSNOTAVAILABLE */);
}
