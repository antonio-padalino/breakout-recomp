/* The game's hardware renderer (Direct3D 7 HAL device) on Direct3D 9 (refresh).
 *
 * ddraw.c keeps the DirectDraw/Direct3D 7 objects and forwards the device calls here. What the
 * game uses (seen with RECOMP_D3D_STATS): pre-transformed triangle fans (XYZRHW, diffuse,
 * specular, one texture), alpha blending and alpha test, one texture stage, no Z-buffer, GDI text
 * on the back buffer, and textures filled with Lock or GetDC.
 *
 * Higher resolution: the game keeps its 640x480 screen space, but its render target lives on the
 * GPU at the size it is shown at (the letterboxed rectangle in the window). Vertex positions are
 * scaled on the way in, so geometry and textures are drawn at the full output resolution.
 *
 * The back buffer's contents are the GPU render target's. CPU access to it (Lock, GetDC, Blt)
 * first reads the target back at game resolution (g7_readback); when the access ends,
 * g7_overlay draws only the pixels that changed on top of the target, so GDI text and
 * CPU-drawn parts keep their place without losing the high-resolution 3D underneath.
 *
 * The device is the presentation device of present_d3d9.c. A device reset (window resize) drops
 * GPU-only resources: the render target is saved through system memory and restored, and the
 * game's states are replayed from the copies kept here. */
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>

#include "runtime.h"

typedef struct G7Fmt { int bpp; uint32_t r, g, b, a; } G7Fmt;
typedef struct { IDirect3DTexture9 *tex; int w, h; } Twin;

IDirect3DDevice9 *d3dp_device(HWND hwnd, int cw, int ch);
int post9_bands(IDirect3DDevice9 *dev, int cw, int ch, RECT pic);
int post9_fxaa(IDirect3DDevice9 *dev, IDirect3DTexture9 *src, int sw, int sh, RECT dst, int cw, int ch);
int post9_effects(IDirect3DDevice9 *dev, IDirect3DSurface9 *bb, int cw, int ch, RECT dst);
void post9_menu(IDirect3DDevice9 *dev, int cw, int ch);
static int dump_surf(IDirect3DSurface9 *src, int w, int h, const char *path);
static char screen_path[MAX_PATH];        /* RECOMP_SHOT_SCREEN: dump the next presented picture */

static IDirect3DDevice9 *dev;
static IDirect3DSurface9 *rt;          /* the game's render target, rw x rh (multisampled if antialiased) */
static IDirect3DTexture9 *res_tex;     /* rt resolved (a texture: FXAA reads it at presentation) */
static IDirect3DSurface9 *res;         /* its surface, for copies */
static void release_res(void) {
    if (res) { IDirect3DSurface9_Release(res); res = NULL; }
    if (res_tex) { IDirect3DTexture9_Release(res_tex); res_tex = NULL; }
}
static D3DMULTISAMPLE_TYPE ms = (D3DMULTISAMPLE_TYPE)-1;
static IDirect3DSurface9 *down;        /* game-resolution copy target (render target) */
static IDirect3DSurface9 *sysrb;       /* game-resolution system-memory copy (survives resets) */
static IDirect3DTexture9 *ovl;         /* changed CPU pixels, game resolution */
static int gw = 640, gh = 480, rw, rh, saved, in_scene, bound;
static float sx = 1, sy = 1;

/* the game's state, replayed after a reset and after the overlay pass */
static uint32_t rs_val[256], tss_val[8][32], samp_val[8][16];
static uint8_t rs_has[256], tss_has[8][32], samp_has[8][16];
static IDirect3DBaseTexture9 *cur_tex[8];
static DWORD cur_fvf;
static int hd_stage[8];                 /* the stage samples an HD page (trilinear) */
static uint32_t vp_game[6] = {0, 0, 640, 480, 0, 0x3F800000u};

int g7_ready(void) { return dev && rt; }

/* ------------------------------------------------------------------ formats */
static int ctz32(uint32_t m) { int n = 0; if (!m) return 0; while (!(m & 1)) { m >>= 1; n++; } return n; }
static int pop32(uint32_t m) { int n = 0; while (m) { n += m & 1; m >>= 1; } return n; }
static uint32_t expand(uint32_t v, uint32_t m) {          /* channel under mask m -> 8 bits */
    if (!m) return 0;
    int s = ctz32(m), b = pop32(m);
    v = (v & m) >> s;
    if (b >= 8) return v >> (b - 8);
    uint32_t r = v << (8 - b);
    for (int k = b; k < 8; k += b) r |= (v << (8 - b)) >> k;
    return r & 255;
}
static uint32_t to_argb(uint32_t v, const G7Fmt *f) {
    uint32_t a = f->a ? expand(v, f->a) : 255;
    return a << 24 | expand(v, f->r) << 16 | expand(v, f->g) << 8 | expand(v, f->b);
}
static uint32_t pack(uint32_t argb, uint32_t m) {          /* 8-bit channel -> mask m */
    if (!m) return 0;
    int b = pop32(m);
    return (b >= 8 ? argb << (b - 8) : argb >> (8 - b)) << ctz32(m) & m;
}
static uint32_t from_argb(uint32_t argb, const G7Fmt *f) {
    return pack(argb >> 16 & 255, f->r) | pack(argb >> 8 & 255, f->g) | pack(argb & 255, f->b) |
           pack(argb >> 24, f->a);
}

/* 16-bit formats convert through a table, cached per format */
static const uint32_t *lut16(const G7Fmt *f) {
    static struct { G7Fmt f; uint32_t *t; } cache[6];
    for (int i = 0; i < 6; i++) {
        if (cache[i].t && !memcmp(&cache[i].f, f, sizeof *f)) return cache[i].t;
        if (!cache[i].t) {
            cache[i].f = *f;
            cache[i].t = malloc(65536 * 4);
            for (uint32_t v = 0; v < 65536; v++) cache[i].t[v] = to_argb(v, f);
            return cache[i].t;
        }
    }
    return NULL;
}

static void convert_row(uint32_t *out, const uint8_t *src, int w, const G7Fmt *f) {
    if (f->bpp == 16) {
        const uint32_t *t = lut16(f);
        const uint16_t *s = (const uint16_t *)src;
        if (t) { for (int x = 0; x < w; x++) out[x] = t[s[x]]; return; }
        for (int x = 0; x < w; x++) out[x] = to_argb(s[x], f);
    } else if (f->bpp == 32) {
        const uint32_t *s = (const uint32_t *)src;
        if (f->r == 0xFF0000 && f->g == 0xFF00 && f->b == 0xFF) {
            uint32_t a = f->a == 0xFF000000u ? 0 : 0xFF000000u;
            for (int x = 0; x < w; x++) out[x] = s[x] | a;
        } else {
            for (int x = 0; x < w; x++) out[x] = to_argb(s[x], f);
        }
    } else if (f->bpp == 24) {
        for (int x = 0; x < w; x++) out[x] = to_argb(src[3 * x] | src[3 * x + 1] << 8 | src[3 * x + 2] << 16, f);
    } else {
        memset(out, 0, (size_t)w * 4);
    }
}

/* -------------------------------------------------------------------- state */
static const uint8_t RS_PASS[256] = {          /* render states with the same meaning in D3D9 */
    [7] = 1, [8] = 1, [9] = 1, [14] = 1, [15] = 1, [16] = 1, [19] = 1, [20] = 1, [22] = 1, [23] = 1, [24] = 1,
    [25] = 1, [26] = 1, [27] = 1, [28] = 1, [29] = 1, [34] = 1, [35] = 1, [36] = 1, [37] = 1, [38] = 1, [48] = 1,
    [52] = 1, [53] = 1, [54] = 1, [55] = 1, [56] = 1, [57] = 1, [58] = 1, [59] = 1, [60] = 1,
    [128] = 1, [129] = 1, [130] = 1, [131] = 1, [132] = 1, [133] = 1, [134] = 1, [135] = 1, [136] = 1,
    [137] = 1, [139] = 1, [140] = 1, [141] = 1, [142] = 1, [143] = 1, [145] = 1, [146] = 1, [147] = 1, [148] = 1,
    [151] = 1, [152] = 1};

static void apply_rs(uint32_t st, uint32_t v) {
    if (st == 7) v = 0;                          /* no depth buffer: the game never enables Z */
    IDirect3DDevice9_SetRenderState(dev, (D3DRENDERSTATETYPE)st, v);
}
static void apply_samp(uint32_t stage, uint32_t type, uint32_t v) {
    IDirect3DDevice9_SetSamplerState(dev, stage, (D3DSAMPLERSTATETYPE)type, v);
}

void g7_render_state(uint32_t st, uint32_t v) {
    if (st >= 256 || !RS_PASS[st]) return;
    rs_val[st] = v; rs_has[st] = 1;
    if (dev) apply_rs(st, v);
}

/* D3D7 texture stage states 1-11 and 22-24 are D3D9 stage states; 12-21 became sampler states */
void g7_stage_state(uint32_t stage, uint32_t type, uint32_t v) {
    if (stage >= 8 || type >= 32) return;
    int samp = 0;
    uint32_t sv = v;
    switch (type) {
    case 12: g7_stage_state(stage, 13, v); g7_stage_state(stage, 14, v); return;   /* ADDRESS */
    case 13: samp = D3DSAMP_ADDRESSU; break;
    case 14: samp = D3DSAMP_ADDRESSV; break;
    case 15: samp = D3DSAMP_BORDERCOLOR; break;
    case 16: samp = D3DSAMP_MAGFILTER; sv = v == 1 ? 1 : v == 5 ? 3 : 2; break;   /* TFG_* */
    case 17: samp = D3DSAMP_MINFILTER; sv = v == 1 ? 1 : v == 3 ? 3 : 2; break;   /* TFN_* */
    case 18: samp = D3DSAMP_MIPFILTER; sv = v ? v - 1 : 0; break;                 /* TFP_* */
    case 19: samp = D3DSAMP_MIPMAPLODBIAS; break;
    case 20: samp = D3DSAMP_MAXMIPLEVEL; break;
    case 21: samp = D3DSAMP_MAXANISOTROPY; break;
    default:
        if (type > 24) return;
        tss_val[stage][type] = v; tss_has[stage][type] = 1;
        if (dev) IDirect3DDevice9_SetTextureStageState(dev, stage, (D3DTEXTURESTAGESTATETYPE)type, v);
        return;
    }
    samp_val[stage][samp] = sv; samp_has[stage][samp] = 1;
    if (dev && !(hd_stage[stage] && samp == D3DSAMP_MIPFILTER))
        apply_samp(stage, (uint32_t)samp, sv);
}

static void replay_state(void) {
    for (uint32_t i = 0; i < 256; i++) if (rs_has[i]) apply_rs(i, rs_val[i]);
    for (uint32_t s = 0; s < 8; s++) {
        for (uint32_t t = 0; t < 32; t++)
            if (tss_has[s][t]) IDirect3DDevice9_SetTextureStageState(dev, s, (D3DTEXTURESTAGESTATETYPE)t, tss_val[s][t]);
        for (uint32_t t = 0; t < 16; t++) if (samp_has[s][t]) apply_samp(s, t, samp_val[s][t]);
    }
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_LIGHTING, rs_has[137] ? rs_val[137] : TRUE);
    /* [effects] atoc = 1 (default, as in the Taz recomp): alpha-to-coverage, the driver hack
     * behind D3DRS_ADAPTIVETESS_Y = 'ATOC'. Alpha-tested cut-outs (the HD pages' smooth alpha)
     * get anti-aliased edges under MSAA instead of a hard stair-stepped cut */
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ADAPTIVETESS_Y, post9_atoc_on() && (int)ms > 0 ? (DWORD)MAKEFOURCC('A', 'T', 'O', 'C') : 0);
    memset(cur_tex, 0, sizeof cur_tex);
    memset(hd_stage, 0, sizeof hd_stage);
    for (int s = 0; s < 8; s++) IDirect3DDevice9_SetTexture(dev, (DWORD)s, NULL);
    cur_fvf = 0;
}

/* -------------------------------------------------------- render target */
static void bind_rt(void) {
    if (bound) return;
    IDirect3DDevice9_SetRenderTarget(dev, 0, rt);
    D3DVIEWPORT9 v;
    float x0 = (float)vp_game[0] * sx, y0 = (float)vp_game[1] * sy;
    float x1 = (float)(vp_game[0] + vp_game[2]) * sx, y1 = (float)(vp_game[1] + vp_game[3]) * sy;
    v.X = (DWORD)(x0 + 0.5f); v.Y = (DWORD)(y0 + 0.5f);
    v.Width = (DWORD)(x1 + 0.5f) - v.X; v.Height = (DWORD)(y1 + 0.5f) - v.Y;
    if (v.X + v.Width > (DWORD)rw) v.Width = (DWORD)rw - v.X;
    if (v.Y + v.Height > (DWORD)rh) v.Height = (DWORD)rh - v.Y;
    memcpy(&v.MinZ, &vp_game[4], 4); memcpy(&v.MaxZ, &vp_game[5], 4);
    IDirect3DDevice9_SetViewport(dev, &v);
    bound = 1;
}

void g7_viewport(const uint32_t vp[6]) {
    memcpy(vp_game, vp, sizeof vp_game);
    bound = 0;
    if (g7_ready()) bind_rt();
}

static void scene_pause(int pause) {          /* copies run outside BeginScene/EndScene */
    if (!in_scene) return;
    if (pause) IDirect3DDevice9_EndScene(dev); else IDirect3DDevice9_BeginScene(dev);
}

/* the game-resolution helpers (copy target, system-memory copy, overlay texture) */
static int ensure_game_size(void) {
    if (!down && FAILED(IDirect3DDevice9_CreateRenderTarget(dev, (UINT)gw, (UINT)gh, D3DFMT_X8R8G8B8,
                                                            D3DMULTISAMPLE_NONE, 0, FALSE, &down, NULL)))
        return 0;
    if (!sysrb && FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(dev, (UINT)gw, (UINT)gh, D3DFMT_X8R8G8B8,
                                                                      D3DPOOL_SYSTEMMEM, &sysrb, NULL)))
        return 0;
    if (!ovl && FAILED(IDirect3DDevice9_CreateTexture(dev, (UINT)gw, (UINT)gh, 1, 0, D3DFMT_A8R8G8B8,
                                                      D3DPOOL_MANAGED, &ovl, NULL)))
        return 0;
    return 1;
}

/* [display] antialias = 0, 2, 4 or 8 samples (default 4), as far as the GPU supports it */
static void pick_msaa(void) {
    if ((int)ms >= 0) return;
    int want = setting_int("display", "antialias", 4);
    IDirect3D9 *d3d = NULL;
    IDirect3DDevice9_GetDirect3D(dev, &d3d);
    ms = D3DMULTISAMPLE_NONE;
    for (int n = want >= 8 ? 8 : want >= 4 ? 4 : want >= 2 ? 2 : 0; n >= 2 && d3d; n /= 2)
        if (SUCCEEDED(IDirect3D9_CheckDeviceMultiSampleType(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
                                                            TRUE, (D3DMULTISAMPLE_TYPE)n, NULL))) {
            ms = (D3DMULTISAMPLE_TYPE)n;
            break;
        }
    if (d3d) IDirect3D9_Release(d3d);
    logf_("[d3d7] antialiasing: %s\n", ms ? (ms == 8 ? "8x" : ms == 4 ? "4x" : "2x") : "off");
}

/* the render target as a plain surface (resolving the multisampled one) */
static IDirect3DSurface9 *resolved(void) {
    if (!res) return rt;
    scene_pause(1);
    IDirect3DDevice9_StretchRect(dev, rt, NULL, res, NULL, D3DTEXF_NONE);
    scene_pause(0);
    return res;
}

/* window resize: keep the picture through system memory, drop what lives only on the GPU */
void g7_device_reset(void) {
    if (!dev) return;
    if (rt && ensure_game_size()) {
        scene_pause(1);
        saved = SUCCEEDED(IDirect3DDevice9_StretchRect(dev, resolved(), NULL, down, NULL, D3DTEXF_LINEAR)) &&
                SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(dev, down, sysrb));
        scene_pause(0);
    }
    if (in_scene) { IDirect3DDevice9_EndScene(dev); in_scene = 0; }
    if (rt) { IDirect3DSurface9_Release(rt); rt = NULL; }
    release_res();
    if (down) { IDirect3DSurface9_Release(down); down = NULL; }
    bound = 0; rw = rh = 0;
}

static int ensure_rt(int w, int h) {
    if (rt && w == rw && h == rh) return 1;
    pick_msaa();
    IDirect3DSurface9 *n = NULL, *nres = NULL;
    IDirect3DTexture9 *ntex = NULL;
    if (FAILED(IDirect3DDevice9_CreateRenderTarget(dev, (UINT)w, (UINT)h, D3DFMT_X8R8G8B8, ms, 0, FALSE, &n, NULL)) ||
        FAILED(IDirect3DDevice9_CreateTexture(dev, (UINT)w, (UINT)h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8,
                                              D3DPOOL_DEFAULT, &ntex, NULL)) ||
        FAILED(IDirect3DTexture9_GetSurfaceLevel(ntex, 0, &nres))) {
        logf_("[d3d7] render target %dx%d failed\n", w, h);
        if (n) IDirect3DSurface9_Release(n);
        if (ntex) IDirect3DTexture9_Release(ntex);
        return rt != NULL;
    }
    IDirect3DDevice9_SetRenderTarget(dev, 0, n);
    IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
    if (rt) {                                 /* resized: carry the picture over */
        IDirect3DDevice9_StretchRect(dev, resolved(), NULL, n, NULL, D3DTEXF_LINEAR);
        IDirect3DSurface9_Release(rt);
        release_res();
    } else if (saved && ensure_game_size()) { /* after a reset */
        if (SUCCEEDED(IDirect3DDevice9_UpdateSurface(dev, sysrb, NULL, down, NULL)))
            IDirect3DDevice9_StretchRect(dev, down, NULL, n, NULL, D3DTEXF_LINEAR);
    }
    saved = 0;
    if (!rw) logf_("[d3d7] rendering at %dx%d (game %dx%d)\n", w, h, gw, gh);
    rt = n; res = nres; res_tex = ntex; rw = w; rh = h;
    sx = (float)rw / (float)gw; sy = (float)rh / (float)gh;
    bound = 0;
    return 1;
}

/* every frame start (BeginScene, Clear): the device, at the client size, and the render target */
int g7_begin(HWND hwnd, int cw, int ch, int game_w, int game_h, int want_w, int want_h) {
    if (!in_scene || !dev) {
        IDirect3DDevice9 *d = d3dp_device(hwnd, cw, ch);
        if (!d) return 0;
        if (d != dev) { dev = d; replay_state(); logf_("[d3d7] hardware renderer on Direct3D 9\n"); }
        else if (!rt) replay_state();          /* after a reset the device states are defaults */
    }
    if (game_w != gw || game_h != gh) {
        gw = game_w; gh = game_h;
        if (down) { IDirect3DSurface9_Release(down); down = NULL; }
        if (sysrb) { IDirect3DSurface9_Release(sysrb); sysrb = NULL; }
        if (ovl) { IDirect3DTexture9_Release(ovl); ovl = NULL; }
        saved = 0;
        if (rt) { IDirect3DSurface9_Release(rt); rt = NULL; rw = rh = 0; }
        release_res();
    }
    if (want_w < gw) want_w = gw;
    if (want_h < gh) want_h = gh;
    if (!in_scene && !ensure_rt(want_w, want_h)) return 0;
    if (!rt) return 0;
    bind_rt();
    return 1;
}

void g7_scene(int begin) {
    if (!g7_ready()) return;
    if (begin && !in_scene) { bind_rt(); in_scene = SUCCEEDED(IDirect3DDevice9_BeginScene(dev)); }
    else if (!begin && in_scene) { IDirect3DDevice9_EndScene(dev); in_scene = 0; }
}

/* Clear(count, D3DRECTs in game pixels, flags, color): the colour part, scaled */
void g7_clear(uint32_t n, const int32_t *rects, uint32_t flags, uint32_t argb) {
    if (!g7_ready() || !(flags & D3DCLEAR_TARGET)) return;
    bind_rt();
    if (!n) { IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, argb, 1.0f, 0); return; }
    D3DRECT r[16];
    for (uint32_t done = 0; done < n;) {
        uint32_t k = n - done > 16 ? 16 : n - done;
        for (uint32_t i = 0; i < k; i++) {
            const int32_t *g = rects + 4 * (done + i);
            r[i].x1 = (LONG)(g[0] * sx + 0.5f); r[i].y1 = (LONG)(g[1] * sy + 0.5f);
            r[i].x2 = (LONG)(g[2] * sx + 0.5f); r[i].y2 = (LONG)(g[3] * sy + 0.5f);
        }
        IDirect3DDevice9_Clear(dev, k, r, D3DCLEAR_TARGET, argb, 1.0f, 0);
        done += k;
    }
}

/* ----------------------------------------------------------------- textures */
void g7_free_texture(void **twin) {
    Twin *t = *twin;
    if (!t) return;
    for (int s = 0; s < 8; s++)
        if (cur_tex[s] == (IDirect3DBaseTexture9 *)t->tex) { cur_tex[s] = NULL; if (dev) IDirect3DDevice9_SetTexture(dev, (DWORD)s, NULL); }
    if (t->tex) IDirect3DTexture9_Release(t->tex);
    free(t);
    *twin = NULL;
}

/* bind the stage's texture, uploading the surface's pixels when they changed (gen) */
/* HD replacements: game\textures\hd\<key>.dds (32-bit BGRA with mips, tools/hd_textures.py),
 * keyed by the texture page's file (texkeys.c). [display] hd_textures=0 turns them off. Pages
 * seen while playing are dumped once to game\textures\dump\<key>.bin (the tool's input format:
 * magic, width, height, D3DFORMAT 21/22, then BGRA rows); [display] dump_textures=0 stops it. */
static struct { char key[40]; IDirect3DTexture9 *tex; } hd_cache[256];
static int n_hd, hd_on = -1, dump_on = -1;

static IDirect3DTexture9 *load_dds(const char *key) {
    char path[MAX_PATH];
    snprintf(path, sizeof path, "game\\textures\\hd\\%s.dds", key);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    uint32_t hd[32];
    IDirect3DTexture9 *t = NULL;
    if (fread(hd, 4, 32, f) != 32 || hd[0] != 0x20534444u || hd[22] != 32 || hd[23] != 0x00FF0000u) {
        logf_("[d3d7] %s: not a 32-bit BGRA DDS\n", path);
        fclose(f);
        return NULL;
    }
    uint32_t h = hd[3], w = hd[4], levels = hd[7] ? hd[7] : 1;
    if (FAILED(IDirect3DDevice9_CreateTexture(dev, w, h, levels, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t, NULL))) {
        fclose(f);
        return NULL;
    }
    for (uint32_t l = 0; l < levels; l++) {
        uint32_t lw = w >> l ? w >> l : 1, lh = h >> l ? h >> l : 1;
        D3DLOCKED_RECT lr;
        if (FAILED(IDirect3DTexture9_LockRect(t, l, &lr, NULL, 0))) break;
        for (uint32_t y = 0; y < lh; y++)
            if (fread((uint8_t *)lr.pBits + (size_t)y * lr.Pitch, 4, lw, f) != lw) break;
        IDirect3DTexture9_UnlockRect(t, l);
    }
    fclose(f);
    return t;
}

static IDirect3DTexture9 *hd_find(const char *key) {
    if (hd_on < 0) hd_on = setting_int("display", "hd_textures", 1);
    if (!hd_on) return NULL;
    for (int i = 0; i < n_hd; i++) if (!strcmp(hd_cache[i].key, key)) return hd_cache[i].tex;
    IDirect3DTexture9 *t = load_dds(key);               /* NULL is cached too: no file */
    if (n_hd < 256) { strcpy(hd_cache[n_hd].key, key); hd_cache[n_hd++].tex = t; }
    if (t) logf_("[d3d7] HD texture %s\n", key);
    return t;
}

static void dump_page(const char *key, const uint8_t *px, int w, int h, int pitch, const G7Fmt *f) {
    if (dump_on < 0) dump_on = setting_int("display", "dump_textures", 1);
    if (!dump_on) return;
    static char done[256][40];
    static int n_done;
    for (int i = 0; i < n_done; i++) if (!strcmp(done[i], key)) return;
    if (n_done < 256) strcpy(done[n_done++], key);
    char path[MAX_PATH];
    snprintf(path, sizeof path, "game\\textures\\dump\\%s.bin", key);
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return;
    CreateDirectoryA("game\\textures", NULL);
    CreateDirectoryA("game\\textures\\dump", NULL);
    FILE *o = fopen(path, "wb");
    if (!o) return;
    uint32_t hdr[4] = {0x58545A54u, (uint32_t)w, (uint32_t)h, f->a ? 21u : 22u};
    fwrite(hdr, 4, 4, o);
    uint32_t *row = malloc((size_t)w * 4);
    for (int y = 0; y < h; y++) { convert_row(row, px + y * pitch, w, f); fwrite(row, 4, (size_t)w, o); }
    free(row);
    fclose(o);
    logf_("[d3d7] dumped texture page %s (%dx%d)\n", key, w, h);
}

/* HD pages are sampled with the game's own filters and only their full-size level. The pages
 * are atlases of small pictures: smaller mips blend the neighbouring cells into each picture's
 * edges (seams on the sea), and so does bilinear filtering where the game chose point sampling
 * (dark specks under the menu letters, whose quads end exactly on a cell border). */
static void hd_sampler(int stage, int hd) {
    if (hd_stage[stage] == hd) return;
    hd_stage[stage] = hd;
    apply_samp((uint32_t)stage, D3DSAMP_MIPFILTER,
               hd ? D3DTEXF_NONE : samp_has[stage][D3DSAMP_MIPFILTER] ? samp_val[stage][D3DSAMP_MIPFILTER] : D3DTEXF_NONE);
}

/* bind the stage's texture, uploading the surface's pixels when they changed (gen) */
void g7_texture(int stage, void **twin, uint32_t *twin_gen, uint32_t gen, const uint8_t *px, int w, int h, int pitch,
                G7Fmt f, const char *key) {
    if (!dev || stage < 0 || stage >= 8) return;
    IDirect3DBaseTexture9 *want = NULL;
    IDirect3DTexture9 *hd = NULL;
    if (px) {
        Twin *t = *twin;
        if (t && (t->w != w || t->h != h)) { g7_free_texture(twin); t = NULL; }
        if (!t) {
            t = calloc(1, sizeof *t);
            if (FAILED(IDirect3DDevice9_CreateTexture(dev, (UINT)w, (UINT)h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                                      &t->tex, NULL))) {
                logf_("[d3d7] texture %dx%d failed\n", w, h);
                free(t);
                return;
            }
            t->w = w; t->h = h;
            *twin = t;
            *twin_gen = gen - 1;
        }
        if (*twin_gen != gen) {
            D3DLOCKED_RECT lr;
            if (SUCCEEDED(IDirect3DTexture9_LockRect(t->tex, 0, &lr, NULL, 0))) {
                for (int y = 0; y < h; y++)
                    convert_row((uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch), px + y * pitch, w, &f);
                IDirect3DTexture9_UnlockRect(t->tex, 0);
            }
            *twin_gen = gen;
            if (key) dump_page(key, px, w, h, pitch, &f);
        }
        if (key) hd = hd_find(key);
        want = hd ? (IDirect3DBaseTexture9 *)hd : (IDirect3DBaseTexture9 *)t->tex;
    }
    if (cur_tex[stage] != want) { IDirect3DDevice9_SetTexture(dev, (DWORD)stage, want); cur_tex[stage] = want; }
    hd_sampler(stage, hd != NULL);
}

/* -------------------------------------------------------------------- draws */
static int fvf_stride(uint32_t fvf) {
    int n = 0;
    switch (fvf & 0xE) {
    case 0x2: n = 12; break;               /* XYZ */
    case 0x4: n = 16; break;               /* XYZRHW */
    case 0x6: case 0x8: case 0xA: case 0xC: case 0xE: n = 12 + 4 * (((fvf & 0xE) - 4) / 2); break;   /* XYZB1..5 */
    }
    if (fvf & 0x10) n += 12;               /* NORMAL */
    if (fvf & 0x20) n += 4;                /* PSIZE (reserved1 in D3D7) */
    if (fvf & 0x40) n += 4;                /* DIFFUSE */
    if (fvf & 0x80) n += 4;                /* SPECULAR */
    int ntex = (fvf >> 8) & 15;
    for (int i = 0; i < ntex; i++) {
        static const int SIZE[4] = {8, 12, 16, 4};
        n += SIZE[(fvf >> (16 + 2 * i)) & 3];
    }
    return n;
}

static uint32_t prim_count(uint32_t type, uint32_t n) {
    switch (type) {
    case 1: return n;
    case 2: return n / 2;
    case 3: return n ? n - 1 : 0;
    case 4: return n / 3;
    case 5: case 6: return n >= 2 ? n - 2 : 0;
    }
    return 0;
}

void g7_draw(uint32_t type, uint32_t fvf, const uint8_t *verts, uint32_t nverts, const uint16_t *idx, uint32_t nidx) {
    if (!g7_ready() || !in_scene) return;
    if ((fvf & 0xE) != 0x4) {
        static int warned;
        if (!warned++) logf_("[d3d7] untransformed vertices (fvf %X) not supported: skipped\n", fvf);
        return;
    }
    static uint8_t *buf;
    static size_t cap;
    int stride = fvf_stride(fvf);
    size_t size = (size_t)stride * nverts;
    if (size > cap) { free(buf); cap = size * 2; buf = malloc(cap); }
    memcpy(buf, verts, size);
    for (uint32_t i = 0; i < nverts; i++) {          /* game pixels -> render-target pixels */
        float *p = (float *)(buf + (size_t)stride * i);
        p[0] = (p[0] + 0.5f) * sx - 0.5f;
        p[1] = (p[1] + 0.5f) * sy - 0.5f;
    }
    bind_rt();
    if (cur_fvf != fvf) { IDirect3DDevice9_SetFVF(dev, fvf); cur_fvf = fvf; }
    uint32_t prims = prim_count(type, idx ? nidx : nverts);
    if (!prims) return;
    if (idx)
        IDirect3DDevice9_DrawIndexedPrimitiveUP(dev, (D3DPRIMITIVETYPE)type, 0, nverts, prims, idx, D3DFMT_INDEX16, buf,
                                                (UINT)stride);
    else
        IDirect3DDevice9_DrawPrimitiveUP(dev, (D3DPRIMITIVETYPE)type, prims, buf, (UINT)stride);
}

/* ---------------------------------------------------------- CPU access */
/* the render target at game resolution, in the surface's format */
int g7_readback(uint8_t *dst, int pitch, G7Fmt f) {
    if (!g7_ready() || !ensure_game_size()) return 0;
    scene_pause(1);
    IDirect3DSurface9 *src = resolved();
    HRESULT r = rw == gw && rh == gh ? IDirect3DDevice9_GetRenderTargetData(dev, src, sysrb)
                                     : IDirect3DDevice9_StretchRect(dev, src, NULL, down, NULL, D3DTEXF_LINEAR);
    if (SUCCEEDED(r) && !(rw == gw && rh == gh)) r = IDirect3DDevice9_GetRenderTargetData(dev, down, sysrb);
    scene_pause(0);
    if (FAILED(r)) return 0;
    D3DLOCKED_RECT lr;
    if (FAILED(IDirect3DSurface9_LockRect(sysrb, &lr, NULL, D3DLOCK_READONLY))) return 0;
    for (int y = 0; y < gh; y++) {
        const uint32_t *s = (const uint32_t *)((const uint8_t *)lr.pBits + y * lr.Pitch);
        uint8_t *d = dst + y * pitch;
        if (f.bpp == 16) for (int x = 0; x < gw; x++) ((uint16_t *)d)[x] = (uint16_t)from_argb(s[x], &f);
        else if (f.bpp == 32) for (int x = 0; x < gw; x++) ((uint32_t *)d)[x] = from_argb(s[x], &f);
    }
    IDirect3DSurface9_UnlockRect(sysrb);
    return 1;
}

static void put_rs(D3DRENDERSTATETYPE st, DWORD v) { IDirect3DDevice9_SetRenderState(dev, st, v); }
static void back_rs(D3DRENDERSTATETYPE st, DWORD def) { put_rs(st, rs_has[st] ? rs_val[st] : def); }

/* draw the pixels that differ between `now` and `before` (game resolution) over the target */
void g7_overlay(const uint8_t *now, const uint8_t *before, int pitch, G7Fmt f) {
    if (!g7_ready() || !ensure_game_size()) return;
    int B = f.bpp / 8, any = 0;
    D3DLOCKED_RECT lr;
    if (FAILED(IDirect3DTexture9_LockRect(ovl, 0, &lr, NULL, 0))) return;
    for (int y = 0; y < gh; y++) {
        uint32_t *out = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
        const uint8_t *a = now + y * pitch, *b = before + y * pitch;
        if (!memcmp(a, b, (size_t)gw * B)) { memset(out, 0, (size_t)gw * 4); continue; }
        convert_row(out, a, gw, &f);
        for (int x = 0; x < gw; x++)
            if (!memcmp(a + x * B, b + x * B, (size_t)B)) out[x] = 0;
            else { out[x] |= 0xFF000000u; any = 1; }
    }
    IDirect3DTexture9_UnlockRect(ovl, 0);
    if (!any) return;

    int was = in_scene;
    if (!was) IDirect3DDevice9_BeginScene(dev);
    bind_rt();
    put_rs(D3DRS_ALPHATESTENABLE, TRUE); put_rs(D3DRS_ALPHAREF, 0); put_rs(D3DRS_ALPHAFUNC, D3DCMP_GREATER);
    put_rs(D3DRS_ALPHABLENDENABLE, FALSE); put_rs(D3DRS_CULLMODE, D3DCULL_NONE); put_rs(D3DRS_FOGENABLE, FALSE);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    IDirect3DDevice9_SetTextureStageState(dev, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    IDirect3DDevice9_SetTextureStageState(dev, 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    apply_samp(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT); apply_samp(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    apply_samp(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP); apply_samp(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    IDirect3DDevice9_SetTexture(dev, 0, (IDirect3DBaseTexture9 *)ovl);
    IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZRHW | D3DFVF_TEX1);
    D3DVIEWPORT9 full = {0, 0, (DWORD)rw, (DWORD)rh, 0, 1};
    IDirect3DDevice9_SetViewport(dev, &full);
    float x1 = (float)rw - 0.5f, y1 = (float)rh - 0.5f;
    float q[4][6] = {{-0.5f, -0.5f, 0, 1, 0, 0}, {x1, -0.5f, 0, 1, 1, 0}, {-0.5f, y1, 0, 1, 0, 1}, {x1, y1, 0, 1, 1, 1}};
    IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, q, sizeof q[0]);
    if (!was) IDirect3DDevice9_EndScene(dev);

    /* back to the game's state */
    back_rs(D3DRS_ALPHATESTENABLE, FALSE); back_rs(D3DRS_ALPHAREF, 0); back_rs(D3DRS_ALPHAFUNC, D3DCMP_ALWAYS);
    back_rs(D3DRS_ALPHABLENDENABLE, FALSE); back_rs(D3DRS_CULLMODE, D3DCULL_CCW); back_rs(D3DRS_FOGENABLE, FALSE);
    static const DWORD TSS_DEF[2][7] = {{0, D3DTOP_MODULATE, D3DTA_TEXTURE, 0, D3DTOP_SELECTARG1, D3DTA_TEXTURE, 0},
                                         {0, D3DTOP_DISABLE, 0, 0, 0, 0, 0}};
    for (int s = 0; s < 2; s++)
        for (int t = 1; t <= 5; t++)
            if (s == 0 || t == 1)
                IDirect3DDevice9_SetTextureStageState(dev, (DWORD)s, (D3DTEXTURESTAGESTATETYPE)t,
                                                      tss_has[s][t] ? tss_val[s][t] : TSS_DEF[s][t]);
    static const int SAMP[4] = {D3DSAMP_MAGFILTER, D3DSAMP_MINFILTER, D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV};
    static const DWORD SAMP_DEF[4] = {D3DTEXF_POINT, D3DTEXF_POINT, D3DTADDRESS_WRAP, D3DTADDRESS_WRAP};
    for (int i = 0; i < 4; i++) apply_samp(0, (uint32_t)SAMP[i], samp_has[0][SAMP[i]] ? samp_val[0][SAMP[i]] : SAMP_DEF[i]);
    IDirect3DDevice9_SetTexture(dev, 0, cur_tex[0]);
    hd_stage[0] = 0;
    cur_fvf = 0;
    bound = 0;
    bind_rt();
}

/* ------------------------------------------------------------------ present */
int g7_present(HWND hwnd, int cw, int ch, RECT dst) {
    if (!rt) return 0;
    if (in_scene) { IDirect3DDevice9_EndScene(dev); in_scene = 0; }
    IDirect3DDevice9 *d = d3dp_device(hwnd, cw, ch);      /* may reset: rt is then restored below */
    if (!d) return 0;
    if (!rt) {
        replay_state();
        if (!ensure_rt(dst.right - dst.left, dst.bottom - dst.top)) return 0;
    }
    IDirect3DSurface9 *bb = NULL;
    if (FAILED(IDirect3DDevice9_GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return 0;
    IDirect3DSurface9 *src = resolved();
    IDirect3DDevice9_SetRenderTarget(dev, 0, bb);
    D3DVIEWPORT9 full = {0, 0, (DWORD)cw, (DWORD)ch, 0, 1};
    IDirect3DDevice9_SetViewport(dev, &full);
    IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
    /* the letterbox bands and the frame through FXAA (post9.c), else a plain copy */
    HRESULT r = S_OK;
    IDirect3DDevice9_BeginScene(dev);
    post9_bands(dev, cw, ch, dst);
    int drawn = post9_fxaa(dev, res_tex, rw, rh, dst, cw, ch);
    IDirect3DDevice9_EndScene(dev);
    if (!drawn) {
        int same = dst.right - dst.left == rw && dst.bottom - dst.top == rh;
        r = IDirect3DDevice9_StretchRect(dev, src, NULL, bb, &dst, same ? D3DTEXF_POINT : D3DTEXF_LINEAR);
    }
    /* the F9 effects on the picture, then the menu (post9.c) */
    IDirect3DDevice9_BeginScene(dev);
    post9_effects(dev, bb, cw, ch, dst);
    post9_menu(dev, cw, ch);
    IDirect3DDevice9_EndScene(dev);
    if (screen_path[0]) { dump_surf(bb, cw, ch, screen_path); screen_path[0] = 0; }
    IDirect3DSurface9_Release(bb);
    replay_state();                        /* the passes changed states the game set */
    bound = 0;
    if (FAILED(r)) return 0;
    IDirect3DDevice9_Present(dev, NULL, NULL, NULL, NULL);
    return 1;
}

/* present_d3d9.c drew to the back buffer: bind the render target again before the next draw */
void g7_unbind(void) { bound = 0; }

/* RECOMP_SHOT_HD: the render target at full resolution as a 24-bit BMP */
static int dump_surf(IDirect3DSurface9 *src, int rw, int rh, const char *path) {
    IDirect3DSurface9 *s = NULL;
    if (FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(dev, (UINT)rw, (UINT)rh, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM,
                                                            &s, NULL)))
        return 0;
    scene_pause(1);
    HRESULT r = IDirect3DDevice9_GetRenderTargetData(dev, src, s);
    scene_pause(0);
    D3DLOCKED_RECT lr;
    FILE *f = NULL;
    if (SUCCEEDED(r) && SUCCEEDED(IDirect3DSurface9_LockRect(s, &lr, NULL, D3DLOCK_READONLY)) && (f = fopen(path, "wb"))) {
        uint32_t row = ((uint32_t)rw * 3 + 3) & ~3u;
        BITMAPFILEHEADER fh = {0x4D42, (DWORD)(sizeof fh + sizeof(BITMAPINFOHEADER) + row * (uint32_t)rh), 0, 0,
                               (DWORD)(sizeof fh + sizeof(BITMAPINFOHEADER))};
        BITMAPINFOHEADER ih = {sizeof ih, rw, -rh, 1, 24, BI_RGB, 0, 0, 0, 0, 0};
        fwrite(&fh, sizeof fh, 1, f);
        fwrite(&ih, sizeof ih, 1, f);
        uint8_t *line = calloc(row, 1);
        for (int y = 0; y < rh; y++) {
            const uint32_t *p = (const uint32_t *)((const uint8_t *)lr.pBits + y * lr.Pitch);
            for (int x = 0; x < rw; x++) {
                line[3 * x] = (uint8_t)p[x]; line[3 * x + 1] = (uint8_t)(p[x] >> 8); line[3 * x + 2] = (uint8_t)(p[x] >> 16);
            }
            fwrite(line, row, 1, f);
        }
        free(line);
        fclose(f);
        IDirect3DSurface9_UnlockRect(s);
    }
    IDirect3DSurface9_Release(s);
    return f != NULL;
}

/* RECOMP_SHOT_HD: the render target at full resolution; with RECOMP_SHOT_SCREEN=1 the whole
 * presented picture instead (bands and FXAA included), written at the next present */
static char screen_path[MAX_PATH];
int g7_dump(const char *path) {
    if (!g7_ready()) return 0;
    if (getenv("RECOMP_SHOT_SCREEN")) { snprintf(screen_path, sizeof screen_path, "%s", path); return 1; }
    return dump_surf(resolved(), rw, rh, path);
}
