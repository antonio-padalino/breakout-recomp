/* DirectDraw 7, emulated (no host DirectDraw).
 *
 * Breakout renders in software (SRx.dll and its own MMX code) into DirectDraw surfaces, so the
 * whole API can live in guest memory: every surface's pixels are a guest allocation, Blt/BltFast
 * are done here, and the primary surface is presented to the game's window. This also leaves the
 * presentation free for the refresh (scaling, widescreen) since the guest never sees host objects.
 *
 * Objects: a guest object is 16 bytes, +0 vtable (native method addresses) +4 'DDEM' +8 index;
 * the index selects a DDObj here. Methods not implemented yet stop with their name.
 *
 * Display modes are not changed on the host: SetDisplayMode sizes the window instead.
 */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#include "runtime.h"

#define MAGIC 0x4D454444u      /* "DDEM" */

#define DD_OK               0
#define DDERR_GENERIC       0x80004005u
#define DDERR_INVALIDPARAMS 0x80070057u
#define DDERR_NOINTERFACE   0x80004002u
#define DDERR_UNSUPPORTED   0x80004001u
#define DDERR_NOTFOUND      0x887600FFu
#define DDERR_NOCLIPPERATTACHED 0x887600CDu
#define DDERR_NOPALETTEATTACHED 0x887600CFu
#define DDERR_NOCOLORKEY    0x887600D7u
#define DDERR_NOTLOCKED     0x887602A0u

/* DDSURFACEDESC2 offsets */
#define SD_SIZE 0
#define SD_FLAGS 4
#define SD_HEIGHT 8
#define SD_WIDTH 12
#define SD_PITCH 16
#define SD_BACKBUFFERCOUNT 20
#define SD_REFRESH 24
#define SD_SURFACE 36
#define SD_CKSRCBLT 64
#define SD_PIXELFORMAT 72
#define SD_CAPS 104
#define SD_BYTES 124

#define DDSD_CAPS 0x1
#define DDSD_HEIGHT 0x2
#define DDSD_WIDTH 0x4
#define DDSD_PITCH 0x8
#define DDSD_BACKBUFFERCOUNT 0x20
#define DDSD_LPSURFACE 0x800
#define DDSD_PIXELFORMAT 0x1000
#define DDSD_CKSRCBLT 0x10000
#define DDSD_REFRESHRATE 0x40000

#define DDSCAPS_BACKBUFFER 0x4
#define DDSCAPS_COMPLEX 0x8
#define DDSCAPS_FLIP 0x10
#define DDSCAPS_FRONTBUFFER 0x20
#define DDSCAPS_OFFSCREENPLAIN 0x40
#define DDSCAPS_PRIMARYSURFACE 0x200
#define DDSCAPS_SYSTEMMEMORY 0x800
#define DDSCAPS_TEXTURE 0x1000
#define DDSCAPS_3DDEVICE 0x2000
#define DDSCAPS_VIDEOMEMORY 0x4000
#define DDSCAPS_ZBUFFER 0x20000

#define DDPF_PALETTEINDEXED8 0x20
#define DDPF_RGB 0x40

#define DDBLT_COLORFILL 0x400
#define DDBLT_DDFX 0x800
#define DDBLT_KEYSRC 0x8000
#define DDBLT_KEYSRCOVERRIDE 0x10000
#define DDBLTFAST_SRCCOLORKEY 0x1
#define DDBLTFAST_DESTCOLORKEY 0x2

#define DDCKEY_SRCBLT 0x8

typedef enum { O_DD, O_SURFACE, O_CLIPPER, O_PALETTE } ObjType;
typedef struct Impl { const char *name; GuestFn fn; } Impl;

typedef struct {
    uint32_t bpp, flags, rmask, gmask, bmask, amask;
} PixFmt;

typedef struct DDObj {
    ObjType type;
    int refs;
    uint32_t guest;                 /* guest object address */
    /* surface */
    uint32_t w, h, pitch, caps, mem;
    int client_mem;                  /* mem belongs to the game (DDSD_LPSURFACE) */
    PixFmt pf;
    int has_ck;
    uint32_t ck_lo, ck_hi;
    int back;                       /* attached back buffer (object index), or -1 */
    int clipper, palette;           /* object index, or -1 */
    int locked;
    HDC dc; HBITMAP dib; void *dib_bits; HGDIOBJ dc_old;
    uint32_t gen;                   /* bumped on every CPU write (texture uploads follow it) */
    void *gpu; uint32_t gpu_gen;    /* Direct3D 9 texture twin (d3d7.c) */
    int gpu_rt, gpu_newer, lock_ro; /* GPU render target: contents newer on the GPU */
    uint8_t *shadow;                /* GPU render target: pixels when CPU access began */
    char key[40];                   /* texture page file (texkeys.c), for HD replacements */
    uint32_t key_gen; int key_dead; /* contents when first drawn; changed later = not the file's */
    /* clipper */
    HWND hwnd;
    /* palette */
    uint32_t entries[256];
} DDObj;

#define MAX_OBJ 4096
static DDObj objs[MAX_OBJ];

/* RECOMP_D3D_STATS=1: count calls per method, logged every 600 frames (for bring-up) */
static struct { const char *name; unsigned n; } cnts[160];
static int stats_on = -1;
static void cnt(const char *name) {
    if (stats_on < 0) stats_on = getenv("RECOMP_D3D_STATS") != NULL;
    if (!stats_on) return;
    for (int i = 0; i < 160; i++) {
        if (cnts[i].name == name || !cnts[i].name) { cnts[i].name = name; cnts[i].n++; return; }
    }
}
static void cnt_dump(void) {
    if (stats_on <= 0) return;
    logf_("[stats]");
    for (int i = 0; i < 160 && cnts[i].name; i++) if (cnts[i].n) { logf_(" %s=%u", cnts[i].name, cnts[i].n); cnts[i].n = 0; }
    logf_("\n");
}
static int nobj;
static uint32_t vt_dd, vt_surf, vt_clip, vt_pal;

static HWND g_hwnd;                 /* from SetCooperativeLevel */
static uint32_t mode_w = 640, mode_h = 480, mode_bpp = 16;
static int primary = -1;            /* object index of the primary surface */

volatile uint32_t g_frame;

/* ------------------------------------------------------------------- objects */

static int new_obj(ObjType t) {
    int i = 0;
    while (i < nobj && objs[i].refs > 0) i++;
    if (i == MAX_OBJ) fatal(t_ctx, "DirectDraw: too many objects");
    if (i == nobj) nobj++;
    DDObj *o = &objs[i];
    uint32_t g = o->guest;
    memset(o, 0, sizeof *o);
    o->type = t; o->refs = 1; o->back = o->clipper = o->palette = -1;
    if (!g) g = guest_alloc(16);    /* guest objects are reused with their slot */
    o->guest = g;
    uint32_t vt = t == O_DD ? vt_dd : t == O_SURFACE ? vt_surf : t == O_CLIPPER ? vt_clip : vt_pal;
    M32(g) = vt; M32(g + 4) = MAGIC; M32(g + 8) = (uint32_t)i;
    return i;
}

static DDObj *obj(Ctx *c, uint32_t g, ObjType t) {
    if (!g || M32(g + 4) != MAGIC || M32(g + 8) >= (uint32_t)nobj || objs[M32(g + 8)].type != t)
        fatal(c, "DirectDraw: %08X is not a valid object", g);
    return &objs[M32(g + 8)];
}
static int idx_of(uint32_t g) { return g && M32(g + 4) == MAGIC ? (int)M32(g + 8) : -1; }

#define SELF(t) DDObj *self = obj(c, ARG(0), t)

static void release_obj(DDObj *o);
static void seen(const char *what, uint32_t a, uint32_t b);
static void cpu_begin(DDObj *s);
static void cpu_end(DDObj *s);
static void cpu_read(DDObj *s);

/* d3d7.c: the hardware renderer on Direct3D 9 */
typedef struct G7Fmt { int bpp; uint32_t r, g, b, a; } G7Fmt;
int g7_ready(void);
int g7_begin(HWND hwnd, int cw, int ch, int game_w, int game_h, int want_w, int want_h);
void g7_render_state(uint32_t st, uint32_t v);
void g7_stage_state(uint32_t stage, uint32_t type, uint32_t v);
void g7_texture(int stage, void **twin, uint32_t *twin_gen, uint32_t gen, const uint8_t *px, int w, int h, int pitch,
                G7Fmt f, const char *key);
void g7_free_texture(void **twin);
void g7_scene(int begin);
void g7_viewport(const uint32_t vp[6]);
void g7_clear(uint32_t n, const int32_t *rects, uint32_t flags, uint32_t argb);
void g7_draw(uint32_t type, uint32_t fvf, const uint8_t *verts, uint32_t nverts, const uint16_t *idx, uint32_t nidx);
int g7_readback(uint8_t *dst, int pitch, G7Fmt f);
void g7_overlay(const uint8_t *now, const uint8_t *before, int pitch, G7Fmt f);
int g7_present(HWND hwnd, int cw, int ch, RECT dst);
int g7_dump(const char *path);

static void m_AddRef(Ctx *c) {
    DDObj *o = &objs[idx_of(ARG(0))];
    RETURN_STDCALL(1, ++o->refs);
}

static void m_Release(Ctx *c) {
    int i = idx_of(ARG(0));
    if (i < 0) fatal(c, "DirectDraw: Release of %08X", ARG(0));
    DDObj *o = &objs[i];
    int r = --o->refs;
    if (r == 0) release_obj(o);
    RETURN_STDCALL(1, r > 0 ? r : 0);
}

static void priv_forget(int o);
static void release_obj(DDObj *o) {
    priv_forget((int)(o - objs));
    if (o->type == O_SURFACE) {
        if (o->back >= 0 && objs[o->back].refs > 0) { objs[o->back].refs = 1; release_obj(&objs[o->back]); objs[o->back].refs = 0; }
        if (o->mem && !o->client_mem) guest_free(o->mem);
        o->client_mem = 0;
        if (o->dib) DeleteObject(o->dib);
        if (o->dc) DeleteDC(o->dc);
        g7_free_texture(&o->gpu);
        free(o->shadow); o->shadow = NULL;
        o->gpu_rt = 0;
        if (o - objs == primary) primary = -1;
        o->mem = 0;
    }
    o->refs = 0;
}

static const GUID IID_DD7    = {0x15e65ec0, 0x3b9c, 0x11d2, {0xb9, 0x2f, 0x00, 0x60, 0x97, 0x97, 0xea, 0x5b}};
static const GUID IID_DDS7   = {0x06675a80, 0x3b9b, 0x11d2, {0xb9, 0x2f, 0x00, 0x60, 0x97, 0x97, 0xea, 0x5b}};
static const GUID IID_UNK    = {0x00000000, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

static const GUID IID_D3D7   = {0xf5049e77, 0x4861, 0x11d2, {0xa4, 0x07, 0x00, 0xa0, 0xc9, 0x06, 0x29, 0xa8}};
static uint32_t d3d7_object(void);

static void m_QueryInterface(Ctx *c) {
    int i = idx_of(ARG(0));
    const GUID *iid = (const GUID *)(RAM + ARG(1));
    DDObj *o = &objs[i];
    if (o->type == O_DD && IsEqualGUID(iid, &IID_D3D7)) {   /* D3DX enumerates through it */
        M32(ARG(2)) = d3d7_object();
        RETURN_STDCALL(3, DD_OK);
    }
    int ok = IsEqualGUID(iid, &IID_UNK) || (o->type == O_DD && IsEqualGUID(iid, &IID_DD7)) ||
             (o->type == O_SURFACE && IsEqualGUID(iid, &IID_DDS7));
    if (ok) { o->refs++; M32(ARG(2)) = ARG(0); RETURN_STDCALL(3, DD_OK); }
    logf_("[ddraw] QueryInterface({%08lX-%04X-%04X-...}) on object %d: no interface\n", iid->Data1, iid->Data2,
          iid->Data3, i);
    M32(ARG(2)) = 0;
    RETURN_STDCALL(3, DDERR_NOINTERFACE);
}

/* ------------------------------------------------------------- pixel formats */

static PixFmt fmt_for_bpp(uint32_t bpp) {
    switch (bpp) {
    case 8:  return (PixFmt){8, DDPF_RGB | DDPF_PALETTEINDEXED8, 0, 0, 0, 0};
    case 16: return (PixFmt){16, DDPF_RGB, 0xF800, 0x07E0, 0x001F, 0};
    case 24: return (PixFmt){24, DDPF_RGB, 0xFF0000, 0xFF00, 0xFF, 0};
    default: return (PixFmt){32, DDPF_RGB, 0xFF0000, 0xFF00, 0xFF, 0};
    }
}

static void write_pf(uint32_t g, const PixFmt *pf) {
    memset(RAM + g, 0, 32);
    M32(g) = 32; M32(g + 4) = pf->flags; M32(g + 12) = pf->bpp;
    M32(g + 16) = pf->rmask; M32(g + 20) = pf->gmask; M32(g + 24) = pf->bmask; M32(g + 28) = pf->amask;
}

static PixFmt read_pf(uint32_t g) {
    PixFmt pf = {M32(g + 12), M32(g + 4), M32(g + 16), M32(g + 20), M32(g + 24), M32(g + 28)};
    if (!pf.bpp) pf = fmt_for_bpp(mode_bpp);
    return pf;
}

static void write_desc(uint32_t g, const DDObj *s) {
    memset(RAM + g + 4, 0, SD_BYTES - 4);
    M32(g + SD_SIZE) = SD_BYTES;
    M32(g + SD_FLAGS) = DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PITCH | DDSD_PIXELFORMAT |
                        (s->has_ck ? DDSD_CKSRCBLT : 0);
    M32(g + SD_HEIGHT) = s->h; M32(g + SD_WIDTH) = s->w; M32(g + SD_PITCH) = s->pitch;
    if (s->has_ck) { M32(g + SD_CKSRCBLT) = s->ck_lo; M32(g + SD_CKSRCBLT + 4) = s->ck_hi; }
    write_pf(g + SD_PIXELFORMAT, &s->pf);
    M32(g + SD_CAPS) = s->caps;
}

/* ------------------------------------------------------------------ surfaces */

static int make_surface(uint32_t w, uint32_t h, PixFmt pf, uint32_t caps) {
    int i = new_obj(O_SURFACE);
    DDObj *s = &objs[i];
    s->w = w; s->h = h; s->pf = pf; s->caps = caps;
    s->pitch = ((w * (pf.bpp / 8)) + 7) & ~7u;
    s->mem = guest_alloc(s->pitch * h + 16);
    memset(RAM + s->mem, 0, s->pitch * h);
    s->gen = 1;
    return i;
}

static void present(void);
static void present_frame(void);

/* clip a blit rectangle pair to both surfaces (no scaling) */
typedef struct { int32_t l, t, r, b; } Rect;

static Rect rect_arg(uint32_t g, const DDObj *s) {
    if (!g) return (Rect){0, 0, (int32_t)s->w, (int32_t)s->h};
    return (Rect){(int32_t)M32(g), (int32_t)M32(g + 4), (int32_t)M32(g + 8), (int32_t)M32(g + 12)};
}

static inline uint32_t px_get(const uint8_t *p, uint32_t bpp) {
    switch (bpp) {
    case 8: return *p;
    case 16: return *(const uint16_t *)p;
    case 24: return p[0] | p[1] << 8 | p[2] << 16;
    default: return *(const uint32_t *)p;
    }
}
static inline void px_put(uint8_t *p, uint32_t bpp, uint32_t v) {
    switch (bpp) {
    case 8: *p = (uint8_t)v; break;
    case 16: *(uint16_t *)p = (uint16_t)v; break;
    case 24: p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); break;
    default: *(uint32_t *)p = v; break;
    }
}

/* copy src rect -> dst rect, stretching with nearest neighbour if the sizes differ */
static void blit(DDObj *d, Rect dr, DDObj *s, Rect sr, int keyed, uint32_t klo, uint32_t khi) {
    int32_t dw = dr.r - dr.l, dh = dr.b - dr.t, sw = sr.r - sr.l, sh = sr.b - sr.t;
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;
    d->gen++;
    uint32_t bpp = d->pf.bpp, B = bpp / 8;
    if (s->pf.bpp != bpp) {
        static int warned;
        if (!warned++) logf_("[ddraw] blit between %u and %u bpp surfaces skipped\n", s->pf.bpp, bpp);
        return;
    }
    int same = dw == sw && dh == sh;
    for (int32_t y = 0; y < dh; y++) {
        int32_t dy = dr.t + y;
        if (dy < 0 || dy >= (int32_t)d->h) continue;
        int32_t sy = sr.t + (same ? y : (int32_t)((int64_t)y * sh / dh));
        if (sy < 0 || sy >= (int32_t)s->h) continue;
        uint8_t *drow = RAM + d->mem + (uint32_t)dy * d->pitch;
        const uint8_t *srow = RAM + s->mem + (uint32_t)sy * s->pitch;
        if (same && !keyed && dr.l >= 0 && dr.r <= (int32_t)d->w && sr.l >= 0 && sr.r <= (int32_t)s->w) {
            memmove(drow + dr.l * B, srow + sr.l * B, (size_t)dw * B);
            continue;
        }
        for (int32_t x = 0; x < dw; x++) {
            int32_t dx = dr.l + x, sx = sr.l + (same ? x : (int32_t)((int64_t)x * sw / dw));
            if (dx < 0 || dx >= (int32_t)d->w || sx < 0 || sx >= (int32_t)s->w) continue;
            uint32_t v = px_get(srow + sx * B, bpp);
            if (keyed && v >= klo && v <= khi) continue;
            px_put(drow + dx * B, bpp, v);
        }
    }
}

static void fill(DDObj *d, Rect r, uint32_t color) {
    uint32_t B = d->pf.bpp / 8;
    d->gen++;
    if (r.l < 0) r.l = 0;
    if (r.t < 0) r.t = 0;
    if (r.r > (int32_t)d->w) r.r = (int32_t)d->w;
    if (r.b > (int32_t)d->h) r.b = (int32_t)d->h;
    for (int32_t y = r.t; y < r.b; y++) {
        uint8_t *row = RAM + d->mem + (uint32_t)y * d->pitch;
        for (int32_t x = r.l; x < r.r; x++) px_put(row + x * B, d->pf.bpp, color);
    }
}

static int is_front(const DDObj *s) { return s - objs == primary; }

static void s_Blt(Ctx *c) { cnt(__func__);
    /* this, lpDestRect, lpDDSrcSurface, lpSrcRect, dwFlags, lpDDBltFx */
    SELF(O_SURFACE);
    uint32_t flags = ARG(4), fx = ARG(5);
    Rect dr = rect_arg(ARG(1), self);
    cpu_begin(self);
    if (ARG(2) && !(flags & DDBLT_COLORFILL)) cpu_read(obj(c, ARG(2), O_SURFACE));
    if (flags & DDBLT_COLORFILL) {
        fill(self, dr, M32(fx + 80));
    } else if (ARG(2)) {
        DDObj *src = obj(c, ARG(2), O_SURFACE);
        Rect sr = rect_arg(ARG(3), src);
        int keyed = 0;
        uint32_t lo = 0, hi = 0;
        if (flags & DDBLT_KEYSRCOVERRIDE) { keyed = 1; lo = M32(fx + 92); hi = M32(fx + 96); }
        else if ((flags & DDBLT_KEYSRC) && src->has_ck) { keyed = 1; lo = src->ck_lo; hi = src->ck_hi; }
        if (flags & ~(DDBLT_KEYSRC | DDBLT_KEYSRCOVERRIDE | DDBLT_DDFX | 0x01000000u /* WAIT */ | 0x20000 /* ROP */)) {
            static int warned;
            if (!warned++) logf_("[ddraw] Blt flags %08X partly ignored\n", flags);
        }
        blit(self, dr, src, sr, keyed, lo, hi);
    } else {
        logf_("[ddraw] Blt without source, flags %08X ignored\n", flags);
    }
    cpu_end(self);
    if (is_front(self)) present();
    RETURN_STDCALL(6, DD_OK);
}

static void s_BltFast(Ctx *c) { cnt(__func__);
    /* this, x, y, src, lpSrcRect, flags */
    SELF(O_SURFACE);
    DDObj *src = obj(c, ARG(3), O_SURFACE);
    Rect sr = rect_arg(ARG(4), src);
    int32_t x = (int32_t)ARG(1), y = (int32_t)ARG(2);
    Rect dr = {x, y, x + sr.r - sr.l, y + sr.b - sr.t};
    int keyed = (ARG(5) & DDBLTFAST_SRCCOLORKEY) && src->has_ck;
    cpu_begin(self);
    cpu_read(src);
    blit(self, dr, src, sr, keyed, src->ck_lo, src->ck_hi);
    cpu_end(self);
    if (is_front(self)) present();
    RETURN_STDCALL(6, DD_OK);
}

static int hw_present(DDObj *b);
static void s_Flip(Ctx *c) { cnt(__func__);
    SELF(O_SURFACE);
    if (self->back >= 0 && objs[self->back].gpu_rt && hw_present(&objs[self->back])) RETURN_STDCALL(3, DD_OK);
    if (self->back >= 0) {          /* exchange the buffers, as DirectDraw does */
        DDObj *b = &objs[self->back];
        uint32_t m = self->mem; self->mem = b->mem; b->mem = m;
    }
    present();
    RETURN_STDCALL(3, DD_OK);
}

static void s_GetAttachedSurface(Ctx *c) { cnt(__func__);
    SELF(O_SURFACE);
    uint32_t caps = M32(ARG(1));
    if (self->back >= 0 && (caps & (DDSCAPS_BACKBUFFER | DDSCAPS_FLIP | DDSCAPS_3DDEVICE))) {
        objs[self->back].refs++;
        M32(ARG(2)) = objs[self->back].guest;
        RETURN_STDCALL(3, DD_OK);
    }
    logf_("[ddraw] GetAttachedSurface(caps %08X): not found\n", caps);
    M32(ARG(2)) = 0;
    RETURN_STDCALL(3, DDERR_NOTFOUND);
}

/* EnumAttachedSurfaces(context, callback(LPDIRECTDRAWSURFACE7, LPDDSURFACEDESC2, context)) */
static void s_EnumAttachedSurfaces(Ctx *c) { cnt(__func__);
    SELF(O_SURFACE);
    uint32_t ctx = ARG(1), cb = ARG(2);
    if (self->back >= 0) {
        DDObj *b = &objs[self->back];
        b->refs++;                      /* the callback owns a reference */
        Ctx saved = *c;
        c->esp.d -= 128;
        uint32_t sd = c->esp.d;
        write_desc(sd, b);
        uint32_t args[3] = {b->guest, sd, ctx};
        guest_call(c, cb, 3, args);
        *c = saved;
    }
    RETURN_STDCALL(3, DD_OK);
}

/* Z-buffers are not emulated (no Direct3D rendering); attaching one is accepted and ignored */
static void s_AddAttachedSurface(Ctx *c)    { RETURN_STDCALL(2, DD_OK); }
static void s_DeleteAttachedSurface(Ctx *c) { cnt(__func__); RETURN_STDCALL(3, DD_OK); }

static void s_Lock(Ctx *c) { cnt(__func__);
    /* this, lpDestRect, lpDDSurfaceDesc2, dwFlags, hEvent */
    SELF(O_SURFACE);
    uint32_t sd = ARG(2);
    write_desc(sd, self);
    uint32_t p = self->mem;
    if (ARG(1)) p += M32(ARG(1) + 4) * self->pitch + M32(ARG(1)) * (self->pf.bpp / 8);
    M32(sd + SD_SURFACE) = p;
    M32(sd + SD_FLAGS) |= DDSD_LPSURFACE;
    if (!self->locked) {
        self->lock_ro = (ARG(3) & 0x10) != 0;          /* DDLOCK_READONLY */
        if (!self->lock_ro && (self->caps & DDSCAPS_TEXTURE)) {
            const char *k = tex_take_pending((int)self->w, (int)self->h);
            if (k) { strcpy(self->key, k); self->key_gen = 0; self->key_dead = 0; }
        }
        if (self->lock_ro) cpu_read(self); else cpu_begin(self);
    }
    self->locked++;
    RETURN_STDCALL(5, DD_OK);
}

static void s_Unlock(Ctx *c) { cnt(__func__);
    SELF(O_SURFACE);
    if (self->locked && !--self->locked && !self->lock_ro) { self->gen++; cpu_end(self); }
    if (is_front(self)) present();
    RETURN_STDCALL(2, DD_OK);
}

static void s_GetSurfaceDesc(Ctx *c) { cnt(__func__); SELF(O_SURFACE); write_desc(ARG(1), self); RETURN_STDCALL(2, DD_OK); }
static void s_GetPixelFormat(Ctx *c) { cnt(__func__); SELF(O_SURFACE); write_pf(ARG(1), &self->pf); RETURN_STDCALL(2, DD_OK); }
static void s_GetCaps(Ctx *c) { cnt(__func__);
    SELF(O_SURFACE);
    memset(RAM + ARG(1), 0, 16);
    M32(ARG(1)) = self->caps;
    RETURN_STDCALL(2, DD_OK);
}

static void s_SetColorKey(Ctx *c) { cnt(__func__);
    SELF(O_SURFACE);
    if (ARG(1) & DDCKEY_SRCBLT) {
        if (ARG(2)) { self->has_ck = 1; self->ck_lo = M32(ARG(2)); self->ck_hi = M32(ARG(2) + 4); }
        else self->has_ck = 0;
    }
    RETURN_STDCALL(3, DD_OK);
}

static void s_GetColorKey(Ctx *c) { cnt(__func__);
    SELF(O_SURFACE);
    if (!(ARG(1) & DDCKEY_SRCBLT) || !self->has_ck) RETURN_STDCALL(3, DDERR_NOCOLORKEY);
    M32(ARG(2)) = self->ck_lo; M32(ARG(2) + 4) = self->ck_hi;
    RETURN_STDCALL(3, DD_OK);
}

static void s_SetClipper(Ctx *c) { cnt(__func__);
    SELF(O_SURFACE);
    int i = idx_of(ARG(1));
    if (i >= 0) objs[i].refs++;
    if (self->clipper >= 0) objs[self->clipper].refs--;
    self->clipper = i;
    RETURN_STDCALL(2, DD_OK);
}

static void s_GetClipper(Ctx *c) { cnt(__func__);
    SELF(O_SURFACE);
    if (self->clipper < 0) { M32(ARG(1)) = 0; RETURN_STDCALL(2, DDERR_NOCLIPPERATTACHED); }
    objs[self->clipper].refs++;
    M32(ARG(1)) = objs[self->clipper].guest;
    RETURN_STDCALL(2, DD_OK);
}

static void s_SetPalette(Ctx *c) { cnt(__func__);
    SELF(O_SURFACE);
    int i = idx_of(ARG(1));
    if (i >= 0) objs[i].refs++;
    if (self->palette >= 0) objs[self->palette].refs--;
    self->palette = i;
    RETURN_STDCALL(2, DD_OK);
}

static void s_GetPalette(Ctx *c) { cnt(__func__);
    SELF(O_SURFACE);
    if (self->palette < 0) { M32(ARG(1)) = 0; RETURN_STDCALL(2, DDERR_NOPALETTEATTACHED); }
    objs[self->palette].refs++;
    M32(ARG(1)) = objs[self->palette].guest;
    RETURN_STDCALL(2, DD_OK);
}

static void s_IsLost(Ctx *c)  { RETURN_STDCALL(1, DD_OK); }
static void s_Restore(Ctx *c) { cnt(__func__); RETURN_STDCALL(1, DD_OK); }
static void s_GetBltStatus(Ctx *c)  { RETURN_STDCALL(2, DD_OK); }
static void s_GetFlipStatus(Ctx *c) { cnt(__func__); RETURN_STDCALL(2, DD_OK); }

/* GetDC: a host DIB section with the surface's format; ReleaseDC copies the pixels back */
static void s_GetDC(Ctx *c) { cnt(__func__);
    SELF(O_SURFACE);
    if (!self->dc) {
        struct { BITMAPINFOHEADER h; DWORD masks[3]; } bi = {0};
        bi.h.biSize = sizeof bi.h;
        bi.h.biWidth = (LONG)(self->pitch / (self->pf.bpp / 8));
        bi.h.biHeight = -(LONG)self->h;
        bi.h.biPlanes = 1;
        bi.h.biBitCount = (WORD)self->pf.bpp;
        bi.h.biCompression = self->pf.bpp == 16 ? BI_BITFIELDS : BI_RGB;
        bi.masks[0] = self->pf.rmask; bi.masks[1] = self->pf.gmask; bi.masks[2] = self->pf.bmask;
        self->dc = CreateCompatibleDC(NULL);
        self->dib = CreateDIBSection(self->dc, (BITMAPINFO *)&bi, DIB_RGB_COLORS, &self->dib_bits, NULL, 0);
        if (!self->dib) fatal(c, "GetDC: CreateDIBSection failed");
        self->dc_old = SelectObject(self->dc, self->dib);
    }
    cpu_begin(self);
    GdiFlush();
    memcpy(self->dib_bits, RAM + self->mem, self->pitch * self->h);
    M32(ARG(1)) = (uint32_t)(uintptr_t)self->dc;
    RETURN_STDCALL(2, DD_OK);
}

static void s_ReleaseDC(Ctx *c) { cnt(__func__);
    SELF(O_SURFACE);
    if (self->dc) {
        GdiFlush();
        memcpy(RAM + self->mem, self->dib_bits, self->pitch * self->h);
        self->gen++;
        cpu_end(self);
    }
    if (is_front(self)) present();
    RETURN_STDCALL(2, DD_OK);
}

static void s_GetDDInterface(Ctx *c) { cnt(__func__);
    for (int i = 0; i < nobj; i++)
        if (objs[i].type == O_DD && objs[i].refs > 0) { objs[i].refs++; M32(ARG(1)) = objs[i].guest; RETURN_STDCALL(2, DD_OK); }
    RETURN_STDCALL(2, DDERR_GENERIC);
}

/* Set/Get/FreePrivateData(guid, data, size[, flags]): D3DX tags its texture surfaces. A small
 * global table keyed by object index; IUnknown pointers are stored as plain 4-byte values. */
#define MAX_PRIV 256
static struct { int obj; GUID g; uint32_t size; uint8_t data[64]; } priv[MAX_PRIV];
static int priv_find(int o, const GUID *g) {
    for (int i = 0; i < MAX_PRIV; i++)
        if (priv[i].obj == o + 1 && IsEqualGUID(&priv[i].g, g)) return i;
    return -1;
}
static void priv_forget(int o) {
    for (int i = 0; i < MAX_PRIV; i++) if (priv[i].obj == o + 1) priv[i].obj = 0;
}
static void s_SetPrivateData(Ctx *c) { cnt(__func__);
    int o = idx_of(ARG(0));
    const GUID *g = (const GUID *)(RAM + ARG(1));
    uint32_t size = ARG(3);
    if (size > 64) fatal(c, "SetPrivateData: %u bytes", size);
    int i = priv_find(o, g);
    for (int j = 0; i < 0 && j < MAX_PRIV; j++) if (!priv[j].obj) i = j;
    if (i < 0) fatal(c, "SetPrivateData: table full");
    priv[i].obj = o + 1; priv[i].g = *g; priv[i].size = size;
    memcpy(priv[i].data, RAM + ARG(2), size);
    RETURN_STDCALL(5, DD_OK);
}
static void s_GetPrivateData(Ctx *c) { cnt(__func__);
    int i = priv_find(idx_of(ARG(0)), (const GUID *)(RAM + ARG(1)));
    if (i < 0) RETURN_STDCALL(4, 0x887600FFu);                 /* DDERR_NOTFOUND */
    uint32_t cap = M32(ARG(3));
    M32(ARG(3)) = priv[i].size;
    if (cap < priv[i].size) RETURN_STDCALL(4, 0x887600E1u);    /* DDERR_MOREDATA */
    memcpy(RAM + ARG(2), priv[i].data, priv[i].size);
    RETURN_STDCALL(4, DD_OK);
}
static void s_FreePrivateData(Ctx *c) { cnt(__func__);
    int i = priv_find(idx_of(ARG(0)), (const GUID *)(RAM + ARG(1)));
    if (i < 0) RETURN_STDCALL(2, 0x887600FFu);
    priv[i].obj = 0;
    RETURN_STDCALL(2, DD_OK);
}

static void s_PageLock(Ctx *c)   { RETURN_STDCALL(2, DD_OK); }
static void s_PageUnlock(Ctx *c) { cnt(__func__); RETURN_STDCALL(2, DD_OK); }

/* ---------------------------------------------------------------- presenting */

/* RECOMP_SHOT_EVERY=N: write every Nth presented frame to shots/frame_NNNNN.bmp (24-bit) */
static void dump_frame(const DDObj *s) {
    static int every = -1;
    if (every < 0) { const char *e = getenv("RECOMP_SHOT_EVERY"); every = e ? atoi(e) : 0; }
    if (every <= 0 || g_frame % (uint32_t)every) return;
    char path[64];
    snprintf(path, sizeof path, "shots\\frame_%05u.bmp", g_frame);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    uint32_t w = s->w, h = s->h, row = (w * 3 + 3) & ~3u;
    BITMAPFILEHEADER fh = {0x4D42, (DWORD)(sizeof fh + sizeof(BITMAPINFOHEADER) + row * h), 0, 0,
                           (DWORD)(sizeof fh + sizeof(BITMAPINFOHEADER))};
    BITMAPINFOHEADER ih = {sizeof ih, (LONG)w, -(LONG)h, 1, 24, BI_RGB, 0, 0, 0, 0, 0};
    fwrite(&fh, sizeof fh, 1, f);
    fwrite(&ih, sizeof ih, 1, f);
    uint8_t *line = calloc(row, 1);
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t *src = RAM + s->mem + y * s->pitch;
        for (uint32_t x = 0; x < w; x++) {
            uint32_t v = s->pf.bpp == 16 ? ((const uint16_t *)src)[x] : ((const uint32_t *)src)[x];
            uint32_t r, g, b;
            if (s->pf.bpp == 16 && s->pf.gmask == 0x7E0) { r = (v >> 11) << 3; g = ((v >> 5) & 63) << 2; b = (v & 31) << 3; }
            else if (s->pf.bpp == 16) { r = ((v >> 10) & 31) << 3; g = ((v >> 5) & 31) << 3; b = (v & 31) << 3; }
            else { r = (v >> 16) & 255; g = (v >> 8) & 255; b = v & 255; }
            line[x * 3] = (uint8_t)b; line[x * 3 + 1] = (uint8_t)g; line[x * 3 + 2] = (uint8_t)r;
        }
        fwrite(line, row, 1, f);
    }
    free(line);
    fclose(f);
}

/* ------------------------------------------------------------ presentation
 * The refresh's display: a resizable window (or borderless fullscreen, F11 / Alt+Enter) showing
 * the frame at the game's 4:3 aspect with black bars, in one of three scaling modes (F10 cycles):
 *   0 sharp integer: the largest whole-number scale (crisp pixels, may leave a border)
 *   1 sharp fit:     nearest-neighbour to fill the height
 *   2 smooth:        sharp-bilinear (whole-number nearest prescale, then filtered to size)
 * Both choices persist in settings.ini [display] fullscreen / scaling. */

int d3dp_present(HWND hwnd, const uint8_t *pixels, int w, int h, int pitch, int bpp, uint32_t gmask, RECT dst,
                 int cw, int ch, int smooth);
static int scaling = -1, fullscreen;
static RECT windowed_rect;
static HDC pre_dc;                       /* sharp-bilinear prescale target */
static HBITMAP pre_bmp;
static int pre_w, pre_h;

static const char *SCALING_NAMES[] = {"sharp integer", "sharp fit", "smooth"};

static void show_mode_in_title(void) {
    char t[96];
    snprintf(t, sizeof t, "Breakout  [%s scaling  F10 | fullscreen F11]", SCALING_NAMES[scaling]);
    SetWindowTextA(g_hwnd, t);
}

void display_cycle_scaling(void) {
    scaling = (scaling + 1) % 3;
    setting_write_int("display", "scaling", scaling);
    logf_("[display] scaling: %s\n", SCALING_NAMES[scaling]);
    if (g_hwnd) { show_mode_in_title(); InvalidateRect(g_hwnd, NULL, TRUE); }
}

static void set_fullscreen(int on) {
    if (!g_hwnd) return;
    if (on && !fullscreen) GetWindowRect(g_hwnd, &windowed_rect);
    fullscreen = on;
    if (on) {
        MONITORINFO mi = {sizeof mi};
        GetMonitorInfoA(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongA(g_hwnd, GWL_STYLE, (LONG)(WS_POPUP | WS_VISIBLE));
        SetWindowPos(g_hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    } else {
        SetWindowLongA(g_hwnd, GWL_STYLE, (LONG)(WS_OVERLAPPEDWINDOW | WS_VISIBLE));
        SetWindowPos(g_hwnd, HWND_NOTOPMOST, windowed_rect.left, windowed_rect.top,
                     windowed_rect.right - windowed_rect.left, windowed_rect.bottom - windowed_rect.top,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }
    InvalidateRect(g_hwnd, NULL, TRUE);
}

void display_toggle_fullscreen(void) {
    set_fullscreen(!fullscreen);
    setting_write_int("display", "fullscreen", fullscreen);
    logf_("[display] %s\n", fullscreen ? "fullscreen" : "windowed");
}

/* the destination rectangle inside a client area of cw x ch */
static RECT dest_rect(int cw, int ch, int sw, int sh) {
    int w, h;
    if (scaling == 0 && cw >= sw && ch >= sh) {
        int k = cw / sw < ch / sh ? cw / sw : ch / sh;
        w = sw * k; h = sh * k;
    } else {
        /* the game draws 4:3 at every mode (320x240 .. 640x480) */
        w = cw; h = cw * 3 / 4;
        if (h > ch) { h = ch; w = ch * 4 / 3; }
    }
    RECT r = {(cw - w) / 2, (ch - h) / 2, (cw - w) / 2 + w, (ch - h) / 2 + h};
    return r;
}

static void menu_hold(DDObj *hw);

static void present(void) {
    present_frame();
    menu_hold(NULL);
}

/* the software renderer's frame again (the F9 menu's pause) */
static void sw_redraw(void) {
    if (primary < 0 || !g_hwnd) return;
    DDObj *s = &objs[primary];
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    if (rc.right <= 0 || rc.bottom <= 0) return;
    d3dp_present(g_hwnd, RAM + s->mem, (int)s->w, (int)s->h, (int)s->pitch, (int)s->pf.bpp, s->pf.gmask,
                 dest_rect(rc.right, rc.bottom, (int)s->w, (int)s->h), rc.right, rc.bottom, scaling == 2);
}

/* While the F9 effects menu is open the game is paused: its frame is shown again and again
 * (with the menu, and the effects as they change) while this pumps the window's messages,
 * which drive the menu (post9.c). The game's clocks leave the pause out.
 * RECOMP_FX_MENU=N (tests) opens the menu at frame N, dumps it (shots/menu_N.bmp, hardware
 * renderer) and closes it a second later. */
static void menu_hold(DDObj *hw) {
    static int test_frame = -2;
    if (test_frame == -2) { const char *e = getenv("RECOMP_FX_MENU"); test_frame = e ? atoi(e) : -1; }
    if (test_frame > 0 && g_frame == (uint32_t)test_frame) post9_menu_set(1);
    if (!post9_menu_open()) return;
    LARGE_INTEGER q0, q1;
    QueryPerformanceCounter(&q0);
    DWORD m0 = timeGetTime();
    for (int n = 1; post9_menu_open(); n++) {
        MSG m;
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) { PostQuitMessage((int)m.wParam); post9_menu_set(0); break; }
            TranslateMessage(&m);
            DispatchMessageA(&m);
        }
        if (!post9_menu_open()) break;
        if (test_frame > 0 && n == 20 && hw) {
            char path[64];
            snprintf(path, sizeof path, "shots\\menu_%05u.bmp", g_frame);
            g7_dump(path);
        }
        if (test_frame > 0 && n == 60) { post9_menu_set(0); break; }
        RECT rc;
        GetClientRect(g_hwnd, &rc);
        if (hw && rc.right > 0 && rc.bottom > 0)
            g7_present(g_hwnd, rc.right, rc.bottom, dest_rect(rc.right, rc.bottom, (int)hw->w, (int)hw->h));
        else if (!hw)
            sw_redraw();
        Sleep(15);
    }
    QueryPerformanceCounter(&q1);
    post9_pause_add(timeGetTime() - m0, q1.QuadPart - q0.QuadPart);
}

static void present_frame(void) {
    g_frame++;
    if (g_frame == 1 || g_frame % 600 == 0) { logf_("[ddraw] presented frame %u\n", g_frame); cnt_dump(); }
    if (primary < 0) return;
    dump_frame(&objs[primary]);
    if (!g_hwnd) return;
    DDObj *s = &objs[primary];
    struct { BITMAPINFOHEADER h; DWORD masks[3]; } bi = {0};
    bi.h.biSize = sizeof bi.h;
    bi.h.biWidth = (LONG)(s->pitch / (s->pf.bpp / 8));
    bi.h.biHeight = -(LONG)s->h;
    bi.h.biPlanes = 1;
    bi.h.biBitCount = (WORD)s->pf.bpp;
    bi.h.biCompression = s->pf.bpp == 16 ? BI_BITFIELDS : BI_RGB;
    bi.masks[0] = s->pf.rmask; bi.masks[1] = s->pf.gmask; bi.masks[2] = s->pf.bmask;
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    if (rc.right <= 0 || rc.bottom <= 0) return;             /* minimized */
    LARGE_INTEGER t0;
    QueryPerformanceCounter(&t0);
    RECT d = dest_rect(rc.right, rc.bottom, (int)s->w, (int)s->h);
    int dw = d.right - d.left, dh = d.bottom - d.top;
    static int use_gpu = -1;
    if (use_gpu < 0) use_gpu = !getenv("RECOMP_GDI");
    if (use_gpu && d3dp_present(g_hwnd, RAM + s->mem, (int)s->w, (int)s->h, (int)s->pitch, (int)s->pf.bpp,
                                s->pf.gmask, d, rc.right, rc.bottom, scaling == 2))
        goto timed;
#ifndef _WIN32
    goto timed;                     /* Linux: Direct3D 9 (DXVK) only, no GDI presentation */
#else
    HDC dc = GetDC(g_hwnd);
    /* black bars around the picture */
    HBRUSH black = (HBRUSH)GetStockObject(BLACK_BRUSH);
    RECT bars[4] = {{0, 0, rc.right, d.top}, {0, d.bottom, rc.right, rc.bottom}, {0, d.top, d.left, d.bottom},
                    {d.right, d.top, rc.right, d.bottom}};
    for (int i = 0; i < 4; i++) if (bars[i].right > bars[i].left && bars[i].bottom > bars[i].top) FillRect(dc, &bars[i], black);
    int k = dw / (int)s->w < dh / (int)s->h ? dw / (int)s->w : dh / (int)s->h;
    if (scaling == 2 && (dw != (int)s->w * k || dh != (int)s->h * k)) {
        if (k < 1) k = 1;
        int pw = (int)s->w * k, ph = (int)s->h * k;
        if (pw != pre_w || ph != pre_h) {
            if (pre_bmp) DeleteObject(pre_bmp);
            if (!pre_dc) pre_dc = CreateCompatibleDC(dc);
            pre_bmp = CreateCompatibleBitmap(dc, pw, ph);
            SelectObject(pre_dc, pre_bmp);
            pre_w = pw; pre_h = ph;
        }
        SetStretchBltMode(pre_dc, COLORONCOLOR);
        StretchDIBits(pre_dc, 0, 0, pw, ph, 0, 0, (int)s->w, (int)s->h, RAM + s->mem, (BITMAPINFO *)&bi,
                      DIB_RGB_COLORS, SRCCOPY);
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, NULL);
        StretchBlt(dc, d.left, d.top, dw, dh, pre_dc, 0, 0, pw, ph, SRCCOPY);
    } else {
        SetStretchBltMode(dc, COLORONCOLOR);
        StretchDIBits(dc, d.left, d.top, dw, dh, 0, 0, (int)s->w, (int)s->h, RAM + s->mem, (BITMAPINFO *)&bi,
                      DIB_RGB_COLORS, SRCCOPY);
    }
    ReleaseDC(g_hwnd, dc);
#endif
timed:;
    /* how long presenting takes, averaged over 600 frames */
    static LONGLONG acc, freq;
    LARGE_INTEGER t1;
    QueryPerformanceCounter(&t1);
    if (!freq) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); freq = f.QuadPart; }
    acc += t1.QuadPart - t0.QuadPart;
    if (g_frame % 600 == 0) { logf_("[display] present %.2f ms/frame (%dx%d, %s)\n", acc * 1000.0 / freq / 600, dw, dh, SCALING_NAMES[scaling]); acc = 0; }
}

/* ------------------------------------------------- hardware renderer glue
 * The surface the HAL device renders to is "GPU-backed": its contents live in d3d7.c's render
 * target. CPU access goes through cpu_begin/cpu_end (read back, then overlay what changed). */
static int hw_rt = -1;                   /* object index of the GPU-backed render target */
static G7Fmt g7fmt(const DDObj *s) {
    return (G7Fmt){(int)s->pf.bpp, s->pf.rmask, s->pf.gmask, s->pf.bmask, (s->pf.flags & 1) ? s->pf.amask : 0};
}
static void cpu_read(DDObj *s) {
    if (!s->gpu_rt || !s->gpu_newer || !g7_ready()) return;
    g7_readback(RAM + s->mem, (int)s->pitch, g7fmt(s));
    s->gpu_newer = 0;
}
static void cpu_begin(DDObj *s) {
    if (!s->gpu_rt || !g7_ready()) return;
    cpu_read(s);
    if (!s->shadow) s->shadow = malloc(s->pitch * s->h);
    memcpy(s->shadow, RAM + s->mem, s->pitch * s->h);
}
static void cpu_end(DDObj *s) {
    if (!s->gpu_rt || !g7_ready() || !s->shadow) return;
    g7_overlay(RAM + s->mem, s->shadow, (int)s->pitch, g7fmt(s));
}

extern int g_d3d_hal;
static int dev_rt;
/* the frame's start: device and render target sized to what the window shows */
static int hw_begin(void) {
    if (!g_d3d_hal || dev_rt < 0 || !g_hwnd) return 0;
    if (primary < 0 || dev_rt != objs[primary].back) {     /* only the screen is rendered on the GPU */
        static int warned;
        if (!warned++) logf_("[d3d7] hardware rendering to an off-screen surface ignored\n");
        return 0;
    }
    DDObj *s = &objs[dev_rt];
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    if (rc.right <= 0 || rc.bottom <= 0) return g7_ready() && hw_rt == dev_rt;      /* minimized */
    RECT d = dest_rect(rc.right, rc.bottom, (int)s->w, (int)s->h);
    if (!g7_begin(g_hwnd, rc.right, rc.bottom, (int)s->w, (int)s->h, d.right - d.left, d.bottom - d.top)) return 0;
    if (hw_rt != dev_rt) {                /* adopt the surface: start from what the CPU drew */
        if (hw_rt >= 0) objs[hw_rt].gpu_rt = 0;
        hw_rt = dev_rt;
        s->gpu_rt = 1;
        uint8_t *zero = calloc(s->pitch, s->h);
        g7_overlay(RAM + s->mem, zero, (int)s->pitch, g7fmt(s));
        free(zero);
        s->gpu_newer = 0;
    }
    return 1;
}
static int hw_on(void) { return g_d3d_hal && hw_rt >= 0 && hw_rt == dev_rt && g7_ready(); }

static int hw_present(DDObj *b) {
    if (!g7_ready() || !g_hwnd) return 0;
    g_frame++;
    if (g_frame == 1 || g_frame % 600 == 0) {
        static ULONGLONG last;
        ULONGLONG now = GetTickCount64();
        if (g_frame == 1) logf_("[ddraw] presented frame 1 (hardware)\n");
        else logf_("[ddraw] presented frame %u (hardware, %.1f fps)\n", g_frame, last ? 600000.0 / (double)(now - last) : 0.0);
        last = now;
        cnt_dump();
    }
    static int every = -1;
    if (every < 0) { const char *e = getenv("RECOMP_SHOT_EVERY"); every = e ? atoi(e) : 0; }
    if (every > 0 && g_frame % (uint32_t)every == 0) {
        char path[64];
        snprintf(path, sizeof path, "shots\\frame_%05u.bmp", g_frame);
        if (!getenv("RECOMP_SHOT_HD") || !g7_dump(path)) { cpu_read(b); dump_frame(b); }   /* HD: render resolution */
    }
    for (int i = 0; i < nobj; i++)          /* textures in the game's own memory may change any time */
        if (objs[i].refs > 0 && objs[i].client_mem && (objs[i].caps & DDSCAPS_TEXTURE)) objs[i].gen++;
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    if (rc.right <= 0 || rc.bottom <= 0) return 1;
    int ok = g7_present(g_hwnd, rc.right, rc.bottom, dest_rect(rc.right, rc.bottom, (int)b->w, (int)b->h));
    if (ok) menu_hold(b);
    return ok;
}

/* first sizing of the game window (exclusive mode or a mode change): the largest whole-number
 * scale of the mode that fits the work area, or fullscreen if that was last used. Later mode
 * changes keep the size the player chose. */
static void fit_window(void) {
    static int sized;
    if (!g_hwnd) return;
    if (scaling < 0) {
        scaling = setting_int("display", "scaling", 2);
        if (scaling < 0 || scaling > 2) scaling = 2;
    }
    show_mode_in_title();
    if (sized) return;
    sized = 1;
    RECT work;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &work, 0);
    DWORD style = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
    int scale = 1;
    for (;;) {
        RECT r = {0, 0, (LONG)(mode_w * (scale + 1)), (LONG)(mode_h * (scale + 1))};
        AdjustWindowRect(&r, style, FALSE);
        if (r.right - r.left > work.right - work.left || r.bottom - r.top > work.bottom - work.top) break;
        scale++;
    }
    RECT r = {0, 0, (LONG)(mode_w * scale), (LONG)(mode_h * scale)};
    AdjustWindowRect(&r, style, FALSE);
    int w = r.right - r.left, h = r.bottom - r.top;
    SetWindowLongA(g_hwnd, GWL_STYLE, (LONG)style);
    SetWindowPos(g_hwnd, HWND_TOP, work.left + (work.right - work.left - w) / 2,
                 work.top + (work.bottom - work.top - h) / 2, w, h, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    logf_("[ddraw] window: %ux%u x%d, %s scaling\n", mode_w, mode_h, scale, SCALING_NAMES[scaling]);
    if (setting_int("display", "fullscreen", 1)) set_fullscreen(1);   /* fullscreen by default */
}

/* -------------------------------------------------------------- IDirectDraw7 */

static void dd_CreateSurface(Ctx *c) { cnt(__func__);
    /* this, lpDDSurfaceDesc2, lplpDDSurface, outer */
    uint32_t sd = ARG(1);
    uint32_t flags = M32(sd + SD_FLAGS), caps = (flags & DDSD_CAPS) ? M32(sd + SD_CAPS) : 0;
    int i;
    if (caps & DDSCAPS_ZBUFFER) {        /* hardware renderer: the depth lives on the GPU (d3d7.c) */
        i = make_surface(M32(sd + SD_WIDTH), M32(sd + SD_HEIGHT), (PixFmt){16, 0, 0, 0, 0, 0}, caps);
        logf_("[ddraw] CreateSurface: Z-buffer %ux%u\n", objs[i].w, objs[i].h);
        M32(ARG(2)) = objs[i].guest;
        RETURN_STDCALL(4, DD_OK);
    }
    if (caps & DDSCAPS_PRIMARYSURFACE) {
        i = make_surface(mode_w, mode_h, fmt_for_bpp(mode_bpp), caps | DDSCAPS_FRONTBUFFER | DDSCAPS_VIDEOMEMORY);
        primary = i;
        if ((flags & DDSD_BACKBUFFERCOUNT) && M32(sd + SD_BACKBUFFERCOUNT)) {
            int b = make_surface(mode_w, mode_h, fmt_for_bpp(mode_bpp),
                                 (caps & ~(DDSCAPS_PRIMARYSURFACE | DDSCAPS_FRONTBUFFER)) | DDSCAPS_BACKBUFFER |
                                 DDSCAPS_VIDEOMEMORY);
            objs[i].back = b;
        }
        logf_("[ddraw] CreateSurface: primary %ux%ux%u%s\n", mode_w, mode_h, mode_bpp,
              objs[i].back >= 0 ? " + back buffer" : "");
    } else {
        uint32_t w = M32(sd + SD_WIDTH), h = M32(sd + SD_HEIGHT);
        PixFmt pf = (flags & DDSD_PIXELFORMAT) ? read_pf(sd + SD_PIXELFORMAT) : fmt_for_bpp(mode_bpp);
        if (!(caps & (DDSCAPS_SYSTEMMEMORY | DDSCAPS_VIDEOMEMORY))) caps |= DDSCAPS_VIDEOMEMORY;
        i = make_surface(w, h, pf, caps);
        if (flags & DDSD_CKSRCBLT) {
            objs[i].has_ck = 1; objs[i].ck_lo = M32(sd + SD_CKSRCBLT); objs[i].ck_hi = M32(sd + SD_CKSRCBLT + 4);
        }
        if ((flags & DDSD_LPSURFACE) && M32(sd + SD_SURFACE)) {   /* the game's own pixel memory */
            guest_free(objs[i].mem);
            objs[i].mem = M32(sd + SD_SURFACE);
            objs[i].client_mem = 1;
            if (flags & DDSD_PITCH) objs[i].pitch = M32(sd + SD_PITCH);
        }
    }
    M32(ARG(2)) = objs[i].guest;
    RETURN_STDCALL(4, DD_OK);
}

static void dd_CreateClipper(Ctx *c) { cnt(__func__);
    int i = new_obj(O_CLIPPER);
    M32(ARG(2)) = objs[i].guest;
    RETURN_STDCALL(4, DD_OK);
}

static void dd_CreatePalette(Ctx *c) { cnt(__func__);
    /* this, flags, lpColorTable, lplpPalette, outer */
    int i = new_obj(O_PALETTE);
    if (ARG(2)) memcpy(objs[i].entries, RAM + ARG(2), 256 * 4);
    M32(ARG(3)) = objs[i].guest;
    RETURN_STDCALL(5, DD_OK);
}

static void write_mode_desc(uint32_t g, uint32_t w, uint32_t h, uint32_t bpp) {
    memset(RAM + g, 0, SD_BYTES);
    M32(g + SD_SIZE) = SD_BYTES;
    M32(g + SD_FLAGS) = DDSD_HEIGHT | DDSD_WIDTH | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_REFRESHRATE;
    M32(g + SD_HEIGHT) = h; M32(g + SD_WIDTH) = w; M32(g + SD_PITCH) = w * (bpp / 8);
    M32(g + SD_REFRESH) = 60;
    PixFmt pf = fmt_for_bpp(bpp);
    write_pf(g + SD_PIXELFORMAT, &pf);
}

static void dd_EnumDisplayModes(Ctx *c) { cnt(__func__);
    /* this, flags, lpDDSurfaceDesc2 (filter), context, callback */
    /* the game only accepts 320x240..1024x768 (software renderer: up to 640x480) */
    static const uint32_t modes[][2] = {{320, 240}, {512, 384}, {640, 480}, {800, 600}, {1024, 768}, {1280, 1024}};
    static const uint32_t depths[] = {8, 16, 32};
    const int nmodes = (int)(sizeof modes / sizeof *modes);
    uint32_t filter = ARG(2), context = ARG(3), callback = ARG(4);
    for (int d = 0; d < 3; d++)
        for (int m = 0; m < nmodes; m++) {
            if (filter) {
                uint32_t ff = M32(filter + SD_FLAGS);
                if ((ff & DDSD_WIDTH) && M32(filter + SD_WIDTH) != modes[m][0]) continue;
                if ((ff & DDSD_HEIGHT) && M32(filter + SD_HEIGHT) != modes[m][1]) continue;
                if ((ff & DDSD_PIXELFORMAT) && M32(filter + SD_PIXELFORMAT + 12) != depths[d]) continue;
            }
            /* the descriptor goes onto the guest stack below the call */
            Ctx saved = *c;
            c->esp.d -= 128;
            uint32_t scratch = c->esp.d;
            write_mode_desc(scratch, modes[m][0], modes[m][1], depths[d]);
            uint32_t args[2] = {scratch, context};
            uint32_t r = guest_call(c, callback, 2, args);
            *c = saved;
            if (!r) RETURN_STDCALL(5, DD_OK);
        }
    RETURN_STDCALL(5, DD_OK);
}

static void dd_GetDisplayMode(Ctx *c) { cnt(__func__);
    write_mode_desc(ARG(1), mode_w, mode_h, mode_bpp);
    RETURN_STDCALL(2, DD_OK);
}

static void dd_SetCooperativeLevel(Ctx *c) { cnt(__func__);
    g_hwnd = (HWND)(uintptr_t)ARG(1);
    logf_("[ddraw] SetCooperativeLevel(hwnd %p, flags %08X)\n", (void *)g_hwnd, ARG(2));
    /* exclusive full screen: the game never sets a mode itself (640x480 is the default), so this
     * is where its 512x384 popup becomes a scaled window */
    if (g_hwnd && (ARG(2) & 1)) fit_window();
    RETURN_STDCALL(3, DD_OK);
}

static void dd_SetDisplayMode(Ctx *c) { cnt(__func__);
    /* this, w, h, bpp, refresh, flags */
    mode_w = ARG(1); mode_h = ARG(2); mode_bpp = ARG(3);
    logf_("[ddraw] SetDisplayMode(%u, %u, %u)\n", mode_w, mode_h, mode_bpp);
    fit_window();
    RETURN_STDCALL(6, DD_OK);
}

static void dd_RestoreDisplayMode(Ctx *c) { cnt(__func__); RETURN_STDCALL(1, DD_OK); }
static void dd_WaitForVerticalBlank(Ctx *c) { cnt(__func__); RETURN_STDCALL(3, DD_OK); }
static void dd_FlipToGDISurface(Ctx *c) { cnt(__func__); RETURN_STDCALL(1, DD_OK); }
static void dd_TestCooperativeLevel(Ctx *c) { cnt(__func__); RETURN_STDCALL(1, DD_OK); }
static void dd_RestoreAllSurfaces(Ctx *c) { cnt(__func__); RETURN_STDCALL(1, DD_OK); }

static void fill_caps(uint32_t g) {
    if (!g) return;
    uint32_t size = M32(g);
    if (size < 64 || size > 1024) size = 380;
    memset(RAM + g + 4, 0, size - 4);
    M32(g + 4) = 0x00000040u | 0x00000200u | 0x00400000u | 0x04000000u;   /* BLT BLTSTRETCH COLORKEY BLTCOLORFILL */
    M32(g + 12) = 0x00000200u;                                             /* CKEYCAPS: SRCBLT */
    M32(g + 56) = 64u << 20;                                               /* video memory */
    M32(g + 60) = 60u << 20;
}

static void dd_GetCaps(Ctx *c) { cnt(__func__); fill_caps(ARG(1)); fill_caps(ARG(2)); RETURN_STDCALL(3, DD_OK); }

static void dd_GetAvailableVidMem(Ctx *c) { cnt(__func__);
    if (ARG(2)) M32(ARG(2)) = 64u << 20;
    if (ARG(3)) M32(ARG(3)) = 60u << 20;
    RETURN_STDCALL(4, DD_OK);
}

static void dd_GetDeviceIdentifier(Ctx *c) { cnt(__func__);
    uint32_t g = ARG(1);
    memset(RAM + g, 0, 1072);
    strcpy(gstr(g), "recomp.drv");
    strcpy(gstr(g + 512), "Breakout recomp DirectDraw emulation");
    RETURN_STDCALL(3, DD_OK);
}

static void dd_GetMonitorFrequency(Ctx *c) { cnt(__func__); M32(ARG(1)) = 60; RETURN_STDCALL(2, DD_OK); }
static void dd_GetVerticalBlankStatus(Ctx *c) { cnt(__func__); M32(ARG(1)) = 1; RETURN_STDCALL(2, DD_OK); }
static void dd_GetScanLine(Ctx *c) { cnt(__func__); M32(ARG(1)) = 0; RETURN_STDCALL(2, DD_OK); }

/* ---------------------------------------------------------- clipper, palette */

static void cl_SetHWnd(Ctx *c) {
    SELF(O_CLIPPER);
    self->hwnd = (HWND)(uintptr_t)ARG(2);
    if (!g_hwnd) g_hwnd = self->hwnd;
    RETURN_STDCALL(3, DD_OK);
}
static void cl_GetHWnd(Ctx *c) { SELF(O_CLIPPER); M32(ARG(1)) = (uint32_t)(uintptr_t)self->hwnd; RETURN_STDCALL(2, DD_OK); }
static void cl_IsClipListChanged(Ctx *c) { M32(ARG(1)) = 0; RETURN_STDCALL(2, DD_OK); }

static void pal_GetEntries(Ctx *c) {
    SELF(O_PALETTE);
    uint32_t base = ARG(2), n = ARG(3);
    if (base + n > 256) n = 256 - base;
    memcpy(RAM + ARG(4), self->entries + base, n * 4);
    RETURN_STDCALL(5, DD_OK);
}
static void pal_SetEntries(Ctx *c) {
    SELF(O_PALETTE);
    uint32_t base = ARG(2), n = ARG(3);
    if (base + n > 256) n = 256 - base;
    memcpy(self->entries + base, RAM + ARG(4), n * 4);
    RETURN_STDCALL(5, DD_OK);
}
static void pal_GetCaps(Ctx *c) { M32(ARG(1)) = 0x4 | 0x40; RETURN_STDCALL(2, DD_OK); }   /* 8BIT | ALLOW256 */

/* --------------------------------------------------------- IDirect3D7 (stub)
 * The statically linked D3DX enumerates Direct3D devices at start-up and throws a C++ exception
 * when IDirect3D7 is missing. The software renderer needs no device: report none. */

static const char *D3D7_NAMES[] = {"QueryInterface", "AddRef", "Release", "EnumDevices", "CreateDevice",
    "CreateVertexBuffer", "EnumZBufferFormats", "EvictManagedTextures"};

/* QueryInterface on the IDirect3D7 and device stubs: IDirectDraw7 gives the live DirectDraw object
 * (D3DX goes from the device back to DirectDraw to create surfaces) */
static void d3d_QueryInterface(Ctx *c) { cnt(__func__);
    const GUID *iid = (const GUID *)(RAM + ARG(1));
    if (IsEqualGUID(iid, &IID_DD7))
        for (int i = 0; i < MAX_OBJ; i++)
            if (objs[i].type == O_DD && objs[i].refs > 0) {
                objs[i].refs++;
                M32(ARG(2)) = objs[i].guest;
                RETURN_STDCALL(3, DD_OK);
            }
    if (IsEqualGUID(iid, &IID_UNK) || IsEqualGUID(iid, &IID_D3D7)) { M32(ARG(2)) = ARG(0); RETURN_STDCALL(3, DD_OK); }
    logf_("[ddraw] D3D QueryInterface({%08lX-%04X-%04X-...}): no interface\n", iid->Data1, iid->Data2, iid->Data3);
    M32(ARG(2)) = 0;
    RETURN_STDCALL(3, DDERR_NOINTERFACE);
}
static void d3d_AddRef(Ctx *c)  { RETURN_STDCALL(1, 1); }
static void d3d_Release(Ctx *c) { cnt(__func__); RETURN_STDCALL(1, 0); }
static const GUID IID_RGB = {0xa4665c60, 0x2673, 0x11cf, {0xa3, 0x1a, 0x00, 0xaa, 0x00, 0xb9, 0x33, 0x56}};

static const GUID IID_HAL = {0x84e63de0, 0x46aa, 0x11cf, {0x81, 0x6f, 0x00, 0x00, 0xc0, 0x20, 0x15, 0x6e}};
int g_d3d_hal;                          /* the game created the hardware device (d3d7.c renders) */

/* D3DDEVICEDESC7 (236 bytes): a plain software rasterizer, or a generous hardware device (what a
 * Direct3D 9 card can do with the fixed-function pipeline) */
static void fill_primcaps(uint32_t p, int hal) {
    M32(p) = 56;
    if (!hal) return;
    M32(p + 4) = 0x2 | 0x10 | 0x20 | 0x40;              /* misc: MASKZ, CULLNONE/CW/CCW */
    M32(p + 8) = 0x1 | 0x10 | 0x80 | 0x100 | 0x2000 | 0x4000 | 0x20000 | 0x100000;  /* raster */
    M32(p + 12) = 0xFF;                                 /* Z compare */
    M32(p + 16) = 0x1FFF; M32(p + 20) = 0x1FFF;         /* src / dest blend */
    M32(p + 24) = 0xFF;                                 /* alpha compare */
    M32(p + 28) = 0x001FFFFF;                           /* shade */
    M32(p + 32) = 0x1 | 0x2 | 0x4 | 0x40;               /* texture: PERSPECTIVE, POW2, ALPHA, REPEATNOTSCALED */
    M32(p + 36) = 0x0303073F;                           /* filter */
    M32(p + 40) = 0xFF;                                 /* legacy texture blend */
    M32(p + 44) = 0x1F;                                 /* address modes */
}
static void fill_devdesc(uint32_t d, int hal) {
    memset(RAM + d, 0, 236);
    M32(d) = 0x10 | 0x20 | 0x40 | 0x100 | 0x400 | 0x800 | (hal ? 0x80 | 0x200 | 0x1000 | 0x2000 | 0x8000 : 0);
    fill_primcaps(d + 4, hal);
    fill_primcaps(d + 60, hal);
    M32(d + 116) = 0x400 | 0x100;                          /* render: DDBD_16 | DDBD_32 */
    M32(d + 120) = hal ? 0x400 | 0x200 | 0x100 : 0x400;    /* Z: 16 (24, 32) */
    uint32_t maxtex = hal ? 2048 : 256;
    M32(d + 124) = 1; M32(d + 128) = 1; M32(d + 132) = maxtex; M32(d + 136) = maxtex;
    M32(d + 140) = maxtex; M32(d + 144) = maxtex;
    if (hal) {
        float gb[4] = {-4096.0f, -4096.0f, 4096.0f, 4096.0f}, maxw = 1e10f;
        memcpy(RAM + d + 152, gb, 16);
        M32(d + 172) = 0xFF;                               /* stencil */
        M32(d + 176) = 8;                                  /* FVF: 8 texture coordinates */
        M32(d + 180) = 0x03FEFFFF;                         /* texture ops */
        memcpy(RAM + d + 192, &maxw, 4);
        M32(d + 188) = 8;                                  /* active lights */
    }
    M16(d + 184) = hal ? 4 : 1; M16(d + 186) = hal ? 4 : 1;
    memcpy(RAM + d + 196, hal ? &IID_HAL : &IID_RGB, 16);
}

/* The game counts D3DX devices (D3DXGetDeviceCount, 0x48DAC9) and quits without one, even in
 * software mode. Report the RGB software rasterizer and a hardware (HAL) device; the HAL is
 * what the launcher's HARDWARE renderer uses. callback(desc, name, D3DDEVICEDESC7 *, context) */
static void d3d_EnumDevices(Ctx *c) { cnt(__func__);
    static uint32_t desc[2], name[2];
    if (!desc[0]) {
        desc[0] = guest_strdup("Microsoft Direct3D RGB Software Emulation"); name[0] = guest_strdup("RGB Emulation");
        desc[1] = guest_strdup("Microsoft Direct3D Hardware acceleration through Direct3D HAL");
        name[1] = guest_strdup("Direct3D HAL");
    }
    uint32_t cb = ARG(1), ctx = ARG(2);
    for (int hal = 0; hal < 2; hal++) {
        Ctx saved = *c;
        c->esp.d -= 256;
        uint32_t d = c->esp.d;
        fill_devdesc(d, hal);
        uint32_t args[4] = {desc[hal], name[hal], d, ctx};
        uint32_t r = guest_call(c, cb, 4, args);
        *c = saved;
        if (!r) break;
    }
    RETURN_STDCALL(3, DD_OK);
}

/* EnumZBufferFormats(riidDevice, callback(DDPIXELFORMAT *, context), context): 16-bit Z */
static void d3d_EnumZBufferFormats(Ctx *c) { cnt(__func__);
    uint32_t cb = ARG(2), ctx = ARG(3);
    Ctx saved = *c;
    c->esp.d -= 64;
    uint32_t p = c->esp.d;
    memset(RAM + p, 0, 32);
    M32(p) = 32; M32(p + 4) = 0x400; M32(p + 12) = 16; M32(p + 20) = 0xFFFF;
    uint32_t args[2] = {p, ctx};
    guest_call(c, cb, 2, args);
    *c = saved;
    RETURN_STDCALL(4, DD_OK);
}
static void d3d_Evict(Ctx *c) { cnt(__func__); RETURN_STDCALL(1, DD_OK); }
/* CreateDevice(rclsid, surface, lplpD3DDevice): D3DX creates each software device once, reads its
 * caps and releases it; a software device must exist for D3DXGetDeviceCount to count it.
 * The game's software renderer never draws through Direct3D. */
static uint32_t vt_d3ddev;
static int dev_rt;
/* the calling device's render target and kind */
#define DEV_SYNC() do { dev_rt = (int)M32(ARG(0) + 4); g_d3d_hal = (int)M32(ARG(0) + 8); } while (0)
static void d3d_CreateDevice(Ctx *c) { cnt(__func__);
    /* one guest device per (render target, HAL or software): +4 render target index, +8 HAL flag.
     * D3DX creates and drops many probing devices; the game renders with the HAL device on the
     * back buffer (hardware mode) or a software device there (software mode). */
    static uint32_t devs[64]; static int ndevs;
    const GUID *g = (const GUID *)(RAM + ARG(1));
    int hal = IsEqualGUID(g, &IID_HAL), rt = idx_of(ARG(2));
    uint32_t dev = 0;
    for (int i = 0; i < ndevs && !dev; i++) if ((int)M32(devs[i] + 4) == rt && M32(devs[i] + 8) == (uint32_t)hal) dev = devs[i];
    if (!dev) {
        dev = guest_alloc(16);
        M32(dev) = vt_d3ddev; M32(dev + 4) = (uint32_t)rt; M32(dev + 8) = (uint32_t)hal;
        if (ndevs < 64) devs[ndevs++] = dev;
    }
    g_d3d_hal = hal;
    logf_("[ddraw] IDirect3D7::CreateDevice(%s) -> %s\n", hal ? "HAL" : "RGB", hal ? "hardware device" : "caps-only device");
    dev_rt = idx_of(ARG(2));
    M32(ARG(3)) = dev;
    RETURN_STDCALL(4, DD_OK);
}
static void dev_GetCaps(Ctx *c) { cnt(__func__); DEV_SYNC(); fill_devdesc(ARG(1), g_d3d_hal); RETURN_STDCALL(2, DD_OK); }

/* State and draw calls from D3DX's context: the software renderer draws through SRx.dll, so state
 * is accepted and dropped; Clear really fills the render target; draws are counted in the log. */
static int dev_rt = -1;                 /* render target (object index), set by CreateDevice */
static int bound_tex[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
static uint32_t dev_vp[6] = {0, 0, 640, 480, 0, 0x3F800000u};
#define OK_N(name, n) static void dev_##name(Ctx *c) { cnt(#name); DEV_SYNC(); RETURN_STDCALL(n, DD_OK); }
OK_N(SetTransform, 3) OK_N(GetTransform, 3) OK_N(MultiplyTransform, 3) OK_N(SetMaterial, 2)
OK_N(GetMaterial, 2) OK_N(SetLight, 3) OK_N(GetLight, 3)
 OK_N(LightEnable, 3) OK_N(SetClipStatus, 2)
OK_N(PreLoad, 2) OK_N(SetClipPlane, 3) OK_N(ValidateDevice, 2)
static void dev_SetRenderState(Ctx *c) { cnt(__func__); DEV_SYNC(); g7_render_state(ARG(1), ARG(2)); RETURN_STDCALL(3, DD_OK); }
static void dev_SetTextureStageState(Ctx *c) { cnt(__func__); DEV_SYNC(); g7_stage_state(ARG(1), ARG(2), ARG(3)); RETURN_STDCALL(4, DD_OK); }
static void dev_SetTexture(Ctx *c) { cnt(__func__); DEV_SYNC(); if (ARG(1) < 8) bound_tex[ARG(1)] = idx_of(ARG(2)); RETURN_STDCALL(3, DD_OK); }
static void dev_BeginScene(Ctx *c) { cnt(__func__); DEV_SYNC(); if (hw_begin()) g7_scene(1); RETURN_STDCALL(1, DD_OK); }
static void dev_EndScene(Ctx *c) { cnt(__func__); DEV_SYNC(); g7_scene(0); RETURN_STDCALL(1, DD_OK); }
static void dev_GetRenderState(Ctx *c) { cnt(__func__); DEV_SYNC(); M32(ARG(2)) = 0; RETURN_STDCALL(3, DD_OK); }
static void dev_GetTexture(Ctx *c) { cnt(__func__); DEV_SYNC(); M32(ARG(2)) = 0; RETURN_STDCALL(3, DD_OK); }
static void dev_GetTextureStageState(Ctx *c) { cnt(__func__); DEV_SYNC(); M32(ARG(3)) = 0; RETURN_STDCALL(4, DD_OK); }
static void dev_SetViewport(Ctx *c) { cnt(__func__); DEV_SYNC(); memcpy(dev_vp, RAM + ARG(1), 24); g7_viewport(dev_vp); RETURN_STDCALL(2, DD_OK); }
static void dev_GetViewport(Ctx *c) { cnt(__func__); DEV_SYNC(); memcpy(RAM + ARG(1), dev_vp, 24); RETURN_STDCALL(2, DD_OK); }
static void dev_GetDirect3D(Ctx *c) { cnt(__func__); DEV_SYNC(); M32(ARG(1)) = d3d7_object(); RETURN_STDCALL(2, DD_OK); }
static void dev_SetRenderTarget(Ctx *c) { cnt(__func__); DEV_SYNC(); dev_rt = idx_of(ARG(1)); M32(ARG(0) + 4) = (uint32_t)dev_rt; RETURN_STDCALL(3, DD_OK); }
static void dev_GetRenderTarget(Ctx *c) { cnt(__func__); DEV_SYNC();
    if (dev_rt < 0) { M32(ARG(1)) = 0; RETURN_STDCALL(2, DDERR_GENERIC); }
    objs[dev_rt].refs++;
    M32(ARG(1)) = objs[dev_rt].guest;
    RETURN_STDCALL(2, DD_OK);
}

/* Clear(count, rects (D3DRECT = x1,y1,x2,y2), flags, color ARGB, z, stencil) */
static void dev_Clear(Ctx *c) { cnt(__func__); DEV_SYNC();
    if ((ARG(3) & 1) && hw_begin() && hw_on()) {
        g7_clear(ARG(1), (const int32_t *)(RAM + ARG(2)), ARG(3), ARG(4));
        objs[hw_rt].gpu_newer = 1;
    } else if ((ARG(3) & 1) && dev_rt >= 0) {          /* D3DCLEAR_TARGET */
        DDObj *s = &objs[dev_rt];
        uint32_t argb = ARG(4), col = argb;
        if (s->pf.bpp == 16)
            col = ((argb >> 8) & 0xF800) | ((argb >> 5) & 0x07E0) | ((argb >> 3) & 0x001F);
        if (!ARG(1)) fill(s, (Rect){0, 0, (int32_t)s->w, (int32_t)s->h}, col);
        for (uint32_t i = 0; i < ARG(1); i++) {
            uint32_t r = ARG(2) + 16 * i;
            fill(s, (Rect){(int32_t)M32(r), (int32_t)M32(r + 4), (int32_t)M32(r + 8), (int32_t)M32(r + 12)}, col);
        }
    }
    RETURN_STDCALL(7, DD_OK);
}


/* bring-up probe: log each distinct value once */
static void seen(const char *what, uint32_t a, uint32_t b) {
    static uint64_t keys[512]; static int n;
    uint64_t k = ((uint64_t)(uintptr_t)what << 40) ^ ((uint64_t)a << 20) ^ b;
    for (int i = 0; i < n; i++) if (keys[i] == k) return;
    if (n < 512) keys[n++] = k;
    logf_("[probe] %s %08X %08X\n", what, a, b);
}
static void count_draw(const char *what) {
    static unsigned n;
    if (n++ % 1000 == 0) logf_("[ddraw] Direct3D %s ignored (%u draws so far)\n", what, n);
}
static void sync_textures(void) {
    for (int s = 0; s < 8; s++) {
        int i = bound_tex[s];
        DDObj *o = i >= 0 && i < nobj ? &objs[i] : NULL;
        if (!o || o->refs <= 0 || o->type != O_SURFACE || o->gpu_rt) { g7_texture(s, NULL, NULL, 0, NULL, 0, 0, 0, (G7Fmt){0}, NULL); continue; }
        if (o->key[0] && !o->key_dead) {           /* drawn into after loading: keep the original */
            if (!o->key_gen) o->key_gen = o->gen;
            else if (o->key_gen != o->gen) o->key_dead = 1;
        }
        g7_texture(s, &o->gpu, &o->gpu_gen, o->gen, RAM + o->mem, (int)o->w, (int)o->h, (int)o->pitch, g7fmt(o),
                   o->key[0] && !o->key_dead ? o->key : NULL);
    }
}
/* DrawPrimitive(type, fvf, vertices, count, flags) */
static void dev_DrawPrimitive(Ctx *c) {
    cnt(__func__); DEV_SYNC();
    if (hw_on()) {
        sync_textures();
        g7_draw(ARG(1), ARG(2), RAM + ARG(3), ARG(4), NULL, 0);
        objs[hw_rt].gpu_newer = 1;
    } else count_draw("DrawPrimitive");
    RETURN_STDCALL(6, DD_OK);
}
/* DrawIndexedPrimitive(type, fvf, vertices, count, indices, index count, flags) */
static void dev_DrawIndexedPrimitive(Ctx *c) {
    cnt(__func__); DEV_SYNC();
    if (hw_on()) {
        sync_textures();
        g7_draw(ARG(1), ARG(2), RAM + ARG(3), ARG(4), (const uint16_t *)(RAM + ARG(5)), ARG(6));
        objs[hw_rt].gpu_newer = 1;
    } else count_draw("DrawIndexedPrimitive");
    RETURN_STDCALL(8, DD_OK);
}
static void dev_DrawPrimitiveVB(Ctx *c)        { count_draw("DrawPrimitiveVB"); RETURN_STDCALL(6, DD_OK); }
static void dev_DrawIndexedPrimitiveVB(Ctx *c) { cnt(__func__); DEV_SYNC(); count_draw("DrawIndexedPrimitiveVB"); RETURN_STDCALL(8, DD_OK); }

/* EnumTextureFormats(callback(DDPIXELFORMAT *, context), context) */
static void dev_EnumTextureFormats(Ctx *c) { cnt(__func__); DEV_SYNC();
    static const uint32_t fmts[][6] = {   /* flags, bpp, r, g, b, a */
        {0x40, 16, 0xF800, 0x07E0, 0x001F, 0}, {0x40, 16, 0x7C00, 0x03E0, 0x001F, 0},
        {0x41, 16, 0x7C00, 0x03E0, 0x001F, 0x8000}, {0x41, 16, 0x0F00, 0x00F0, 0x000F, 0xF000},
        {0x40, 32, 0xFF0000, 0xFF00, 0xFF, 0}, {0x41, 32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000u}};
    uint32_t cb = ARG(1), ctx = ARG(2);
    for (int i = 0; i < 6; i++) {
        Ctx saved = *c;
        c->esp.d -= 64;
        uint32_t p = c->esp.d;
        memset(RAM + p, 0, 32);
        M32(p) = 32; M32(p + 4) = fmts[i][0]; M32(p + 12) = fmts[i][1];
        M32(p + 16) = fmts[i][2]; M32(p + 20) = fmts[i][3]; M32(p + 24) = fmts[i][4]; M32(p + 28) = fmts[i][5];
        uint32_t args[2] = {p, ctx};
        uint32_t r = guest_call(c, cb, 2, args);
        *c = saved;
        if (!r) break;
    }
    RETURN_STDCALL(3, DD_OK);
}

static const char *D3DDEV7_NAMES[] = {"QueryInterface", "AddRef", "Release", "GetCaps", "EnumTextureFormats",
    "BeginScene", "EndScene", "GetDirect3D", "SetRenderTarget", "GetRenderTarget", "Clear", "SetTransform",
    "GetTransform", "SetViewport", "MultiplyTransform", "GetViewport", "SetMaterial", "GetMaterial", "SetLight",
    "GetLight", "SetRenderState", "GetRenderState", "BeginStateBlock", "EndStateBlock", "PreLoad",
    "DrawPrimitive", "DrawIndexedPrimitive", "SetClipStatus", "GetClipStatus", "DrawPrimitiveStrided",
    "DrawIndexedPrimitiveStrided", "DrawPrimitiveVB", "DrawIndexedPrimitiveVB", "ComputeSphereVisibility",
    "GetTexture", "SetTexture", "GetTextureStageState", "SetTextureStageState", "ValidateDevice",
    "ApplyStateBlock", "CaptureStateBlock", "DeleteStateBlock", "CreateStateBlock", "Load", "LightEnable",
    "GetLightEnable", "SetClipPlane", "GetClipPlane", "GetInfo"};

static uint32_t vt_d3d;
static uint32_t make_vtable(const char *iface, const char **names, int n, const struct Impl *impl);

/* -------------------------------------------------------------- vtables */

static const char *DD_NAMES[] = {"QueryInterface", "AddRef", "Release", "Compact", "CreateClipper", "CreatePalette",
    "CreateSurface", "DuplicateSurface", "EnumDisplayModes", "EnumSurfaces", "FlipToGDISurface", "GetCaps",
    "GetDisplayMode", "GetFourCCCodes", "GetGDISurface", "GetMonitorFrequency", "GetScanLine",
    "GetVerticalBlankStatus", "Initialize", "RestoreDisplayMode", "SetCooperativeLevel", "SetDisplayMode",
    "WaitForVerticalBlank", "GetAvailableVidMem", "GetSurfaceFromDC", "RestoreAllSurfaces", "TestCooperativeLevel",
    "GetDeviceIdentifier", "StartModeTest", "EvaluateMode"};
static const char *SURF_NAMES[] = {"QueryInterface", "AddRef", "Release", "AddAttachedSurface", "AddOverlayDirtyRect",
    "Blt", "BltBatch", "BltFast", "DeleteAttachedSurface", "EnumAttachedSurfaces", "EnumOverlayZOrders", "Flip",
    "GetAttachedSurface", "GetBltStatus", "GetCaps", "GetClipper", "GetColorKey", "GetDC", "GetFlipStatus",
    "GetOverlayPosition", "GetPalette", "GetPixelFormat", "GetSurfaceDesc", "Initialize", "IsLost", "Lock",
    "ReleaseDC", "Restore", "SetClipper", "SetColorKey", "SetOverlayPosition", "SetPalette", "Unlock",
    "UpdateOverlay", "UpdateOverlayDisplay", "UpdateOverlayZOrder", "GetDDInterface", "PageLock", "PageUnlock",
    "SetSurfaceDesc", "SetPrivateData", "GetPrivateData", "FreePrivateData", "GetUniquenessValue",
    "ChangeUniquenessValue", "SetPriority", "GetPriority", "SetLOD", "GetLOD"};
static const char *CLIP_NAMES[] = {"QueryInterface", "AddRef", "Release", "GetClipList", "GetHWnd", "Initialize",
    "IsClipListChanged", "SetClipList", "SetHWnd"};
static const char *PAL_NAMES[] = {"QueryInterface", "AddRef", "Release", "GetCaps", "GetEntries", "Initialize",
    "SetEntries"};

/* unimplemented methods: one trap per vtable slot, reporting interface and method */
#define NTRAP 128
static const char *trap_iface[NTRAP], *trap_name[NTRAP];
#define TRAP(a, b) static void trap_##a##_##b(Ctx *c) {     fatal(c, "DirectDraw: %s::%s not implemented", trap_iface[a * 8 + b], trap_name[a * 8 + b]); }
#define T8(a) TRAP(a, 0) TRAP(a, 1) TRAP(a, 2) TRAP(a, 3) TRAP(a, 4) TRAP(a, 5) TRAP(a, 6) TRAP(a, 7)
T8(0) T8(1) T8(2) T8(3) T8(4) T8(5) T8(6) T8(7) T8(8) T8(9) T8(10) T8(11) T8(12) T8(13) T8(14) T8(15)
#define R8(a) trap_##a##_0, trap_##a##_1, trap_##a##_2, trap_##a##_3, trap_##a##_4, trap_##a##_5, trap_##a##_6,     trap_##a##_7,
static const GuestFn TRAPS[NTRAP] = {R8(0) R8(1) R8(2) R8(3) R8(4) R8(5) R8(6) R8(7) R8(8) R8(9) R8(10) R8(11)
                                     R8(12) R8(13) R8(14) R8(15)};
static int ntrap;


static uint32_t make_vtable(const char *iface, const char **names, int n, const struct Impl *impl) {
    uint32_t vt = guest_alloc(4u * (uint32_t)n);
    for (int i = 0; i < n; i++) {
        GuestFn fn = NULL;
        for (const Impl *p = impl; p->name; p++)
            if (!strcmp(p->name, names[i])) fn = p->fn;
        if (!fn) {
            if (ntrap == NTRAP) fatal(t_ctx, "DirectDraw: out of trap slots");
            trap_iface[ntrap] = iface; trap_name[ntrap] = names[i];
            fn = TRAPS[ntrap++];
        }
        M32(vt + 4u * i) = native_register(fn);
    }
    return vt;
}

#define N(a) ((int)(sizeof a / sizeof *a))

static void init_vtables(void) {
    if (vt_dd) return;
    static const Impl common[] = {{"QueryInterface", m_QueryInterface}, {"AddRef", m_AddRef}, {"Release", m_Release}};
    static const Impl dd[] = {{"QueryInterface", m_QueryInterface}, {"AddRef", m_AddRef}, {"Release", m_Release},
        {"CreateClipper", dd_CreateClipper}, {"CreatePalette", dd_CreatePalette}, {"CreateSurface", dd_CreateSurface},
        {"EnumDisplayModes", dd_EnumDisplayModes}, {"FlipToGDISurface", dd_FlipToGDISurface}, {"GetCaps", dd_GetCaps},
        {"GetDisplayMode", dd_GetDisplayMode}, {"GetMonitorFrequency", dd_GetMonitorFrequency},
        {"GetScanLine", dd_GetScanLine}, {"GetVerticalBlankStatus", dd_GetVerticalBlankStatus},
        {"RestoreDisplayMode", dd_RestoreDisplayMode}, {"SetCooperativeLevel", dd_SetCooperativeLevel},
        {"SetDisplayMode", dd_SetDisplayMode}, {"WaitForVerticalBlank", dd_WaitForVerticalBlank},
        {"GetAvailableVidMem", dd_GetAvailableVidMem}, {"RestoreAllSurfaces", dd_RestoreAllSurfaces},
        {"TestCooperativeLevel", dd_TestCooperativeLevel}, {"GetDeviceIdentifier", dd_GetDeviceIdentifier}, {0, 0}};
    static const Impl surf[] = {{"QueryInterface", m_QueryInterface}, {"AddRef", m_AddRef}, {"Release", m_Release},
        {"Blt", s_Blt}, {"BltFast", s_BltFast}, {"EnumAttachedSurfaces", s_EnumAttachedSurfaces},
        {"AddAttachedSurface", s_AddAttachedSurface}, {"DeleteAttachedSurface", s_DeleteAttachedSurface}, {"Flip", s_Flip}, {"GetAttachedSurface", s_GetAttachedSurface},
        {"GetBltStatus", s_GetBltStatus}, {"GetCaps", s_GetCaps}, {"GetClipper", s_GetClipper},
        {"GetColorKey", s_GetColorKey}, {"GetDC", s_GetDC}, {"GetFlipStatus", s_GetFlipStatus},
        {"GetPalette", s_GetPalette}, {"GetPixelFormat", s_GetPixelFormat}, {"GetSurfaceDesc", s_GetSurfaceDesc},
        {"IsLost", s_IsLost}, {"Lock", s_Lock}, {"ReleaseDC", s_ReleaseDC}, {"Restore", s_Restore},
        {"SetClipper", s_SetClipper}, {"SetColorKey", s_SetColorKey}, {"SetPalette", s_SetPalette},
        {"Unlock", s_Unlock}, {"GetDDInterface", s_GetDDInterface}, {"PageLock", s_PageLock},
        {"PageUnlock", s_PageUnlock}, {"SetPrivateData", s_SetPrivateData},
        {"GetPrivateData", s_GetPrivateData}, {"FreePrivateData", s_FreePrivateData}, {0, 0}};
    static const Impl clip[] = {{"QueryInterface", m_QueryInterface}, {"AddRef", m_AddRef}, {"Release", m_Release},
        {"SetHWnd", cl_SetHWnd}, {"GetHWnd", cl_GetHWnd}, {"IsClipListChanged", cl_IsClipListChanged}, {0, 0}};
    static const Impl pal[] = {{"QueryInterface", m_QueryInterface}, {"AddRef", m_AddRef}, {"Release", m_Release},
        {"GetCaps", pal_GetCaps}, {"GetEntries", pal_GetEntries}, {"SetEntries", pal_SetEntries}, {0, 0}};
    (void)common;
    vt_dd = make_vtable("IDirectDraw7", DD_NAMES, N(DD_NAMES), dd);
    vt_surf = make_vtable("IDirectDrawSurface7", SURF_NAMES, N(SURF_NAMES), surf);
    vt_clip = make_vtable("IDirectDrawClipper", CLIP_NAMES, N(CLIP_NAMES), clip);
    vt_pal = make_vtable("IDirectDrawPalette", PAL_NAMES, N(PAL_NAMES), pal);
    static const Impl d3d[] = {{"QueryInterface", d3d_QueryInterface}, {"AddRef", d3d_AddRef},
        {"Release", d3d_Release}, {"EnumDevices", d3d_EnumDevices}, {"CreateDevice", d3d_CreateDevice}, {"EnumZBufferFormats", d3d_EnumZBufferFormats},
        {"EvictManagedTextures", d3d_Evict}, {0, 0}};
    vt_d3d = make_vtable("IDirect3D7", D3D7_NAMES, N(D3D7_NAMES), d3d);
    static const Impl dev[] = {{"QueryInterface", d3d_QueryInterface}, {"AddRef", d3d_AddRef},
        {"Release", d3d_Release}, {"GetCaps", dev_GetCaps}, {"EnumTextureFormats", dev_EnumTextureFormats},
        {"SetTransform", dev_SetTransform}, {"GetTransform", dev_GetTransform}, {"MultiplyTransform", dev_MultiplyTransform}, {"SetMaterial", dev_SetMaterial}, {"GetMaterial", dev_GetMaterial}, {"SetLight", dev_SetLight}, {"GetLight", dev_GetLight}, {"SetRenderState", dev_SetRenderState}, {"GetRenderState", dev_GetRenderState}, {"BeginScene", dev_BeginScene}, {"EndScene", dev_EndScene}, {"SetTexture", dev_SetTexture}, {"GetTexture", dev_GetTexture}, {"SetTextureStageState", dev_SetTextureStageState}, {"GetTextureStageState", dev_GetTextureStageState}, {"LightEnable", dev_LightEnable}, {"SetClipStatus", dev_SetClipStatus}, {"PreLoad", dev_PreLoad}, {"SetClipPlane", dev_SetClipPlane}, {"ValidateDevice", dev_ValidateDevice}, {"SetViewport", dev_SetViewport}, {"GetViewport", dev_GetViewport}, {"GetDirect3D", dev_GetDirect3D}, {"SetRenderTarget", dev_SetRenderTarget}, {"GetRenderTarget", dev_GetRenderTarget}, {"Clear", dev_Clear}, {"DrawPrimitive", dev_DrawPrimitive}, {"DrawIndexedPrimitive", dev_DrawIndexedPrimitive}, {"DrawPrimitiveVB", dev_DrawPrimitiveVB}, {"DrawIndexedPrimitiveVB", dev_DrawIndexedPrimitiveVB}, {0, 0}};
    vt_d3ddev = make_vtable("IDirect3DDevice7", D3DDEV7_NAMES, N(D3DDEV7_NAMES), dev);
}

static uint32_t d3d7_object(void) {
    static uint32_t g;
    if (!g) { g = guest_alloc(16); M32(g) = vt_d3d; M32(g + 4) = 0; }
    return g;
}

/* ------------------------------------------------------------- entry points */

IMPORT(DDRAW, DirectDrawCreateEx) {
    /* guid, lplpDD, iid, outer */
    init_vtables();
    if (!IsEqualGUID((const GUID *)(RAM + ARG(2)), &IID_DD7)) fatal(c, "DirectDrawCreateEx: not IDirectDraw7");
    int i = new_obj(O_DD);
    M32(ARG(1)) = objs[i].guest;
    logf_("[ddraw] DirectDrawCreateEx -> %08X\n", objs[i].guest);
    RETURN_STDCALL(4, DD_OK);
}

/* DirectDrawEnumerateExA(callback, context, flags): one device, the primary display driver;
 * callback(GUID *, char *description, char *name, void *context, HMONITOR) */
IMPORT(DDRAW, DirectDrawEnumerateExA) {
    static uint32_t desc, name;
    if (!desc) { desc = guest_strdup("Primary Display Driver"); name = guest_strdup("display"); }
    uint32_t args[5] = {0, desc, name, ARG(1), 0};
    guest_call(c, ARG(0), 5, args);
    RETURN_STDCALL(3, DD_OK);
}
