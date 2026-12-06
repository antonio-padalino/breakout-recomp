/* Linux build: the Win32 API the Breakout runtime needs beyond the Taz recomp's set
 * (runtime/linux/windows.h includes this at its end). GDI bitmaps and blits for the game's
 * texture loading (LoadImageA -> BitBlt onto DirectDraw surfaces), the dialogs (run headless:
 * runtime/linux/user32_host.c), the MCI CD player's waveOut output (winmm_sdl.c). */
#pragma once
#ifndef IDCANCEL
#define IDCANCEL 2
#endif

/* ---------------------------------------------------------------- constants */
#define VK_F10 0x79
#define VK_F11 0x7A
#define WM_KEYFIRST 0x0100
#define WM_KEYLAST 0x0109
#define WM_INITDIALOG 0x0110
#define WM_COMMAND 0x0111
#define WM_HSCROLL 0x0114
#define WM_VSCROLL 0x0115
#define WM_CTLCOLORMSGBOX 0x0132
#define WM_CTLCOLOREDIT 0x0133
#define WM_CTLCOLORLISTBOX 0x0134
#define WM_CTLCOLORBTN 0x0135
#define WM_CTLCOLORDLG 0x0136
#define WM_CTLCOLORSCROLLBAR 0x0137
#define WM_CTLCOLORSTATIC 0x0138
#define WM_GETTEXT 0x000D
#define WM_NOTIFY 0x004E
#define BN_CLICKED 0
#define EM_GETSEL 0x00B0
#define EM_GETRECT 0x00B2
#define EM_SETRECT 0x00B3
#define EM_GETLINE 0x00C4
#define EM_REPLACESEL 0x00C2
#define LB_ADDSTRING 0x0180
#define LB_INSERTSTRING 0x0181
#define LB_SELECTSTRING 0x018C
#define LB_DIR 0x018D
#define LB_FINDSTRING 0x018F
#define LB_GETTEXT 0x0189
#define LB_GETSELITEMS 0x0191
#define LB_GETITEMRECT 0x0198
#define LB_FINDSTRINGEXACT 0x01A2
#define CB_ADDSTRING 0x0143
#define CB_DIR 0x0145
#define CB_GETLBTEXT 0x0148
#define CB_INSERTSTRING 0x014A
#define CB_FINDSTRING 0x014C
#define CB_SELECTSTRING 0x014D
#define CB_GETDROPPEDCONTROLRECT 0x0152
#define CB_FINDSTRINGEXACT 0x0158
#define LOAD_LIBRARY_AS_DATAFILE 0x2
#define LOAD_LIBRARY_AS_IMAGE_RESOURCE 0x20
#define LR_LOADFROMFILE 0x10
#define LR_CREATEDIBSECTION 0x2000
#define IMAGE_BITMAP 0
#define BI_BITFIELDS 3
#define SRCCOPY 0x00CC0020
#define COLORONCOLOR 3
#define HALFTONE 4
#define OBJ_BITMAP 7
#define OBJ_FONT 6
#define GMEM_MOVEABLE 0x2
#define GMEM_ZEROINIT 0x40
#define REG_EXPAND_SZ 2
#define MOVEFILE_REPLACE_EXISTING 0x1
#ifndef STD_ERROR_HANDLE
#define STD_INPUT_HANDLE ((DWORD)-10)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define STD_ERROR_HANDLE ((DWORD)-12)
#endif
#define THREAD_PRIORITY_TIME_CRITICAL 15
/* winmm */
#define WAVE_MAPPER ((UINT)-1)
#define CALLBACK_EVENT 0x00050000
#define MMSYSERR_NOERROR 0
#define WHDR_DONE 0x1
#define WHDR_PREPARED 0x2
#define MCI_NOTIFY_SUCCESSFUL 0x1
#define MCI_NOTIFY_SUPERSEDED 0x2
#define MCI_NOTIFY_ABORTED 0x4
#define MCI_NOTIFY_FAILURE 0x8

/* -------------------------------------------------------------------- types */


typedef struct { LONG bmType, bmWidth, bmHeight, bmWidthBytes; WORD bmPlanes, bmBitsPixel; void *bmBits; } BITMAP;
typedef void *HWAVEOUT;
#ifndef WAVEFORMATEX_DEFINED
#define WAVEFORMATEX_DEFINED
#pragma pack(push, 1)
typedef struct {
    WORD wFormatTag, nChannels;
    DWORD nSamplesPerSec, nAvgBytesPerSec;
    WORD nBlockAlign, wBitsPerSample, cbSize;
} WAVEFORMATEX, *LPWAVEFORMATEX;
#pragma pack(pop)
typedef const WAVEFORMATEX *LPCWAVEFORMATEX;
#define WAVE_FORMAT_PCM 1
#endif
typedef struct wavehdr_tag {
    LPSTR lpData;
    DWORD dwBufferLength, dwBytesRecorded;
    DWORD_PTR dwUser;
    DWORD dwFlags, dwLoops;
    struct wavehdr_tag *lpNext;
    DWORD_PTR reserved;
} WAVEHDR;
typedef INT_PTR (*DLGPROC)(HWND, UINT, WPARAM, LPARAM);

/* ---------------------------------------------------------------- functions */
/* gdi32_host.c */
HBITMAP CreateCompatibleBitmap(HDC dc, int w, int h);
BOOL BitBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, DWORD rop);
BOOL StretchBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, int sw, int sh, DWORD rop);
int StretchDIBits(HDC d, int x, int y, int w, int h, int sx, int sy, int sw, int sh, const void *bits,
                  const BITMAPINFO *bi, UINT usage, DWORD rop);
int SetStretchBltMode(HDC dc, int mode);
BOOL SetBrushOrgEx(HDC dc, int x, int y, POINT *old);
int FillRect(HDC dc, const RECT *r, HBRUSH b);
HRGN CreateRectRgn(int l, int t, int r, int b);
int OffsetRgn(HRGN r, int x, int y);
int SelectClipRgn(HDC dc, HRGN r);
UINT GetPaletteEntries(HPALETTE p, UINT start, UINT n, PALETTEENTRY *e);
DWORD GetObjectType(HGDIOBJ h);
int GetObjectA(HGDIOBJ h, int n, void *out);
HGDIOBJ GetCurrentObject(HDC dc, UINT type);
HANDLE gdi_load_bmp_file(const char *path);
/* user32_host.c: dialogs run headless (no templates on Linux), see DialogBoxParamA there */
HANDLE LoadImageA(HINSTANCE h, LPCSTR name, UINT type, int cx, int cy, UINT flags);
INT_PTR DialogBoxParamA(HINSTANCE h, LPCSTR tmpl, HWND parent, DLGPROC proc, LPARAM lp);
BOOL EndDialog(HWND h, INT_PTR r);
HWND GetDlgItem(HWND h, int id);
BOOL SetDlgItemTextA(HWND h, int id, LPCSTR s);
UINT GetDlgItemTextA(HWND h, int id, LPSTR s, int n);
int GetWindowTextA(HWND h, LPSTR s, int n);
LRESULT SendMessageA(HWND h, UINT m, WPARAM wp, LPARAM lp);
BOOL CheckRadioButton(HWND h, int first, int last, int check);
SHORT GetAsyncKeyState(int vk);
BOOL EnableWindow(HWND h, BOOL e);
BOOL UpdateWindow(HWND h);
BOOL InvalidateRect(HWND h, const RECT *r, BOOL erase);
HCURSOR GetCursor(void);
UINT_PTR SetTimer(HWND h, UINT_PTR id, UINT ms, void *proc);
BOOL KillTimer(HWND h, UINT_PTR id);
BOOL ClipCursor(const RECT *r);
BOOL GetMessageA(LPMSG m, HWND h, UINT lo, UINT hi);
/* kernel32_host.c */
HANDLE GetStdHandle(DWORD n);
HANDLE GetCurrentThread(void);
BOOL MoveFileExA(LPCSTR from, LPCSTR to, DWORD flags);
int lstrcmpiA(LPCSTR a, LPCSTR b);
int _fseeki64(FILE *f, long long off, int whence);
/* winmm_sdl.c: waveOut on SDL audio (the CD music player in mci.c) */
UINT waveOutOpen(HWAVEOUT *out, UINT dev, const WAVEFORMATEX *wf, DWORD_PTR cb, DWORD_PTR inst, DWORD flags);
UINT waveOutPrepareHeader(HWAVEOUT h, WAVEHDR *hdr, UINT size);
UINT waveOutWrite(HWAVEOUT h, WAVEHDR *hdr, UINT size);
UINT waveOutReset(HWAVEOUT h);
UINT waveOutClose(HWAVEOUT h);
