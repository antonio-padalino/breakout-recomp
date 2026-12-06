/* GPU presentation of the game's frame (refresh): Direct3D 9, no shaders.
 *
 * The frame (converted to X8R8G8B8 on the CPU) goes into a system-memory surface, is uploaded
 * with UpdateSurface, and scaled onto the back buffer with StretchRect:
 *   point filter: straight to the destination rectangle (sharp modes)
 *   smooth:       point to a whole-number multiple first, then linear to the destination
 *                 ("sharp bilinear": crisp texels, no shimmering, soft only at the edges).
 * The back buffer follows the window's client size (device Reset on resize). Presentation is
 * immediate: the game keeps its own pacing. If anything fails, d3dp_present returns 0 and the
 * caller falls back to GDI. */
#include <d3d9.h>
#include <stdlib.h>

#include "runtime.h"

void g7_device_reset(void);
void g7_unbind(void);
int post9_bands(IDirect3DDevice9 *dev, int cw, int ch, RECT pic);
int post9_effects(IDirect3DDevice9 *dev, IDirect3DSurface9 *bb, int cw, int ch, RECT dst);
void post9_menu(IDirect3DDevice9 *dev, int cw, int ch);
void post9_release(void);

static IDirect3D9 *d3d;
static IDirect3DDevice9 *dev;
static HWND dev_hwnd;
static int bb_w, bb_h, failed;
static IDirect3DSurface9 *sys_surf, *gpu_surf, *mid_surf;   /* frame (CPU), frame (GPU), prescaled */
static int frame_w, frame_h, mid_w, mid_h;

static void release_surfaces(void) {
    if (sys_surf) IDirect3DSurface9_Release(sys_surf);
    if (gpu_surf) IDirect3DSurface9_Release(gpu_surf);
    if (mid_surf) IDirect3DSurface9_Release(mid_surf);
    sys_surf = gpu_surf = mid_surf = NULL;
    frame_w = frame_h = mid_w = mid_h = 0;
}

/* DXVK-native's SDL2 backend wants the SDL_Window behind the runtime's window handle */
#ifdef _WIN32
#define HOST_HWND(h) (h)
#else
#define HOST_HWND(h) ((h) ? (HWND)hostwin_sdl_window(h) : NULL)
#endif

static void params(D3DPRESENT_PARAMETERS *pp, HWND hwnd, int w, int h) {
    memset(pp, 0, sizeof *pp);
    pp->Windowed = TRUE;
    pp->SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp->BackBufferFormat = D3DFMT_X8R8G8B8;
    pp->BackBufferWidth = (UINT)w;
    pp->BackBufferHeight = (UINT)h;
    pp->BackBufferCount = 1;
    pp->hDeviceWindow = HOST_HWND(hwnd);
    pp->PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
}

static int ensure_device(HWND hwnd, int w, int h) {
    if (failed) return 0;
    if (!d3d && !(d3d = Direct3DCreate9(D3D_SDK_VERSION))) { failed = 1; logf_("[display] no Direct3D 9: GDI presentation\n"); return 0; }
    D3DPRESENT_PARAMETERS pp;
    if (dev && (hwnd != dev_hwnd)) { release_surfaces(); IDirect3DDevice9_Release(dev); dev = NULL; }
    if (!dev) {
        params(&pp, hwnd, w, h);
        HRESULT r = IDirect3D9_CreateDevice(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, HOST_HWND(hwnd),
                                            D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &pp, &dev);
        if (FAILED(r)) {
            failed = 1;
            logf_("[display] Direct3D 9 device failed (%08lX): GDI presentation\n", r);
            return 0;
        }
        dev_hwnd = hwnd; bb_w = w; bb_h = h;
        logf_("[display] Direct3D 9 presentation\n");
    }
    HRESULT coop = IDirect3DDevice9_TestCooperativeLevel(dev);
    if (coop == D3DERR_DEVICELOST) return 0;                     /* try again next frame */
    if (coop == D3DERR_DEVICENOTRESET || w != bb_w || h != bb_h) {
        release_surfaces();
        g7_device_reset();                                       /* d3d7.c drops its GPU-only resources */
        post9_release();                                         /* and post9.c its targets */
        params(&pp, hwnd, w, h);
        if (FAILED(IDirect3DDevice9_Reset(dev, &pp))) return 0;
        bb_w = w; bb_h = h;
    }
    return 1;
}

static int ensure_surfaces(int fw, int fh, int mw, int mh) {
    if (fw != frame_w || fh != frame_h) {
        if (sys_surf) { IDirect3DSurface9_Release(sys_surf); sys_surf = NULL; }
        if (gpu_surf) { IDirect3DSurface9_Release(gpu_surf); gpu_surf = NULL; }
        if (FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(dev, (UINT)fw, (UINT)fh, D3DFMT_X8R8G8B8,
                                                                D3DPOOL_SYSTEMMEM, &sys_surf, NULL)) ||
            FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(dev, (UINT)fw, (UINT)fh, D3DFMT_X8R8G8B8,
                                                                D3DPOOL_DEFAULT, &gpu_surf, NULL)))
            return 0;
        frame_w = fw; frame_h = fh;
    }
    if (mw && (mw != mid_w || mh != mid_h)) {
        if (mid_surf) { IDirect3DSurface9_Release(mid_surf); mid_surf = NULL; }
        if (FAILED(IDirect3DDevice9_CreateRenderTarget(dev, (UINT)mw, (UINT)mh, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE,
                                                       0, FALSE, &mid_surf, NULL)))
            return 0;
        mid_w = mw; mid_h = mh;
    }
    return 1;
}

/* the shared device (d3d7.c renders the hardware mode with it), back buffer sized to the client */
IDirect3DDevice9 *d3dp_device(HWND hwnd, int cw, int ch) {
    return ensure_device(hwnd, cw, ch) ? dev : NULL;
}

/* pixels: w x h at `pitch` bytes per row, 16-bit (565 when gmask is 0x7E0, else 555) or 32-bit */
int d3dp_present(HWND hwnd, const uint8_t *pixels, int w, int h, int pitch, int bpp, uint32_t gmask, RECT dst,
                 int cw, int ch, int smooth) {
    if (!ensure_device(hwnd, cw, ch)) return 0;
    g7_unbind();
    int dw = dst.right - dst.left, dh = dst.bottom - dst.top;
    int k = dw / w < dh / h ? dw / w : dh / h;
    if (k < 1) k = 1;
    int prescale = smooth && (dw != w * k || dh != h * k);
    if (!ensure_surfaces(w, h, prescale ? w * k : 0, prescale ? h * k : 0)) return 0;

    D3DLOCKED_RECT lr;
    if (FAILED(IDirect3DSurface9_LockRect(sys_surf, &lr, NULL, 0))) return 0;
    for (int y = 0; y < h; y++) {
        uint32_t *out = (uint32_t *)((uint8_t *)lr.pBits + y * lr.Pitch);
        const uint8_t *src = pixels + y * pitch;
        if (bpp == 32) { memcpy(out, src, (size_t)w * 4); continue; }
        const uint16_t *s16 = (const uint16_t *)src;
        if (gmask == 0x7E0)
            for (int x = 0; x < w; x++) {
                uint32_t v = s16[x], r = v >> 11, g = (v >> 5) & 63, b = v & 31;
                out[x] = (r << 19 | (r >> 2) << 16) | (g << 10 | (g >> 4) << 8) | (b << 3 | b >> 2);
            }
        else
            for (int x = 0; x < w; x++) {
                uint32_t v = s16[x], r = (v >> 10) & 31, g = (v >> 5) & 31, b = v & 31;
                out[x] = (r << 19 | (r >> 2) << 16) | (g << 11 | (g >> 2) << 8) | (b << 3 | b >> 2);
            }
    }
    IDirect3DSurface9_UnlockRect(sys_surf);
    if (FAILED(IDirect3DDevice9_UpdateSurface(dev, sys_surf, NULL, gpu_surf, NULL))) return 0;

    IDirect3DSurface9 *bb = NULL;
    if (FAILED(IDirect3DDevice9_GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) return 0;
    IDirect3DDevice9_SetRenderTarget(dev, 0, bb);
    IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(0, 0, 0), 1.0f, 0);
    D3DVIEWPORT9 full = {0, 0, (DWORD)cw, (DWORD)ch, 0, 1};
    IDirect3DDevice9_SetViewport(dev, &full);
    IDirect3DDevice9_BeginScene(dev);
    post9_bands(dev, cw, ch, dst);                               /* animated letterbox (post9.c) */
    IDirect3DDevice9_EndScene(dev);
    HRESULT r;
    if (prescale) {
        r = IDirect3DDevice9_StretchRect(dev, gpu_surf, NULL, mid_surf, NULL, D3DTEXF_POINT);
        if (SUCCEEDED(r)) r = IDirect3DDevice9_StretchRect(dev, mid_surf, NULL, bb, &dst, D3DTEXF_LINEAR);
    } else {
        r = IDirect3DDevice9_StretchRect(dev, gpu_surf, NULL, bb, &dst, D3DTEXF_POINT);
    }
    if (SUCCEEDED(r)) {                                          /* F9 effects, menu (post9.c) */
        IDirect3DDevice9_BeginScene(dev);
        post9_effects(dev, bb, cw, ch, dst);
        post9_menu(dev, cw, ch);
        IDirect3DDevice9_EndScene(dev);
    }
    IDirect3DSurface9_Release(bb);
    if (FAILED(r)) return 0;
    IDirect3DDevice9_Present(dev, NULL, NULL, NULL, NULL);
    return 1;
}
