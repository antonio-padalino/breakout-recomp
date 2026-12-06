/* Linux build: the host Win32 calls the Breakout runtime makes beyond the Taz recomp's set -
 * a few KERNEL32 bits, timers, and the game's dialogs.
 *
 * Dialogs run headless: Linux has no dialog templates (they are resources in the Windows exe),
 * so DialogBoxParamA makes an invisible dialog window, sends the guest's dialog procedure
 * WM_INITDIALOG and then delivers whatever is posted to it until EndDialog. The game's two
 * dialogs are the launcher, which dialogs.c presses CONTINUE on as on Windows, and NEW PLAYER on
 * the first start, which is answered with the name from settings.ini ([launcher] name, default
 * PLAYER): its edit control reads as that name, then OK is pressed. Controls keep the text set on
 * them, buttons their check state, list and combo boxes their entries, item data and selection. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include <SDL2/SDL.h>
#include <windows.h>

#include "sdl_host.h"

int setting_int(const char *section, const char *key, int def);
void setting_str(const char *section, const char *key, const char *def, char *out, size_t n);
int host_resolve_path(const char *in, char *out, size_t n);

/* ---------------------------------------------------------------- kernel32 */

HANDLE GetStdHandle(DWORD n) { return n == STD_ERROR_HANDLE ? (HANDLE)(uintptr_t)3 : (HANDLE)(uintptr_t)(n == STD_OUTPUT_HANDLE ? 2 : 1); }
HANDLE GetCurrentThread(void) { return (HANDLE)(intptr_t)-2; }
int lstrcmpiA(LPCSTR a, LPCSTR b) { return strcasecmp(a, b); }
int _fseeki64(FILE *f, long long off, int whence) { return fseeko(f, (off_t)off, whence); }

BOOL MoveFileExA(LPCSTR from, LPCSTR to, DWORD flags) {
    char a[1024], b[1024];
    host_resolve_path(from, a, sizeof a);
    host_resolve_path(to, b, sizeof b);
    if (!(flags & MOVEFILE_REPLACE_EXISTING) && access(b, F_OK) == 0) return FALSE;
    return rename(a, b) == 0;
}

/* ------------------------------------------------------------------ timers */

typedef struct { HWND h; UINT_PTR id; SDL_TimerID t; } Timer;
static Timer timers[16];

static Uint32 timer_cb(Uint32 ms, void *p) {
    Timer *t = p;
    PostMessageA(t->h, WM_TIMER, t->id, 0);
    return ms;
}

UINT_PTR SetTimer(HWND h, UINT_PTR id, UINT ms, void *proc) {
    (void)proc;
    KillTimer(h, id);
    for (int i = 0; i < 16; i++)
        if (!timers[i].t) {
            timers[i].h = h;
            timers[i].id = id;
            timers[i].t = SDL_AddTimer(ms ? ms : 1, timer_cb, &timers[i]);
            return id ? id : (UINT_PTR)(i + 1);
        }
    return 0;
}

BOOL KillTimer(HWND h, UINT_PTR id) {
    for (int i = 0; i < 16; i++)
        if (timers[i].t && timers[i].h == h && timers[i].id == id) { SDL_RemoveTimer(timers[i].t); timers[i].t = 0; return TRUE; }
    return FALSE;
}

/* ------------------------------------------------------------- user32 bits */

BOOL GetMessageA(LPMSG m, HWND h, UINT lo, UINT hi) {
    while (!PeekMessageA(m, h, lo, hi, PM_REMOVE)) SDL_Delay(1);
    return m->message != WM_QUIT;
}

SHORT GetAsyncKeyState(int vk) {
    int n;
    const Uint8 *k = SDL_GetKeyboardState(&n);
    int down = 0;
    switch (vk) {
    case VK_SHIFT: down = k[SDL_SCANCODE_LSHIFT] || k[SDL_SCANCODE_RSHIFT]; break;
    case VK_CONTROL: down = k[SDL_SCANCODE_LCTRL] || k[SDL_SCANCODE_RCTRL]; break;
    case VK_ESCAPE: down = k[SDL_SCANCODE_ESCAPE]; break;
    case VK_RETURN: down = k[SDL_SCANCODE_RETURN]; break;
    default: break;
    }
    return down ? (SHORT)0x8000 : 0;
}

BOOL EnableWindow(HWND h, BOOL e) { (void)h; (void)e; return FALSE; }
BOOL UpdateWindow(HWND h) { (void)h; return TRUE; }
BOOL InvalidateRect(HWND h, const RECT *r, BOOL erase) { (void)h; (void)r; (void)erase; return TRUE; }
HCURSOR GetCursor(void) { return NULL; }
BOOL ClipCursor(const RECT *r) { (void)r; return TRUE; }

HANDLE LoadImageA(HINSTANCE h, LPCSTR name, UINT type, int cx, int cy, UINT flags) {
    (void)h; (void)cx; (void)cy;
    if (type != IMAGE_BITMAP || !(flags & LR_LOADFROMFILE)) return NULL;     /* no exe resources here */
    return gdi_load_bmp_file(name);
}

/* ------------------------------------------------------- headless dialogs */

#define DLG_BASE 0x00028000u
#define MAX_DLGS 4
#define MAX_ITEMS 64

#define MAX_ENTRIES 32
typedef struct {
    int id, checked;
    char text[256];
    int count, cursel;                       /* list and combo boxes */
    char entry[MAX_ENTRIES][64];
    LPARAM data[MAX_ENTRIES];
} Item;
typedef struct { int used, ended; INT_PTR result; DLGPROC proc; Item items[MAX_ITEMS]; int nitems; } Dlg;
static Dlg dlgs[MAX_DLGS];

static Dlg *dlg_of(HWND h) {
    uintptr_t v = (uintptr_t)h;
    if (v < DLG_BASE || v >= DLG_BASE + MAX_DLGS * 0x100u) return NULL;
    Dlg *d = &dlgs[(v - DLG_BASE) / 0x100u];
    return d->used ? d : NULL;
}

/* controls: handles DLG_BASE + dialog * 0x100 + 1 + item index */
static char *item_text(HWND h, int id, int create) {
    Dlg *d = dlg_of(h);
    if (!d) return NULL;
    for (int i = 0; i < d->nitems; i++) if (d->items[i].id == id) return d->items[i].text;
    if (!create || d->nitems >= MAX_ITEMS) return NULL;
    d->items[d->nitems].id = id;
    memset(&d->items[d->nitems], 0, sizeof d->items[0]);
    d->items[d->nitems].id = id;
    d->items[d->nitems].cursel = -1;
    return d->items[d->nitems++].text;
}

INT_PTR DialogBoxParamA(HINSTANCE inst, LPCSTR tmpl, HWND parent, DLGPROC proc, LPARAM lp) {
    (void)inst; (void)parent;
    int k = 0;
    while (k < MAX_DLGS && dlgs[k].used) k++;
    if (k == MAX_DLGS) return -1;
    Dlg *d = &dlgs[k];
    memset(d, 0, sizeof *d);
    d->used = 1;
    d->proc = proc;
    HWND h = (HWND)(uintptr_t)(DLG_BASE + 0x100u * (unsigned)k);
    fprintf(stderr, "[dialog] #%u runs headless\n", (unsigned)(uintptr_t)tmpl);
    proc(h, WM_INITDIALOG, 0, lp);
    /* a dialog nobody answers within a few seconds (no launcher skip): OK, as its default button */
    Uint32 start = SDL_GetTicks(), pressed = 0;
    while (!d->ended) {
        MSG m;
        if (PeekMessageA(&m, h, 0, 0, PM_REMOVE)) { proc(h, m.message, m.wParam, m.lParam); continue; }
        if (!pressed && SDL_GetTicks() - start > 300) { pressed = 1; PostMessageA(h, WM_COMMAND, IDOK, 0); }
        if (SDL_GetTicks() - start > 10000) { fprintf(stderr, "[dialog] no answer: cancelled\n"); d->result = IDCANCEL; break; }
        SDL_Delay(1);
    }
    INT_PTR r = d->result;
    d->used = 0;
    fprintf(stderr, "[dialog] closed -> %d\n", (int)r);
    return r;
}

BOOL EndDialog(HWND h, INT_PTR r) {
    Dlg *d = dlg_of(h);
    if (!d) return FALSE;
    d->ended = 1;
    d->result = r;
    return TRUE;
}

HWND GetDlgItem(HWND h, int id) {
    Dlg *d = dlg_of(h);
    if (!d || !item_text(h, id, 1)) return NULL;
    for (int i = 0; i < d->nitems; i++)
        if (d->items[i].id == id) return (HWND)((uintptr_t)h + 1u + (unsigned)i);
    return NULL;
}

static HWND item_dialog(HWND item, int *id) {
    uintptr_t v = (uintptr_t)item;
    if (v < DLG_BASE || v >= DLG_BASE + MAX_DLGS * 0x100u || v % 0x100u == 0) return NULL;
    HWND dlg = (HWND)(v - v % 0x100u);
    Dlg *d = dlg_of(dlg);
    unsigned i = (unsigned)(v % 0x100u) - 1;
    if (!d || i >= (unsigned)d->nitems) return NULL;
    *id = d->items[i].id;
    return dlg;
}

BOOL SetDlgItemTextA(HWND h, int id, LPCSTR s) {
    char *t = item_text(h, id, 1);
    if (!t) return FALSE;
    snprintf(t, 256, "%s", s ? s : "");
    return TRUE;
}

UINT GetDlgItemTextA(HWND h, int id, LPSTR s, int n) {
    char *t = item_text(h, id, 1);
    if (!t || n <= 0) return 0;
    if (!t[0]) setting_str("launcher", "name", "PLAYER", t, 256);    /* the NEW PLAYER name box */
    snprintf(s, (size_t)n, "%s", t);
    return (UINT)strlen(s);
}

int GetWindowTextA(HWND h, LPSTR s, int n) {
    int id;
    HWND d = item_dialog(h, &id);
    if (!d) { if (n > 0) s[0] = 0; return 0; }
    return (int)GetDlgItemTextA(d, id, s, n);
}

/* buttons (check state), list boxes and combo boxes (entries with item data, the selection) */
static LRESULT item_message(Item *it, UINT m, WPARAM wp, LPARAM lp) {
    int k = (int)wp;
    switch (m) {
    case 0x00F0: return it->checked;                                    /* BM_GETCHECK */
    case 0x00F1: it->checked = (int)wp; return 0;                       /* BM_SETCHECK */
    case 0x0180: case 0x0143:                                           /* LB_/CB_ADDSTRING */
    case 0x0181: case 0x014A: {                                         /* LB_/CB_INSERTSTRING */
        if (it->count >= MAX_ENTRIES) return -1;
        int at = (m == 0x0181 || m == 0x014A) && k >= 0 && k < it->count ? k : it->count;
        memmove(it->entry[at + 1], it->entry[at], sizeof it->entry[0] * (size_t)(it->count - at));
        memmove(&it->data[at + 1], &it->data[at], sizeof it->data[0] * (size_t)(it->count - at));
        snprintf(it->entry[at], sizeof it->entry[0], "%s", lp ? (const char *)lp : "");
        it->data[at] = 0;
        it->count++;
        return at;
    }
    case 0x0184: case 0x014B: it->count = 0; it->cursel = -1; return 0; /* LB_/CB_RESETCONTENT */
    case 0x018B: case 0x0146: return it->count;                         /* LB_/CB_GETCOUNT */
    case 0x0186: case 0x014E:                                           /* LB_/CB_SETCURSEL */
        it->cursel = k >= 0 && k < it->count ? k : -1;
        return it->cursel;
    case 0x0188: case 0x0147: return it->cursel;                        /* LB_/CB_GETCURSEL */
    case 0x0189: case 0x0148:                                           /* LB_GETTEXT, CB_GETLBTEXT */
        if (k < 0 || k >= it->count) return -1;
        strcpy((char *)lp, it->entry[k]);
        return (LRESULT)strlen(it->entry[k]);
    case 0x018A: case 0x0149:                                           /* LB_/CB_GETTEXTLEN */
        return k >= 0 && k < it->count ? (LRESULT)strlen(it->entry[k]) : -1;
    case 0x0199: case 0x0150:                                           /* LB_/CB_GETITEMDATA */
        return k >= 0 && k < it->count ? it->data[k] : -1;
    case 0x019A: case 0x0151:                                           /* LB_/CB_SETITEMDATA */
        if (k < 0 || k >= it->count) return -1;
        it->data[k] = lp;
        return 1;
    case 0x018F: case 0x01A2: case 0x014C: case 0x0158:                 /* find (exact) string */
        for (int i = (k < 0 ? 0 : k + 1); i < it->count; i++)
            if (!strcasecmp(it->entry[i], (const char *)lp)) return i;
        return -1;
    default: return 0;
    }
}

LRESULT SendMessageA(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    int id;
    HWND d = item_dialog(h, &id);
    if (d) {
        if (m == WM_SETTEXT) return SetDlgItemTextA(d, id, (LPCSTR)lp);
        if (m == WM_GETTEXT) return (LRESULT)GetDlgItemTextA(d, id, (LPSTR)lp, (int)wp);
        Item *it = &dlg_of(d)->items[(uintptr_t)h % 0x100u - 1];
        return item_message(it, m, wp, lp);
    }
    if (dlg_of(h)) { Dlg *g = dlg_of(h); return g->proc(h, m, wp, lp); }
    WNDPROC proc = (WNDPROC)(uintptr_t)GetWindowLongA(h, GWLP_WNDPROC);    /* a real window */
    return proc ? proc(h, m, wp, lp) : 0;
}

BOOL CheckRadioButton(HWND h, int first, int last, int check) {
    for (int id = first; id <= last; id++) {
        HWND item = GetDlgItem(h, id);
        if (item) SendMessageA(item, 0x00F1, id == check, 0);
    }
    return TRUE;
}
