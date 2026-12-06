/* Linux build: the GDI subset the runtime uses - memory DCs, DIB sections (16-, 24- and 32-bit),
 * bitmaps loaded from BMP files, BitBlt/StretchBlt between them (the game copies its texture
 * pages onto DirectDraw surfaces this way), rectangular clipping, and
 * anti-aliased text (TextOutA/DrawTextA) for the F9 effects menu (post9.c), rasterized with
 * stb_truetype from a system font (Noto Sans or DejaVu Sans; RECOMP_FONT / RECOMP_FONT_BOLD
 * override). Handles are small integers, as the guest's GDI32 imports hand them to the game. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL2/SDL.h>
#include <windows.h>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"

#include "sdl_host.h"

#define GDI_BASE 0x00030000u
#define MAX_GDI 1024

typedef enum { G_FREE, G_DC, G_BITMAP, G_FONT, G_STOCK, G_RGN } GType;
typedef struct {
    GType type;
    union {
        struct { HGDIOBJ bitmap, font; COLORREF text, bk; int bkmode, clip; RECT cliprc; } dc;
        struct { int w, h, top_down, bpp, pitch; uint32_t mask[3]; uint8_t *bits; } bmp;
        RECT rgn;
        struct { int height, weight; } font;
        struct { int index; } stock;
    };
} GObj;

static GObj objs[MAX_GDI];

static HGDIOBJ new_obj(GType t, GObj **out) {
    for (int i = 0; i < MAX_GDI; i++)
        if (objs[i].type == G_FREE) {
            memset(&objs[i], 0, sizeof objs[i]);
            objs[i].type = t;
            *out = &objs[i];
            return (HGDIOBJ)(uintptr_t)(GDI_BASE + 4u * (unsigned)i);
        }
    *out = NULL;
    return NULL;
}

static GObj *obj_of(HGDIOBJ h, GType t) {
    uintptr_t v = (uintptr_t)h;
    if (v < GDI_BASE || (v - GDI_BASE) % 4 || (v - GDI_BASE) / 4 >= MAX_GDI) return NULL;
    GObj *o = &objs[(v - GDI_BASE) / 4];
    return o->type != G_FREE && (t == G_FREE || o->type == t) ? o : NULL;
}

/* ------------------------------------------------------------------ fonts */

typedef struct { int loaded; stbtt_fontinfo info; unsigned char *data; } FontFile;
static FontFile regular, bold;

static void load_font(FontFile *f, int want_bold) {
    if (f->loaded) return;
    f->loaded = -1;
    const char *env = getenv(want_bold ? "RECOMP_FONT_BOLD" : "RECOMP_FONT");
    static const char *REG[] = {
        "/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/google-noto/NotoSans-Regular.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/liberation/LiberationSans-Regular.ttf", NULL};
    static const char *BOLD[] = {
        "/usr/share/fonts/noto/NotoSans-SemiBold.ttf", "/usr/share/fonts/noto/NotoSans-Bold.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf", "/usr/share/fonts/google-noto/NotoSans-Bold.ttf",
        "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf", "/usr/share/fonts/liberation/LiberationSans-Bold.ttf", NULL};
    const char *const *list = want_bold ? BOLD : REG;
    for (int i = -1; i < 0 || list[i]; i++) {
        const char *path = i < 0 ? env : list[i];
        if (!path) continue;
        FILE *fp = fopen(path, "rb");
        if (!fp) continue;
        fseek(fp, 0, SEEK_END);
        long n = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        f->data = malloc((size_t)n);
        if (fread(f->data, 1, (size_t)n, fp) == (size_t)n &&
            stbtt_InitFont(&f->info, f->data, stbtt_GetFontOffsetForIndex(f->data, 0))) {
            fclose(fp);
            f->loaded = 1;
            fprintf(stderr, "[gdi] font %s\n", path);
            return;
        }
        fclose(fp);
        free(f->data);
        f->data = NULL;
    }
    if (want_bold) { load_font(&regular, 0); if (regular.loaded > 0) { *f = regular; return; } }
    fprintf(stderr, "[gdi] no TrueType font found: menu text will be blank (set RECOMP_FONT)\n");
}

static stbtt_fontinfo *font_info(int weight) {
    FontFile *f = weight >= FW_SEMIBOLD ? &bold : &regular;
    load_font(f, weight >= FW_SEMIBOLD);
    return f->loaded > 0 ? &f->info : NULL;
}

static float font_scale(stbtt_fontinfo *fi, int height) {
    if (height < 0) return stbtt_ScaleForMappingEmToPixels(fi, (float)-height);
    return stbtt_ScaleForPixelHeight(fi, (float)(height ? height : 16));
}

/* --------------------------------------------------------------- objects */

HGDIOBJ GetStockObject(int i) {
    static HGDIOBJ stock[32];
    if (i < 0 || i >= 32) return NULL;
    if (!stock[i]) {
        GObj *o;
        stock[i] = new_obj(i == SYSTEM_FONT || i == DEFAULT_GUI_FONT ? G_FONT : G_STOCK, &o);
        if (o && o->type == G_FONT) { o->font.height = 16; o->font.weight = FW_NORMAL; }
        else if (o) o->stock.index = i;
    }
    return stock[i];
}

HDC CreateCompatibleDC(HDC dc) {
    (void)dc;
    GObj *o;
    HDC h = new_obj(G_DC, &o);
    if (o) { o->dc.text = 0; o->dc.bk = 0xFFFFFF; o->dc.bkmode = OPAQUE; o->dc.font = GetStockObject(SYSTEM_FONT); }
    return h;
}

HDC GetDC(HWND w) { (void)w; return CreateCompatibleDC(NULL); }
int ReleaseDC(HWND w, HDC dc) { (void)w; return DeleteDC(dc); }

BOOL DeleteDC(HDC dc) {
    GObj *o = obj_of(dc, G_DC);
    if (!o) return FALSE;
    o->type = G_FREE;
    return TRUE;
}

BOOL DeleteObject(HGDIOBJ h) {
    GObj *o = obj_of(h, G_FREE);
    if (!o || o->type == G_STOCK || o->type == G_DC) return FALSE;
    if (o->type == G_BITMAP) free(o->bmp.bits);
    o->type = G_FREE;
    return TRUE;
}

HGDIOBJ SelectObject(HDC dc, HGDIOBJ h) {
    GObj *d = obj_of(dc, G_DC), *o = obj_of(h, G_FREE);
    if (!d || !o) return NULL;
    HGDIOBJ old = NULL;
    if (o->type == G_BITMAP) { old = d->dc.bitmap; d->dc.bitmap = h; }
    else if (o->type == G_FONT) { old = d->dc.font; d->dc.font = h; }
    return old ? old : GetStockObject(NULL_BRUSH);
}

COLORREF SetBkColor(HDC dc, COLORREF c) {
    GObj *d = obj_of(dc, G_DC);
    if (!d) return 0;
    COLORREF old = d->dc.bk;
    d->dc.bk = c;
    return old;
}

int SetBkMode(HDC dc, int mode) {
    GObj *d = obj_of(dc, G_DC);
    if (!d) return 0;
    int old = d->dc.bkmode;
    d->dc.bkmode = mode;
    return old;
}

COLORREF SetTextColor(HDC dc, COLORREF c) {
    GObj *d = obj_of(dc, G_DC);
    if (!d) return 0;
    COLORREF old = d->dc.text;
    d->dc.text = c;
    return old;
}

HFONT CreateFontIndirectA(const LOGFONTA *lf) {
    GObj *o;
    HFONT h = new_obj(G_FONT, &o);
    if (o) { o->font.height = lf->lfHeight; o->font.weight = lf->lfWeight ? lf->lfWeight : FW_NORMAL; }
    return h;
}

HFONT CreateFontA(int h, int w, int esc, int orient, int weight, DWORD italic, DWORD underline, DWORD strike,
                  DWORD charset, DWORD out_prec, DWORD clip_prec, DWORD quality, DWORD pitch, LPCSTR face) {
    LOGFONTA lf = {0};
    lf.lfHeight = h;
    lf.lfWeight = weight;
    (void)w; (void)esc; (void)orient; (void)italic; (void)underline; (void)strike; (void)charset;
    (void)out_prec; (void)clip_prec; (void)quality; (void)pitch; (void)face;
    return CreateFontIndirectA(&lf);
}

static HBITMAP new_bitmap(int w, int h, int top_down, int bpp, const uint32_t *masks) {
    GObj *o;
    HBITMAP hb = new_obj(G_BITMAP, &o);
    if (!o) return NULL;
    o->bmp.w = w;
    o->bmp.h = h;
    o->bmp.top_down = top_down;
    o->bmp.bpp = bpp;
    o->bmp.pitch = ((w * bpp + 31) / 32) * 4;
    if (bpp == 16) {
        o->bmp.mask[0] = masks ? masks[0] : 0x7C00;
        o->bmp.mask[1] = masks ? masks[1] : 0x03E0;
        o->bmp.mask[2] = masks ? masks[2] : 0x001F;
    }
    o->bmp.bits = calloc((size_t)o->bmp.pitch, (size_t)h);
    return hb;
}

HBITMAP CreateDIBSection(HDC dc, const BITMAPINFO *bi, UINT usage, void **bits, HANDLE section, DWORD offset) {
    (void)dc; (void)usage; (void)section; (void)offset;
    int bpp = bi->bmiHeader.biBitCount;
    if (bpp != 16 && bpp != 24 && bpp != 32) { if (bits) *bits = NULL; return NULL; }
    const uint32_t *masks = bi->bmiHeader.biCompression == BI_BITFIELDS ? (const uint32_t *)bi->bmiColors : NULL;
    HBITMAP h = new_bitmap(bi->bmiHeader.biWidth, abs(bi->bmiHeader.biHeight), bi->bmiHeader.biHeight < 0, bpp, masks);
    GObj *o = obj_of(h, G_BITMAP);
    if (bits) *bits = o ? o->bmp.bits : NULL;
    return h;
}

HBITMAP CreateCompatibleBitmap(HDC dc, int w, int h) { (void)dc; return new_bitmap(w, h, 1, 32, NULL); }

/* a .bmp file (8-, 24- or 32-bit, uncompressed) as a bitmap of the same depth (8-bit: 32) */
HANDLE gdi_load_bmp_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc((size_t)n);
    HBITMAP hb = NULL;
    if (n > 54 && fread(d, 1, (size_t)n, f) == (size_t)n && d[0] == 'B' && d[1] == 'M') {
        uint32_t off = *(uint32_t *)(d + 10), hs = *(uint32_t *)(d + 14);
        int32_t w = *(int32_t *)(d + 18), h = *(int32_t *)(d + 22);
        int bpp = *(uint16_t *)(d + 28);
        uint32_t comp = *(uint32_t *)(d + 30), ncol = *(uint32_t *)(d + 46);
        int ah = h < 0 ? -h : h, spitch = ((w * bpp + 31) / 32) * 4;
        if (comp == 0 && (bpp == 8 || bpp == 24 || bpp == 32) && off + (uint64_t)spitch * ah <= (uint64_t)n) {
            hb = new_bitmap(w, ah, h < 0, bpp == 8 ? 32 : bpp, NULL);
            GObj *o = obj_of(hb, G_BITMAP);
            for (int y = 0; o && y < ah; y++) {
                const uint8_t *src = d + off + (size_t)y * spitch;
                uint8_t *dst = o->bmp.bits + (size_t)y * o->bmp.pitch;
                if (bpp != 8) { memcpy(dst, src, (size_t)spitch); continue; }
                const uint8_t *pal = d + 14 + hs;
                for (int x = 0; x < w; x++) {
                    unsigned k = src[x];
                    if (ncol && k >= ncol) k = 0;
                    memcpy(dst + 4 * x, pal + 4 * k, 3);
                    dst[4 * x + 3] = 0;
                }
            }
        }
    }
    free(d);
    fclose(f);
    return hb;
}

BOOL GdiFlush(void) { return TRUE; }

int GetDeviceCaps(HDC dc, int idx) {
    (void)dc;
    switch (idx) {
    case BITSPIXEL: return 32;
    case PLANES: return 1;
    case HORZRES: return GetSystemMetrics(SM_CXSCREEN);
    case VERTRES: return GetSystemMetrics(SM_CYSCREEN);
    case LOGPIXELSX: case LOGPIXELSY: return 96;
    case VREFRESH: {
        SDL_DisplayMode m;
        return SDL_WasInit(SDL_INIT_VIDEO) && !SDL_GetCurrentDisplayMode(0, &m) && m.refresh_rate ? m.refresh_rate : 60;
    }
    default: return 0;
    }
}

/* ------------------------------------------------------------------- text */

typedef struct { GObj *bmp; stbtt_fontinfo *fi; float scale; int ascent, line; } TextCtx;

static int text_ctx(HDC dc, TextCtx *t, GObj **d) {
    *d = obj_of(dc, G_DC);
    if (!*d) return 0;
    GObj *f = obj_of((*d)->dc.font, G_FONT);
    t->bmp = obj_of((*d)->dc.bitmap, G_BITMAP);
    t->fi = font_info(f ? f->font.weight : FW_NORMAL);
    if (!t->fi) return 0;
    t->scale = font_scale(t->fi, f ? f->font.height : 16);
    int asc, desc, gap;
    stbtt_GetFontVMetrics(t->fi, &asc, &desc, &gap);
    t->ascent = (int)lroundf((float)asc * t->scale);
    t->line = (int)lroundf((float)(asc - desc) * t->scale);
    return 1;
}

static int text_width(const TextCtx *t, const char *s, int n) {
    float x = 0;
    for (int i = 0; i < n; i++) {
        int adv, lsb, cp = (uint8_t)s[i];
        stbtt_GetCodepointHMetrics(t->fi, cp, &adv, &lsb);
        x += (float)adv * t->scale;
        if (i + 1 < n) x += (float)stbtt_GetCodepointKernAdvance(t->fi, cp, (uint8_t)s[i + 1]) * t->scale;
    }
    return (int)ceilf(x);
}

/* pixels of a bitmap as 0x00RRGGBB */
static int mshift(uint32_t m) { int k = 0; while (m && !(m & 1)) { m >>= 1; k++; } return k; }
static int mbits(uint32_t m) { int k = 0; m >>= mshift(m); while (m & 1) { m >>= 1; k++; } return k; }

static uint8_t *pix(GObj *b, int x, int y) {
    int row = b->bmp.top_down ? y : b->bmp.h - 1 - y;
    return b->bmp.bits + (size_t)row * (size_t)b->bmp.pitch + (size_t)x * (size_t)(b->bmp.bpp / 8);
}

static uint32_t get_rgb(GObj *b, int x, int y) {
    uint8_t *p = pix(b, x, y);
    if (b->bmp.bpp == 16) {
        uint32_t v = *(uint16_t *)p, out = 0;
        for (int c = 0; c < 3; c++) {
            int sh = mshift(b->bmp.mask[c]), nb = mbits(b->bmp.mask[c]);
            uint32_t k = (v & b->bmp.mask[c]) >> sh;
            uint32_t max = nb ? (1u << nb) - 1 : 1;
            k = (k * 255 + max / 2) / max;
            out |= (k & 0xFF) << (16 - 8 * c);
        }
        return out;
    }
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;
}

static void set_rgb(GObj *b, int x, int y, uint32_t rgb) {
    uint8_t *p = pix(b, x, y);
    if (b->bmp.bpp == 16) {
        uint32_t v = 0;
        for (int c = 0; c < 3; c++) {
            int sh = mshift(b->bmp.mask[c]), nb = mbits(b->bmp.mask[c]);
            uint32_t k = (rgb >> (16 - 8 * c)) & 0xFF;
            v |= ((k >> (8 - nb)) << sh) & b->bmp.mask[c];
        }
        *(uint16_t *)p = (uint16_t)v;
        return;
    }
    p[0] = (uint8_t)rgb; p[1] = (uint8_t)(rgb >> 8); p[2] = (uint8_t)(rgb >> 16);
}

static int clipped(GObj *d, int x, int y) {
    return d && d->dc.clip && (x < d->dc.cliprc.left || x >= d->dc.cliprc.right || y < d->dc.cliprc.top ||
                               y >= d->dc.cliprc.bottom);
}

static GObj *cur_dc;          /* the DC being drawn into (for clipping in put) */

static void put(GObj *b, int x, int y, COLORREF c, int a) {
    if (!b || x < 0 || y < 0 || x >= b->bmp.w || y >= b->bmp.h || a <= 0 || clipped(cur_dc, x, y)) return;
    uint32_t old = get_rgb(b, x, y), out = 0;
    int rgb[3] = {GetRValue(c), GetGValue(c), GetBValue(c)};
    for (int k = 0; k < 3; k++) {
        int o = (int)(old >> (16 - 8 * k)) & 0xFF;
        out |= (uint32_t)((o * (255 - a) + rgb[k] * a + 127) / 255) << (16 - 8 * k);
    }
    set_rgb(b, x, y, out);
}

/* ------------------------------------------------------------------ blits */

BOOL StretchBlt(HDC dd, int x, int y, int w, int h, HDC sd, int sx, int sy, int sw, int sh, DWORD rop) {
    (void)rop;
    GObj *d = obj_of(dd, G_DC), *s = obj_of(sd, G_DC);
    GObj *db = d ? obj_of(d->dc.bitmap, G_BITMAP) : NULL, *sb = s ? obj_of(s->dc.bitmap, G_BITMAP) : NULL;
    if (!db || !sb || !w || !h || !sw || !sh) return FALSE;
    for (int j = 0; j < (h < 0 ? -h : h); j++) {
        int ty = y + j, fy = sy + (int)((long long)j * sh / h);
        if (ty < 0 || ty >= db->bmp.h || fy < 0 || fy >= sb->bmp.h) continue;
        for (int i = 0; i < (w < 0 ? -w : w); i++) {
            int tx = x + i, fx = sx + (int)((long long)i * sw / w);
            if (tx < 0 || tx >= db->bmp.w || fx < 0 || fx >= sb->bmp.w || clipped(d, tx, ty)) continue;
            set_rgb(db, tx, ty, get_rgb(sb, fx, fy));
        }
    }
    return TRUE;
}

BOOL BitBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, DWORD rop) {
    return StretchBlt(d, x, y, w, h, s, sx, sy, w, h, rop);
}

int StretchDIBits(HDC dd, int x, int y, int w, int h, int sx, int sy, int sw, int sh, const void *bits,
                  const BITMAPINFO *bi, UINT usage, DWORD rop) {
    (void)usage; (void)rop;
    HDC tmp = CreateCompatibleDC(NULL);
    void *mem;
    HBITMAP b = CreateDIBSection(tmp, bi, 0, &mem, NULL, 0);
    GObj *o = obj_of(b, G_BITMAP);
    if (!o) { DeleteDC(tmp); return 0; }
    memcpy(mem, bits, (size_t)o->bmp.pitch * (size_t)o->bmp.h);
    SelectObject(tmp, b);
    StretchBlt(dd, x, y, w, h, tmp, sx, sy, sw, sh, SRCCOPY);
    DeleteDC(tmp);
    DeleteObject(b);
    return h;
}

int SetStretchBltMode(HDC dc, int mode) { (void)dc; (void)mode; return COLORONCOLOR; }
BOOL SetBrushOrgEx(HDC dc, int x, int y, POINT *old) { (void)dc; (void)x; (void)y; if (old) old->x = old->y = 0; return TRUE; }

int FillRect(HDC dc, const RECT *r, HBRUSH br) {
    GObj *d = obj_of(dc, G_DC), *st = obj_of(br, G_STOCK);
    GObj *b = d ? obj_of(d->dc.bitmap, G_BITMAP) : NULL;
    if (!b) return 0;
    uint32_t rgb = st && st->stock.index == WHITE_BRUSH ? 0xFFFFFF : 0;
    for (int y = r->top > 0 ? r->top : 0; y < r->bottom && y < b->bmp.h; y++)
        for (int x = r->left > 0 ? r->left : 0; x < r->right && x < b->bmp.w; x++)
            if (!clipped(d, x, y)) set_rgb(b, x, y, rgb);
    return 1;
}

/* ---------------------------------------------------- regions, queries */

HRGN CreateRectRgn(int l, int t, int r, int b) {
    GObj *o;
    HRGN h = new_obj(G_RGN, &o);
    if (o) { o->rgn.left = l; o->rgn.top = t; o->rgn.right = r; o->rgn.bottom = b; }
    return h;
}

int OffsetRgn(HRGN h, int x, int y) {
    GObj *o = obj_of(h, G_RGN);
    if (!o) return 0;
    o->rgn.left += x; o->rgn.right += x; o->rgn.top += y; o->rgn.bottom += y;
    return 2;                                            /* SIMPLEREGION */
}

int SelectClipRgn(HDC dc, HRGN h) {
    GObj *d = obj_of(dc, G_DC), *o = obj_of(h, G_RGN);
    if (!d) return 0;
    d->dc.clip = o != NULL;
    if (o) d->dc.cliprc = o->rgn;
    return o ? 2 : 1;
}

UINT GetPaletteEntries(HPALETTE p, UINT start, UINT n, PALETTEENTRY *e) { (void)p; (void)start; (void)n; (void)e; return 0; }

DWORD GetObjectType(HGDIOBJ h) {
    GObj *o = obj_of(h, G_FREE);
    if (!o) return 0;
    switch (o->type) {
    case G_BITMAP: return OBJ_BITMAP;
    case G_FONT: return OBJ_FONT;
    case G_DC: return 10;                                /* OBJ_MEMDC */
    case G_RGN: return 8;                                /* OBJ_REGION */
    default: return 0;
    }
}

int GetObjectA(HGDIOBJ h, int n, void *out) {
    GObj *o = obj_of(h, G_BITMAP);
    if (!o || n < (int)sizeof(BITMAP)) return 0;
    BITMAP bm = {0, o->bmp.w, o->bmp.h, o->bmp.pitch, 1, (WORD)o->bmp.bpp, o->bmp.bits};
    memcpy(out, &bm, sizeof bm);
    return (int)sizeof bm;
}

HGDIOBJ GetCurrentObject(HDC dc, UINT type) {
    GObj *d = obj_of(dc, G_DC);
    if (!d) return NULL;
    return type == OBJ_BITMAP ? d->dc.bitmap : type == OBJ_FONT ? d->dc.font : NULL;
}

static void draw(GObj *d, const TextCtx *t, int x, int y, const char *s, int n) {
    cur_dc = d;
    if (d->dc.bkmode == OPAQUE) {
        int w = text_width(t, s, n);
        for (int yy = 0; yy < t->line; yy++)
            for (int xx = 0; xx < w; xx++) put(t->bmp, x + xx, y + yy, d->dc.bk, 255);
    }
    float pen = (float)x;
    int base = y + t->ascent;
    for (int i = 0; i < n; i++) {
        int cp = (uint8_t)s[i], w, h, ox, oy, adv, lsb;
        float sub = pen - floorf(pen);
        unsigned char *g = stbtt_GetCodepointBitmapSubpixel(t->fi, t->scale, t->scale, sub, 0, cp, &w, &h, &ox, &oy);
        for (int gy = 0; g && gy < h; gy++)
            for (int gx = 0; gx < w; gx++) put(t->bmp, (int)floorf(pen) + ox + gx, base + oy + gy, d->dc.text, g[gy * w + gx]);
        stbtt_FreeBitmap(g, NULL);
        stbtt_GetCodepointHMetrics(t->fi, cp, &adv, &lsb);
        pen += (float)adv * t->scale;
        if (i + 1 < n) pen += (float)stbtt_GetCodepointKernAdvance(t->fi, cp, (uint8_t)s[i + 1]) * t->scale;
    }
}

BOOL TextOutA(HDC dc, int x, int y, LPCSTR s, int n) {
    GObj *d;
    TextCtx t;
    if (!text_ctx(dc, &t, &d)) return FALSE;
    draw(d, &t, x, y, s, n);
    return TRUE;
}

int DrawTextA(HDC dc, LPCSTR s, int n, LPRECT r, UINT format) {
    GObj *d;
    TextCtx t;
    if (!text_ctx(dc, &t, &d)) return 0;
    if (n < 0) n = (int)strlen(s);
    int w = text_width(&t, s, n);
    if (format & DT_CALCRECT) { r->right = r->left + w; r->bottom = r->top + t.line; return t.line; }
    int x = format & DT_RIGHT ? r->right - w : format & DT_CENTER ? (r->left + r->right - w) / 2 : r->left;
    int y = (format & DT_SINGLELINE) && (format & DT_VCENTER) ? (r->top + r->bottom - t.line) / 2
          : (format & DT_SINGLELINE) && (format & DT_BOTTOM) ? r->bottom - t.line : r->top;
    draw(d, &t, x, y, s, n);
    return t.line;
}
