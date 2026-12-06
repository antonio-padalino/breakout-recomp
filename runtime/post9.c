/* Full-screen passes at presentation (refresh), and the in-game effects menu (F9).
 *
 * Ported from the Taz recomp's d3d9_fx.c, minus everything that needs the scene's depth or 3D
 * geometry (ink, shadows, rim light, ambient occlusion, haze, depth of field): this game only
 * ever sends flat, already projected triangles. Order, both renderers:
 *   bands  - the animated letterbox around the 4:3 picture
 *   frame  - the hardware renderer's frame through FXAA (or a plain copy; the software frame is
 *            scaled by present_d3d9.c)
 *   final  - chromatic aberration, sharpening, bloom, colour grading, vignette, grain,
 *            pixelate + dither, CRT scanlines with an aperture grille, screen curvature: the
 *            picture (copied from the back buffer) back onto itself
 *   menu   - the F9 overlay; while it is open the game is paused (ddraw.c holds the frame,
 *            the game's clocks skip the pause: post9_paused_*)
 *
 * Shaders (vs_3_0 / ps_3_0) are compiled at run time with d3dcompiler_47.dll, which Windows
 * ships; without it every pass is skipped (black bars, no effects, no menu).
 *
 * Settings: [effects] (levels per effect), [display] bands; RECOMP_FX="key=level,...,preset=N"
 * overrides them for tests. */
#include <d3d9.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stdio.h>

#include "runtime.h"

/* ------------------------------------------------------------------ settings */

enum {
    FX_FXAA, FX_ATOC, FX_BLOOM, FX_GRADE, FX_SHARPEN, FX_VIGNETTE,
    FX_GRAIN, FX_CA, FX_CRT, FX_CURVE, FX_PIXEL,
    FX_VISUAL_COUNT,                          /* the presets set these */
    FX_BANDS = FX_VISUAL_COUNT,
    FX_COUNT
};

typedef struct { const char *name, *section, *key; int def, nlevels; const char *const *levels; const char *group; } FxItem;

static const char *const ONOFF[] = {"Off", "On"};
static const char *const STRENGTH[] = {"Off", "Low", "Medium", "High"};
static const char *const PIXEL[] = {"Off", "480 lines", "360 lines", "240 lines"};
static const char *const BANDS[] = {"Black", "Animated"};

static const FxItem ITEMS[FX_COUNT] = {
    [FX_FXAA] = {"FXAA (post anti-aliasing)", "effects", "fxaa", 1, 2, ONOFF, "Anti-aliasing"},
    [FX_ATOC] = {"Alpha-to-coverage (smooth cut-outs)", "effects", "atoc", 1, 2, ONOFF, NULL},
    [FX_BLOOM] = {"Bloom", "effects", "bloom", 0, 4, STRENGTH, "Light & colour"},
    [FX_GRADE] = {"Vivid colours", "effects", "grade", 0, 4, STRENGTH, NULL},
    [FX_SHARPEN] = {"Sharpen", "effects", "sharpen", 0, 4, STRENGTH, NULL},
    [FX_VIGNETTE] = {"Vignette", "effects", "vignette", 0, 4, STRENGTH, NULL},
    [FX_GRAIN] = {"Film grain", "effects", "grain", 0, 4, STRENGTH, "Retro"},
    [FX_CA] = {"Chromatic aberration", "effects", "ca", 0, 4, STRENGTH, NULL},
    [FX_CRT] = {"CRT scanlines", "effects", "crt", 0, 4, STRENGTH, NULL},
    [FX_CURVE] = {"CRT screen curvature", "effects", "curvature", 0, 4, STRENGTH, NULL},
    [FX_PIXEL] = {"Pixelate + dither", "effects", "pixel", 0, 4, PIXEL, NULL},
    [FX_BANDS] = {"Side bands", "display", "bands", 1, 2, BANDS, "Frame"},
};

static int level[FX_COUNT];
static int loaded;

/* presets: Original (as shipped), Clean (the default: anti-aliasing), Modern, Retro (an arcade
 * monitor: the game's own 480 lines, scanlines, curvature) */
#define NPRESETS 4
static const char *const PRESET_NAMES[NPRESETS + 1] = {"Original", "Clean", "Modern", "Retro", "Custom"};
static const int PRESETS[NPRESETS][FX_VISUAL_COUNT] = {
    /*      fxaa atoc bl gr sh vg gn ca crt cv px */
    [0] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    [1] = {1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    [2] = {1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0},
    [3] = {0, 1, 1, 1, 0, 2, 1, 1, 2, 2, 1},
};
_Static_assert(FX_VISUAL_COUNT == 11, "update the presets");

static void load(void) {
    if (loaded) return;
    loaded = 1;
    for (int i = 0; i < FX_COUNT; i++) {
        int v = setting_int(ITEMS[i].section, ITEMS[i].key, ITEMS[i].def);
        level[i] = v < 0 ? 0 : v >= ITEMS[i].nlevels ? ITEMS[i].nlevels - 1 : v;
    }
    const char *e = getenv("RECOMP_FX");             /* "key=level,...": tests */
    while (e && *e) {
        char key[32];
        int n = 0, v = 0;
        while (*e && *e != '=' && *e != ',' && n < 31) key[n++] = *e++;
        key[n] = 0;
        if (*e == '=') v = (int)strtol(e + 1, (char **)&e, 10);
        if (*e == ',') e++;
        for (int i = 0; i < FX_COUNT; i++)
            if (!strcmp(key, ITEMS[i].key) && v >= 0 && v < ITEMS[i].nlevels) level[i] = v;
        if (!strcmp(key, "preset") && v >= 0 && v < NPRESETS) memcpy(level, PRESETS[v], sizeof PRESETS[v]);
    }
}

static void save(void) {
    if (getenv("RECOMP_FX")) return;                 /* a test's levels are not the player's */
    for (int i = 0; i < FX_COUNT; i++) setting_write_int(ITEMS[i].section, ITEMS[i].key, level[i]);
}

int post9_bands_on(void) { load(); return level[FX_BANDS]; }
int post9_fxaa_on(void) { load(); return level[FX_FXAA]; }
int post9_atoc_on(void) { load(); return level[FX_ATOC]; }

static int final_active(void) {
    load();
    for (int i = FX_BLOOM; i < FX_VISUAL_COUNT; i++)
        if (level[i]) return 1;
    return 0;
}

/* ------------------------------------------------------------------ shaders */

static const char VS_SRC[] =
    "struct V { float4 pos : POSITION; float2 uv : TEXCOORD0; };\n"
    "V main(V v) { return v; }\n";

/* c0: 1/width, 1/height of the source; c1: -left, -top of the destination rectangle */
static const char PS_FXAA[] =
    "sampler2D scene : register(s0);\n"
    "float4 px : register(c0);\n"
    "float4 org : register(c1);\n"
    "float3 S(float2 uv) { return tex2Dlod(scene, float4(uv, 0, 0)).rgb; }\n"
    "float L(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "    float2 p = px.xy, uv = (vpos + org.xy + 0.5) * p;\n"
    "    float3 nw = S(uv + float2(-1, -1) * p), ne = S(uv + float2(1, -1) * p);\n"
    "    float3 sw = S(uv + float2(-1, 1) * p), se = S(uv + float2(1, 1) * p), m = S(uv);\n"
    "    float lnw = L(nw), lne = L(ne), lsw = L(sw), lse = L(se), lm = L(m);\n"
    "    float lmin = min(lm, min(min(lnw, lne), min(lsw, lse)));\n"
    "    float lmax = max(lm, max(max(lnw, lne), max(lsw, lse)));\n"
    "    if (lmax - lmin < max(0.0312, lmax * 0.125)) return float4(m, 1);\n"
    "    float2 dir = float2(-((lnw + lne) - (lsw + lse)), (lnw + lsw) - (lne + lse));\n"
    "    float red = max((lnw + lne + lsw + lse) * 0.03125, 1.0 / 128.0);\n"
    "    float rcp = 1.0 / (min(abs(dir.x), abs(dir.y)) + red);\n"
    "    dir = clamp(dir * rcp, -8, 8) * p;\n"
    "    float3 a = 0.5 * (S(uv + dir * (1.0 / 3.0 - 0.5)) + S(uv + dir * (2.0 / 3.0 - 0.5)));\n"
    "    float3 b = a * 0.5 + 0.25 * (S(uv - dir * 0.5) + S(uv + dir * 0.5));\n"
    "    float lb = L(b);\n"
    "    return float4((lb < lmin || lb > lmax) ? a : b, 1);\n"
    "}\n";

/* The bands: slow diagonal stripes drifting over a deep blue-violet that breathes, a soft
 * shade towards the picture, and a faint glow line along its edge.
 * c0: client width, height, time (s), 0; c1: picture left, right, top, bottom */
static const char PS_BANDS[] =
    "float4 k : register(c0);\n"
    "float4 r : register(c1);\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "    float2 p = (vpos + 0.5) / k.y;\n"
    "    float t = k.z;\n"
    "    float s = frac((p.x * 0.9 + p.y) * 5.0 - t * 0.12);\n"
    "    float stripe = smoothstep(0.0, 0.08, s) * (1.0 - smoothstep(0.5, 0.58, s));\n"
    "    float wave = 0.5 + 0.5 * sin(p.y * 2.6 + t * 0.45 + sin(p.x * 3.1 - t * 0.3));\n"
    "    float3 col = lerp(float3(0.05, 0.06, 0.20), float3(0.20, 0.07, 0.26), wave);\n"
    "    col *= 0.78 + 0.22 * stripe;\n"
    "    float d = min(abs(vpos.x - r.x), abs(vpos.x - r.y));\n"
    "    if (r.x <= 0.5) d = min(abs(vpos.y - r.z), abs(vpos.y - r.w));\n"
    "    float dn = d / k.y;\n"
    "    col *= 0.55 + 0.45 * smoothstep(0.0, 0.12, dn);\n"
    "    col += float3(0.30, 0.22, 0.55) * exp(-dn * 140.0) * (0.6 + 0.4 * sin(t * 1.3));\n"
    "    return float4(col, 1);\n"
    "}\n";

static const char PS_DOWN[] =                        /* 4x4 box: 4 bilinear taps */
    "sampler2D src : register(s0);\n"
    "float4 px : register(c0);   // 1/w, 1/h of the source, 1/w, 1/h of the target\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "    float2 uv = (vpos + 0.5) * px.zw;\n"
    "    float4 c = tex2Dlod(src, float4(uv + float2(-px.x, -px.y), 0, 0)) + tex2Dlod(src, float4(uv + float2(px.x, -px.y), 0, 0))\n"
    "             + tex2Dlod(src, float4(uv + float2(-px.x, px.y), 0, 0)) + tex2Dlod(src, float4(uv + float2(px.x, px.y), 0, 0));\n"
    "    return c * 0.25;\n"
    "}\n";

static const char PS_BLUR[] =                        /* 9-tap Gaussian in 5 bilinear taps */
    "sampler2D src : register(s0);\n"
    "float4 px : register(c0);   // step (uv), 1/w, 1/h of the target\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "    float2 uv = (vpos + 0.5) * px.zw;\n"
    "    float4 c = tex2Dlod(src, float4(uv, 0, 0)) * 0.2270270;\n"
    "    c += (tex2Dlod(src, float4(uv + px.xy * 1.3846, 0, 0)) + tex2Dlod(src, float4(uv - px.xy * 1.3846, 0, 0))) * 0.3162162;\n"
    "    c += (tex2Dlod(src, float4(uv + px.xy * 3.2308, 0, 0)) + tex2Dlod(src, float4(uv - px.xy * 3.2308, 0, 0))) * 0.0702703;\n"
    "    return c;\n"
    "}\n";

/* The picture (a copy, dw x dh) back onto rectangle dst of the back buffer.
 * The Taz recomp's final pass without the depth effects, plus CRT scanlines with an aperture
 * grille (there a separate pass over the whole frame; here the picture is the whole game) and
 * screen curvature. */
static const char PS_FINAL[] =
    "sampler2D scene : register(s0);   // linear\n"
    "sampler2D blur_tex : register(s1); // linear, quarter res\n"
    "float4 px : register(c0);   // 1/w, 1/h, time, aspect\n"
    "float4 org : register(c1);  // -left, -top of the picture, scan lines, 0\n"
    "float4 k0 : register(c2);   // sharpen, bloom, grade, vignette\n"
    "float4 k1 : register(c3);   // ca, grain, pixel lines, crt\n"
    "float4 k2 : register(c4);   // curvature, 0, 0, 0\n"
    "float3 S(float2 uv) { return tex2Dlod(scene, float4(uv, 0, 0)).rgb; }\n"
    "float L(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "    float2 pos = vpos + org.xy;\n"
    "    float2 uv = (pos + 0.5) * px.xy;\n"
    "    float edge = 1;\n"
    "    if (k2.x > 0) {                              // barrel distortion, rounded dark corners\n"
    "        float2 c = uv * 2 - 1;\n"
    "        c *= 1 + k2.x * float2(0.035, 0.05) * c.yx * c.yx * 2.0;\n"
    "        uv = c * 0.5 + 0.5;\n"
    "        float2 b = smoothstep(0, 0.006 + 0.004 * k2.x, min(uv, 1 - uv) * float2(px.w, 1));\n"
    "        edge = b.x * b.y;\n"
    "        if (edge <= 0) return float4(0, 0, 0, 1);\n"
    "    }\n"
    "    float2 vres = float2(k1.z * px.w, k1.z), cell = 0;\n"
    "    if (k1.z > 0) { cell = floor(uv * vres); uv = (cell + 0.5) / vres; }\n"
    "    float3 col = S(uv);\n"
    "    if (k1.x > 0) {\n"
    "        float2 o = (uv - 0.5) * k1.x * 0.008;\n"
    "        col.r = S(uv + o).r; col.b = S(uv - o).b;\n"
    "    }\n"
    "    if (k0.x > 0 && k1.z == 0) {                 // contrast-adaptive sharpening\n"
    "        float3 n = S(uv - float2(0, px.y)), s = S(uv + float2(0, px.y));\n"
    "        float3 e = S(uv + float2(px.x, 0)), w = S(uv - float2(px.x, 0));\n"
    "        float3 mn = min(col, min(min(n, s), min(e, w))), mx = max(col, max(max(n, s), max(e, w)));\n"
    "        float3 amp = sqrt(saturate(min(mn, 1 - mx) / max(mx, 1e-4)));\n"
    "        col = saturate(col + (col - 0.25 * (n + s + e + w)) * amp * k0.x);\n"
    "    }\n"
    "    float3 bl = tex2Dlod(blur_tex, float4(uv, 0, 0)).rgb;\n"
    "    if (k0.y > 0) col += k0.y * max(bl - 0.5, 0) * 2.0;\n"
    "    if (k0.z > 0) {                              // vibrance, gentle S-curve, a touch of warmth\n"
    "        float l = L(col), sat = max(col.r, max(col.g, col.b)) - min(col.r, min(col.g, col.b));\n"
    "        col = lerp(l.xxx, col, 1 + k0.z * 0.9 * (1 - sat));\n"
    "        col = lerp(col, smoothstep(0, 1, saturate(col)), k0.z * 0.6);\n"
    "        col *= float3(1 + 0.04 * k0.z, 1, 1 - 0.04 * k0.z);\n"
    "    }\n"
    "    if (k1.z > 0) {                              // 4x4 Bayer dither to 5 bits per channel\n"
    "        float2 q = fmod(cell, 4), a = fmod(q, 2), c = floor(q / 2);\n"
    "        float b2a = 2 * a.x + 3 * a.y - 4 * a.x * a.y, b2c = 2 * c.x + 3 * c.y - 4 * c.x * c.y;\n"
    "        float b = (4 * b2a + b2c + 0.5) / 16.0 - 0.5;\n"
    "        col = floor(saturate(col) * 31 + 0.5 + b) / 31;\n"
    "    }\n"
    "    if (k1.w > 0) {                              // scanlines (follow the curvature), grille\n"
    "        float s = 0.5 + 0.5 * cos(6.2832 * uv.y * org.z);\n"
    "        float l = L(col);\n"
    "        float scan = lerp(1, lerp(0.45, 1.0, s) + l * 0.35 * (1 - s), k1.w);\n"
    "        float m = fmod(pos.x, 3);\n"
    "        float3 mask = m < 1 ? float3(1, 0.75, 0.75) : m < 2 ? float3(0.75, 1, 0.75) : float3(0.75, 0.75, 1);\n"
    "        col *= scan * lerp(1, mask, k1.w * 0.8) * (1 + 0.25 * k1.w);\n"
    "    }\n"
    "    if (k0.w > 0) {\n"
    "        float2 c = (uv - 0.5) * float2(1, 0.8);\n"
    "        col *= 1 - k0.w * saturate(pow(dot(c, c) * 2.6, 1.6));\n"
    "    }\n"
    "    if (k1.y > 0) {\n"
    "        float n = frac(sin(dot(vpos + px.z * 37.0, float2(12.9898, 78.233))) * 43758.5453) - 0.5;\n"
    "        col += n * k1.y * 0.09 * (0.4 + 0.6 * L(col));\n"
    "    }\n"
    "    return float4(saturate(col) * edge, 1);\n"
    "}\n";

static const char PS_MENU[] =
    "sampler2D menu : register(s0);\n"
    "float4 rc : register(c0);   // x, y, w, h (pixels)\n"
    "float4 main(float2 vpos : VPOS) : COLOR {\n"
    "    float2 uv = (vpos + 0.5 - rc.xy) / rc.zw;\n"
    "    clip(min(uv, 1 - uv));\n"
    "    float3 t = tex2Dlod(menu, float4(uv, 0, 0)).rgb;\n"
    "    float cov = max(t.r, max(t.g, t.b));\n"
    "    float4 panel = float4(0.04, 0.05, 0.10, 0.85);\n"
    "    return lerp(panel, float4(t / max(cov, 1e-3), 1), cov);\n"
    "}\n";

static IDirect3DDevice9 *built_for;
static IDirect3DVertexShader9 *vs;
static IDirect3DPixelShader9 *ps_fxaa, *ps_bands, *ps_down, *ps_blur, *ps_final, *ps_menu;
static int failed;

#ifndef _WIN32
/* Linux has no d3dcompiler: the shaders come precompiled (tools/gen_shaders.py, run on Windows,
 * compiles every string shader of this file into runtime/linux/shaders.h, keyed by FNV-1a) */
#include "linux/shaders.h"

typedef struct { ID3D10BlobVtbl *lpVtbl; const void *data; SIZE_T size; } StaticBlob;
static HRESULT STDMETHODCALLTYPE blob_qi(ID3DBlob *b, REFIID riid, void **out) { (void)riid; *out = b; return S_OK; }
static ULONG STDMETHODCALLTYPE blob_ref(ID3DBlob *b) { (void)b; return 1; }
static LPVOID STDMETHODCALLTYPE blob_ptr(ID3DBlob *b) { return (LPVOID)((StaticBlob *)b)->data; }
static SIZE_T STDMETHODCALLTYPE blob_size(ID3DBlob *b) { return ((StaticBlob *)b)->size; }
static ID3D10BlobVtbl BLOB_VTBL = {blob_qi, blob_ref, blob_ref, blob_ptr, blob_size};

static ID3DBlob *compile(const char *src, const char *target) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (const char *p = target; *p; p++) h = (h ^ (uint8_t)*p) * 0x100000001B3ull;
    for (const char *p = src; *p; p++) h = (h ^ (uint8_t)*p) * 0x100000001B3ull;
    for (size_t i = 0; i < sizeof PRECOMPILED / sizeof *PRECOMPILED; i++)
        if (PRECOMPILED[i].hash == h) {
            StaticBlob *b = malloc(sizeof *b);
            b->lpVtbl = &BLOB_VTBL;
            b->data = PRECOMPILED[i].code;
            b->size = PRECOMPILED[i].size;
            return (ID3DBlob *)b;
        }
    logf_("[post] no precompiled %s shader for this source (run tools/gen_shaders.py on Windows)\n", target);
    return NULL;
}
#else
static ID3DBlob *compile(const char *src, const char *target) {
    static HRESULT(WINAPI * fn)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR, LPCSTR,
                                UINT, UINT, ID3DBlob **, ID3DBlob **);
    if (!fn) {
        HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
        if (m) fn = (void *)GetProcAddress(m, "D3DCompile");
        if (!fn) return NULL;
    }
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT r = fn(src, strlen(src), target, NULL, NULL, "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(r)) logf_("[post] %s: %s\n", target, err ? (const char *)err->lpVtbl->GetBufferPointer(err) : "?");
    if (err) err->lpVtbl->Release(err);
    return SUCCEEDED(r) ? code : NULL;
}
#endif

static int ready(IDirect3DDevice9 *dev) {
    if (built_for == dev) return vs != NULL;
    if (failed) return 0;
    built_for = dev;
    ID3DBlob *v = compile(VS_SRC, "vs_3_0");
    int ok = v && SUCCEEDED(IDirect3DDevice9_CreateVertexShader(dev, v->lpVtbl->GetBufferPointer(v), &vs));
    if (v) v->lpVtbl->Release(v);
    struct { const char *src; IDirect3DPixelShader9 **out; } list[] = {
        {PS_FXAA, &ps_fxaa}, {PS_BANDS, &ps_bands}, {PS_DOWN, &ps_down}, {PS_BLUR, &ps_blur},
        {PS_FINAL, &ps_final}, {PS_MENU, &ps_menu},
    };
    for (size_t i = 0; ok && i < sizeof list / sizeof *list; i++) {
        ID3DBlob *b = compile(list[i].src, "ps_3_0");
        ok = b && SUCCEEDED(IDirect3DDevice9_CreatePixelShader(dev, b->lpVtbl->GetBufferPointer(b), list[i].out));
        if (b) b->lpVtbl->Release(b);
    }
    if (ok) logf_("[post] shaders ready (FXAA, bands, effects, menu)\n");
    else {
        logf_("[post] no shaders (d3dcompiler_47.dll missing?): black bars, no effects\n");
        vs = NULL;
        failed = 1;
    }
    return vs != NULL;
}

/* a quad over rectangle r of a cw x ch target, in clip space */
static void quad(IDirect3DDevice9 *dev, RECT r, int cw, int ch) {
    float x0 = 2.0f * r.left / cw - 1, x1 = 2.0f * r.right / cw - 1;
    float y0 = 1 - 2.0f * r.top / ch, y1 = 1 - 2.0f * r.bottom / ch;
    float v[4][6] = {{x0, y0, 0, 1, 0, 0}, {x1, y0, 0, 1, 1, 0}, {x0, y1, 0, 1, 0, 1}, {x1, y1, 0, 1, 1, 1}};
    IDirect3DDevice9_SetFVF(dev, D3DFVF_XYZW | D3DFVF_TEX1);
    IDirect3DDevice9_DrawPrimitiveUP(dev, D3DPT_TRIANGLESTRIP, 2, v, sizeof v[0]);
}

static void plain_state(IDirect3DDevice9 *dev) {
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ZENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHATESTENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_FOGENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SCISSORTESTENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_COLORWRITEENABLE, 0xF);
    IDirect3DDevice9_SetVertexShader(dev, vs);
}

static void done_state(IDirect3DDevice9 *dev) {
    IDirect3DDevice9_SetVertexShader(dev, NULL);
    IDirect3DDevice9_SetPixelShader(dev, NULL);
    IDirect3DDevice9_SetTexture(dev, 0, NULL);
    IDirect3DDevice9_SetTexture(dev, 1, NULL);
}

static void sampler(IDirect3DDevice9 *dev, DWORD s, IDirect3DBaseTexture9 *t, int linear) {
    IDirect3DDevice9_SetTexture(dev, s, t);
    DWORD f = linear ? D3DTEXF_LINEAR : D3DTEXF_POINT;
    IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_MINFILTER, f);
    IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_MAGFILTER, f);
    IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    IDirect3DDevice9_SetSamplerState(dev, s, D3DSAMP_SRGBTEXTURE, FALSE);
}

static float seconds(void) {
    static LARGE_INTEGER t0, f;
    LARGE_INTEGER now;
    if (!f.QuadPart) { QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0); }
    QueryPerformanceCounter(&now);
    return fmodf((float)((double)(now.QuadPart - t0.QuadPart) / (double)f.QuadPart), 3600.0f);
}

/* the letterbox around `pic` on the current render target (cw x ch); inside a scene */
int post9_bands(IDirect3DDevice9 *dev, int cw, int ch, RECT pic) {
    if (!post9_bands_on() || !ready(dev)) return 0;
    if (pic.left <= 0 && pic.top <= 0 && pic.right >= cw && pic.bottom >= ch) return 1;
    plain_state(dev);
    IDirect3DDevice9_SetPixelShader(dev, ps_bands);
    float k[8] = {(float)cw, (float)ch, seconds(), 0, (float)pic.left, (float)pic.right, (float)pic.top, (float)pic.bottom};
    IDirect3DDevice9_SetPixelShaderConstantF(dev, 0, k, 2);
    RECT all = {0, 0, cw, ch};
    quad(dev, all, cw, ch);
    done_state(dev);
    return 1;
}

/* src (sw x sh texture) into rectangle dst of the current target with FXAA; inside a scene */
int post9_fxaa(IDirect3DDevice9 *dev, IDirect3DTexture9 *src, int sw, int sh, RECT dst, int cw, int ch) {
    if (!post9_fxaa_on() || !ready(dev)) return 0;
    plain_state(dev);
    IDirect3DDevice9_SetPixelShader(dev, ps_fxaa);
    sampler(dev, 0, (IDirect3DBaseTexture9 *)src, 1);
    /* the source is drawn 1:1 when sizes match; otherwise uv follows the destination */
    float sx = (float)sw / (float)(dst.right - dst.left), sy = (float)sh / (float)(dst.bottom - dst.top);
    float c[8] = {sx / sw, sy / sh, 0, 0, (float)-dst.left, (float)-dst.top, 0, 0};
    IDirect3DDevice9_SetPixelShaderConstantF(dev, 0, c, 2);
    quad(dev, dst, cw, ch);
    done_state(dev);
    return 1;
}

/* ------------------------------------------------------------------ the final pass */

static IDirect3DTexture9 *scene_tex, *q1_tex, *q2_tex;
static UINT tw, th;

/* D3DPOOL_DEFAULT targets: present_d3d9.c drops them before a device reset */
void post9_release(void) {
    IDirect3DTexture9 **t[] = {&scene_tex, &q1_tex, &q2_tex};
    for (size_t i = 0; i < 3; i++)
        if (*t[i]) { IDirect3DTexture9_Release(*t[i]); *t[i] = NULL; }
    tw = th = 0;
}

static int ensure_targets(IDirect3DDevice9 *dev, UINT w, UINT h) {
    if (scene_tex && tw == w && th == h) return 1;
    post9_release();
    HRESULT r = IDirect3DDevice9_CreateTexture(dev, w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT,
                                               &scene_tex, NULL);
    if (SUCCEEDED(r)) r = IDirect3DDevice9_CreateTexture(dev, (w + 3) / 4, (h + 3) / 4, 1, D3DUSAGE_RENDERTARGET,
                                                         D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &q1_tex, NULL);
    if (SUCCEEDED(r)) r = IDirect3DDevice9_CreateTexture(dev, (w + 3) / 4, (h + 3) / 4, 1, D3DUSAGE_RENDERTARGET,
                                                         D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &q2_tex, NULL);
    if (FAILED(r)) { logf_("[post] effect targets failed (%08lX)\n", r); post9_release(); return 0; }
    tw = w; th = h;
    return 1;
}

static IDirect3DSurface9 *surf(IDirect3DTexture9 *t) {
    IDirect3DSurface9 *s = NULL;
    IDirect3DTexture9_GetSurfaceLevel(t, 0, &s);
    return s;
}

/* draw into a whole target texture surface with ps (viewport = its size) */
static void pass(IDirect3DDevice9 *dev, IDirect3DSurface9 *target, IDirect3DPixelShader9 *ps) {
    D3DSURFACE_DESC d;
    IDirect3DSurface9_GetDesc(target, &d);
    IDirect3DDevice9_SetRenderTarget(dev, 0, target);
    D3DVIEWPORT9 vp = {0, 0, d.Width, d.Height, 0, 1};
    IDirect3DDevice9_SetViewport(dev, &vp);
    IDirect3DDevice9_SetPixelShader(dev, ps);
    RECT all = {0, 0, (LONG)d.Width, (LONG)d.Height};
    quad(dev, all, (int)d.Width, (int)d.Height);
}

static const float BLOOM_K[] = {0, 0.35f, 0.6f, 1.0f}, GRADE_K[] = {0, 0.3f, 0.55f, 0.85f},
                   SHARP_K[] = {0, 0.35f, 0.65f, 1.0f}, VIG_K[] = {0, 0.25f, 0.45f, 0.7f},
                   GRAIN_K[] = {0, 0.4f, 0.7f, 1.0f}, CA_K[] = {0, 0.4f, 0.7f, 1.0f},
                   CRT_K[] = {0, 0.45f, 0.7f, 1.0f}, CURVE_K[] = {0, 0.5f, 1.0f, 1.6f},
                   PIXEL_LINES[] = {0, 480, 360, 240};

/* The picture in rectangle dst of back buffer bb (cw x ch) through the effects; inside a scene.
 * Leaves bb bound with a full-client viewport. */
int post9_effects(IDirect3DDevice9 *dev, IDirect3DSurface9 *bb, int cw, int ch, RECT dst) {
    if (!final_active() || !ready(dev)) return 0;
    int dw = dst.right - dst.left, dh = dst.bottom - dst.top;
    if (dw <= 0 || dh <= 0 || !ensure_targets(dev, (UINT)dw, (UINT)dh)) return 0;
    IDirect3DSurface9 *s_scene = surf(scene_tex), *s_q1 = surf(q1_tex), *s_q2 = surf(q2_tex);
    IDirect3DDevice9_EndScene(dev);                    /* StretchRect: outside a scene */
    IDirect3DDevice9_StretchRect(dev, bb, &dst, s_scene, NULL, D3DTEXF_NONE);
    IDirect3DDevice9_BeginScene(dev);
    plain_state(dev);
    float w = (float)dw, h = (float)dh;
    if (level[FX_BLOOM]) {
        float qw = (float)((dw + 3) / 4), qh = (float)((dh + 3) / 4);
        sampler(dev, 0, (IDirect3DBaseTexture9 *)scene_tex, 1);
        float c0[4] = {1 / w, 1 / h, 1 / qw, 1 / qh};
        IDirect3DDevice9_SetPixelShaderConstantF(dev, 0, c0, 1);
        pass(dev, s_q1, ps_down);
        for (int it = 0; it < 2; it++) {              /* twice: a wide, soft glow */
            sampler(dev, 0, (IDirect3DBaseTexture9 *)q1_tex, 1);
            float chz[4] = {1.5f / qw, 0, 1 / qw, 1 / qh};
            IDirect3DDevice9_SetPixelShaderConstantF(dev, 0, chz, 1);
            pass(dev, s_q2, ps_blur);
            sampler(dev, 0, (IDirect3DBaseTexture9 *)q2_tex, 1);
            float cv[4] = {0, 1.5f / qh, 1 / qw, 1 / qh};
            IDirect3DDevice9_SetPixelShaderConstantF(dev, 0, cv, 1);
            pass(dev, s_q1, ps_blur);
        }
    }
    IDirect3DDevice9_SetRenderTarget(dev, 0, bb);
    D3DVIEWPORT9 full = {0, 0, (DWORD)cw, (DWORD)ch, 0, 1};
    IDirect3DDevice9_SetViewport(dev, &full);
    sampler(dev, 0, (IDirect3DBaseTexture9 *)scene_tex, 1);
    sampler(dev, 1, (IDirect3DBaseTexture9 *)q1_tex, 1);
    IDirect3DDevice9_SetPixelShader(dev, ps_final);
    /* scan lines: one per line of the pixelated picture, else 240 (a 15 kHz arcade monitor's
     * look at the game's 480 lines), fewer in small windows (at least 3 pixels each) */
    float lines = level[FX_PIXEL] ? PIXEL_LINES[level[FX_PIXEL]] : 240.0f;
    if (lines > h / 3) lines = floorf(h / 3);
    float c[20] = {1 / w, 1 / h, (float)(GetTickCount() % 100000) / 16.7f, w / h,
                   (float)-dst.left, (float)-dst.top, lines, 0,
                   SHARP_K[level[FX_SHARPEN]], BLOOM_K[level[FX_BLOOM]], GRADE_K[level[FX_GRADE]], VIG_K[level[FX_VIGNETTE]],
                   CA_K[level[FX_CA]], GRAIN_K[level[FX_GRAIN]], PIXEL_LINES[level[FX_PIXEL]], CRT_K[level[FX_CRT]],
                   CURVE_K[level[FX_CURVE]], 0, 0, 0};
    IDirect3DDevice9_SetPixelShaderConstantF(dev, 0, c, 5);
    quad(dev, dst, cw, ch);
    done_state(dev);
    IDirect3DSurface9_Release(s_scene);
    IDirect3DSurface9_Release(s_q1);
    IDirect3DSurface9_Release(s_q2);
    return 1;
}

/* ------------------------------------------------------------------ menu */

static volatile int menu_open;
static int cursor = -1;                /* -1 = the preset row */
static int menu_dirty = 1, menu_serial;
static IDirect3DTexture9 *menu_tex;
#define MENU_W 560
#define ROW_H 26

static int preset_index(void) {
    for (int i = 0; i < NPRESETS; i++)
        if (!memcmp(level, PRESETS[i], sizeof PRESETS[i])) return i;
    return NPRESETS;
}

static int menu_rows(void) {
    int rows = 1;                       /* preset */
    for (int i = 0; i < FX_COUNT; i++) rows += 1 + (ITEMS[i].group != NULL);
    return rows;
}

static void menu_change(int dir) {
    if (cursor < 0) {
        int pi = preset_index();
        pi = pi == NPRESETS ? (dir > 0 ? 0 : NPRESETS - 1) : (pi + dir + NPRESETS) % NPRESETS;
        memcpy(level, PRESETS[pi], sizeof PRESETS[pi]);
    } else {
        int n = ITEMS[cursor].nlevels;
        level[cursor] = (level[cursor] + dir + n) % n;
    }
    menu_dirty = 1;
}

void post9_menu_set(int open) {
    load();
    if (!open == !menu_open) return;
    if (open && failed) return;           /* no shaders: nothing to draw it with */
    menu_open = open;
    menu_dirty = 1;
    if (!open) { save(); menu_serial++; }
    logf_("[post] effects menu %s\n", open ? "open (game paused)" : "closed");
}

int post9_menu_open(void) { return menu_open; }
int post9_menu_serial(void) { return menu_serial; }

/* keyboard messages (host window procedure): 1 = used / hidden from the game */
int post9_menu_key(unsigned msg, uintptr_t vk) {
    int down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
    if (down && vk == VK_F9) { post9_menu_set(!menu_open); return 1; }
    if (!menu_open) return 0;
    if (down) {
        switch (vk) {
        case VK_UP: cursor = cursor <= -1 ? FX_COUNT - 1 : cursor - 1; menu_dirty = 1; break;
        case VK_DOWN: cursor = cursor >= FX_COUNT - 1 ? -1 : cursor + 1; menu_dirty = 1; break;
        case VK_LEFT: menu_change(-1); break;
        case VK_RIGHT: case VK_RETURN: case VK_SPACE: menu_change(1); break;
        case VK_ESCAPE: post9_menu_set(0); break;
        }
    }
    return msg >= WM_KEYFIRST && msg <= WM_KEYLAST;
}

static void menu_render_texture(IDirect3DDevice9 *dev) {
    int rows = menu_rows() + 3, H = rows * ROW_H + 16;
    if (!menu_tex && FAILED(IDirect3DDevice9_CreateTexture(dev, MENU_W, H, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED,
                                                           &menu_tex, NULL)))
        return;
    BITMAPINFO bi = {{sizeof(BITMAPINFOHEADER), MENU_W, -H, 1, 32, BI_RGB, 0, 0, 0, 0, 0}, {{0, 0, 0, 0}}};
    void *bits = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bmp) { DeleteDC(dc); return; }
    HGDIOBJ old = SelectObject(dc, bmp);
    memset(bits, 0, (size_t)MENU_W * H * 4);
    HFONT f = CreateFontA(19, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, "Segoe UI");
    HFONT fb = CreateFontA(19, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, "Segoe UI");
    SetBkMode(dc, TRANSPARENT);
    int y = 8;
    RECT r;
    SelectObject(dc, fb);
    SetTextColor(dc, RGB(255, 200, 40));
    TextOutA(dc, 16, y, "EFFECTS", 7);
    SetTextColor(dc, RGB(160, 160, 175));
    SetRect(&r, 200, y, MENU_W - 16, y + ROW_H);
    SelectObject(dc, f);
    DrawTextA(dc, "game paused", -1, &r, DT_RIGHT | DT_SINGLELINE);
    y += ROW_H + 4;
    for (int row = -1; row < FX_COUNT; row++) {
        if (row >= 0 && ITEMS[row].group) {
            SelectObject(dc, fb);
            SetTextColor(dc, RGB(130, 170, 255));
            TextOutA(dc, 16, y, ITEMS[row].group, (int)strlen(ITEMS[row].group));
            y += ROW_H;
        }
        int sel = row == cursor;
        SelectObject(dc, f);
        SetTextColor(dc, sel ? RGB(255, 230, 60) : RGB(235, 235, 235));
        const char *name = row < 0 ? "Preset" : ITEMS[row].name;
        const char *val = row < 0 ? PRESET_NAMES[preset_index()] : ITEMS[row].levels[level[row]];
        char line[96];
        snprintf(line, sizeof line, "%s%s", sel ? "> " : "   ", name);
        TextOutA(dc, 22, y, line, (int)strlen(line));
        char v[48];
        snprintf(v, sizeof v, sel ? "<  %s  >" : "%s", val);
        if (!sel && !strcmp(val, "Off")) SetTextColor(dc, RGB(140, 140, 150));
        SetRect(&r, 300, y, MENU_W - 16, y + ROW_H);
        DrawTextA(dc, v, -1, &r, DT_RIGHT | DT_SINGLELINE);
        y += ROW_H;
    }
    y += 6;
    SetTextColor(dc, RGB(160, 160, 175));
    const char *help = "Up/Down select   Left/Right change   F9 or Esc close";
    TextOutA(dc, 16, y, help, (int)strlen(help));
    GdiFlush();
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(IDirect3DTexture9_LockRect(menu_tex, 0, &lr, NULL, 0))) {
        for (int i = 0; i < H; i++) memcpy((uint8_t *)lr.pBits + i * lr.Pitch, (uint8_t *)bits + i * MENU_W * 4, MENU_W * 4);
        IDirect3DTexture9_UnlockRect(menu_tex, 0);
    }
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteObject(f);
    DeleteObject(fb);
    DeleteDC(dc);
    menu_dirty = 0;
}

/* the menu over the current target (cw x ch); inside a scene */
void post9_menu(IDirect3DDevice9 *dev, int cw, int ch) {
    if (!menu_open || !ready(dev)) return;
    if (menu_dirty || !menu_tex) menu_render_texture(dev);
    if (!menu_tex) return;
    D3DSURFACE_DESC md;
    IDirect3DTexture9_GetLevelDesc(menu_tex, 0, &md);
    float h = (float)ch, scale = h * 0.9f / md.Height;
    if (scale > h / 720.0f * 1.25f) scale = h / 720.0f * 1.25f;
    float mw = md.Width * scale, mh = md.Height * scale;
    float x = floorf((cw - mw) * 0.5f), y = floorf((ch - mh) * 0.5f);
    plain_state(dev);
    IDirect3DDevice9_SetPixelShader(dev, ps_menu);
    float c[4] = {x, y, mw, mh};
    IDirect3DDevice9_SetPixelShaderConstantF(dev, 0, c, 1);
    sampler(dev, 0, (IDirect3DBaseTexture9 *)menu_tex, 1);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, TRUE);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_BLENDOP, D3DBLENDOP_ADD);
    RECT rc = {(LONG)x, (LONG)y, (LONG)ceilf(x + mw), (LONG)ceilf(y + mh)};
    quad(dev, rc, cw, ch);
    IDirect3DDevice9_SetRenderState(dev, D3DRS_ALPHABLENDENABLE, FALSE);
    done_state(dev);
}

/* ------------------------------------------------------------------ the pause
 * While the menu is open ddraw.c keeps re-presenting the last frame instead of returning to the
 * game; the game's clocks (GetTickCount, timeGetTime, QueryPerformanceCounter) leave the pause
 * out, so nothing jumps ahead when it closes. */
volatile uint32_t post9_paused_ms;
volatile int64_t post9_paused_qpc;

void post9_pause_add(uint32_t ms, int64_t qpc) {
    post9_paused_ms += ms;
    post9_paused_qpc += qpc;
}
