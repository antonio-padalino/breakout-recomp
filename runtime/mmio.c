/* WINMM multimedia file I/O (mmio*), emulated in guest memory.
 *
 * The game reads WAV files the DirectX SDK way: RIFF chunk navigation with mmioDescend/Ascend,
 * then the sample data straight out of the I/O buffer through mmioGetInfo / mmioAdvance, using
 * the MMIOINFO buffer pointers itself. So the whole file is loaded into a guest buffer at open
 * and that buffer is the I/O buffer: pchNext is the file position, pchEndRead the end of file.
 *
 * 32-bit MMIOINFO: 0 dwFlags, 4 fccIOProc, 8 pIOProc, 12 wErrorRet, 16 htask, 20 cchBuffer,
 * 24 pchBuffer, 28 pchNext, 32 pchEndRead, 36 pchEndWrite, 40 lBufOffset, 44 lDiskOffset,
 * 48 adwInfo[3], 60/64 reserved, 68 hmmio.   MMCKINFO: ckid, cksize, fccType, dwDataOffset, dwFlags.
 */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#include "runtime.h"

#define MAX_MMIO 32
#define MMIO_HANDLE_BASE 0x00D00000u
#define FOURCC_(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

typedef struct { int used, owned; uint32_t base, size, pos; } MFile;
static MFile files[MAX_MMIO];

static MFile *mf(uint32_t h) {
    uint32_t i = h - MMIO_HANDLE_BASE;
    if (i >= MAX_MMIO || !files[i].used) fatal(t_ctx, "bad HMMIO %08X", h);
    return &files[i];
}

static uint32_t mf_new(uint32_t base, uint32_t size, int owned) {
    for (uint32_t i = 0; i < MAX_MMIO; i++)
        if (!files[i].used) {
            files[i] = (MFile){1, owned, base, size, 0};
            return MMIO_HANDLE_BASE + i;
        }
    fatal(t_ctx, "out of mmio handles");
}

static void fill_info(uint32_t h, uint32_t info) {
    MFile *f = mf(h);
    M32(info + 20) = f->size;
    M32(info + 24) = f->base;
    M32(info + 28) = f->base + f->pos;
    M32(info + 32) = f->base + f->size;
    M32(info + 36) = f->base + f->size;
    M32(info + 40) = 0;
    M32(info + 44) = f->size;
    M32(info + 68) = h;
}

IMPORT(WINMM, mmioOpenA) {
    /* filename, info, flags */
    uint32_t name = ARG(0), info = ARG(1), flags = ARG(2);
    if (flags & 0x3) fatal(c, "mmioOpen: write access (flags %X) not supported", flags);
    if (info && M32(info + 4) == FOURCC_('M', 'E', 'M', ' ')) {      /* a memory file */
        uint32_t h = mf_new(M32(info + 24), M32(info + 20), 0);
        fill_info(h, info);
        RETURN_STDCALL(3, h);
    }
    char host[MAX_PATH * 2];
    FILE *fp = name && vfs_host_path(gstr(name), host, sizeof host) ? fopen(host, "rb") : NULL;
    logf_("[mmio] open \"%s\" -> %s\n", name ? gstr(name) : "(null)", fp ? "ok" : "failed");
    if (!fp) {
        if (info) M32(info + 12) = 257;                              /* MMIOERR_FILENOTFOUND */
        RETURN_STDCALL(3, 0);
    }
    fseek(fp, 0, SEEK_END);
    uint32_t size = (uint32_t)ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint32_t base = guest_alloc(size ? size : 1);
    if (fread(RAM + base, 1, size, fp) != size) fatal(c, "mmio: short read on %s", host);
    fclose(fp);
    uint32_t h = mf_new(base, size, 1);
    if (info) { M32(info + 12) = 0; fill_info(h, info); }
    RETURN_STDCALL(3, h);
}

IMPORT(WINMM, mmioClose) {
    MFile *f = mf(ARG(0));
    if (f->owned) guest_free(f->base);
    f->used = 0;
    RETURN_STDCALL(2, 0);
}

IMPORT(WINMM, mmioRead) {
    /* h, buffer, count */
    MFile *f = mf(ARG(0));
    int32_t n = (int32_t)ARG(2);
    if (n < 0) n = 0;
    if ((uint32_t)n > f->size - f->pos) n = (int32_t)(f->size - f->pos);
    memmove(RAM + ARG(1), RAM + f->base + f->pos, (size_t)n);
    f->pos += (uint32_t)n;
    RETURN_STDCALL(3, (uint32_t)n);
}

IMPORT(WINMM, mmioSeek) {
    /* h, offset, origin */
    MFile *f = mf(ARG(0));
    int64_t p = (int32_t)ARG(1);
    if (ARG(2) == SEEK_CUR) p += f->pos;
    else if (ARG(2) == SEEK_END) p += f->size;
    if (p < 0 || p > f->size) RETURN_STDCALL(3, 0xFFFFFFFFu);
    f->pos = (uint32_t)p;
    RETURN_STDCALL(3, f->pos);
}

/* mmioDescend(h, ck, parent, flags): MMIO_FINDCHUNK 0x10, MMIO_FINDRIFF 0x20, MMIO_FINDLIST 0x40 */
IMPORT(WINMM, mmioDescend) {
    MFile *f = mf(ARG(0));
    uint32_t ck = ARG(1), parent = ARG(2), flags = ARG(3);
    uint32_t end = parent ? M32(parent + 12) + M32(parent + 4) : f->size;
    if (end > f->size) end = f->size;
    uint32_t want_id = M32(ck), want_type = M32(ck + 8);
    for (;;) {
        if (f->pos + 8 > end) RETURN_STDCALL(4, 265);              /* MMIOERR_CHUNKNOTFOUND */
        uint32_t start = f->pos, id = M32(f->base + start), size = M32(f->base + start + 4);
        int list = id == FOURCC_('R', 'I', 'F', 'F') || id == FOURCC_('L', 'I', 'S', 'T');
        uint32_t type = list && start + 12 <= end ? M32(f->base + start + 8) : 0;
        int match = (flags & 0x10) ? id == want_id
                  : (flags & 0x20) ? id == FOURCC_('R', 'I', 'F', 'F') && type == want_type
                  : (flags & 0x40) ? id == FOURCC_('L', 'I', 'S', 'T') && type == want_type
                  : 1;
        if (match) {
            M32(ck) = id;
            M32(ck + 4) = size;
            M32(ck + 8) = type;
            M32(ck + 12) = start + 8;
            M32(ck + 16) = 0;
            f->pos = start + (list ? 12 : 8);
            RETURN_STDCALL(4, 0);
        }
        f->pos = start + 8 + size + (size & 1);
    }
}

IMPORT(WINMM, mmioAscend) {
    MFile *f = mf(ARG(0));
    uint32_t ck = ARG(1), p = M32(ck + 12) + M32(ck + 4);
    p += p & 1;
    f->pos = p > f->size ? f->size : p;
    RETURN_STDCALL(3, 0);
}

IMPORT(WINMM, mmioGetInfo) { fill_info(ARG(0), ARG(1)); RETURN_STDCALL(3, 0); }

IMPORT(WINMM, mmioSetInfo) {
    MFile *f = mf(ARG(0));
    uint32_t next = M32(ARG(1) + 28);
    if (next >= f->base && next <= f->base + f->size) f->pos = next - f->base;
    RETURN_STDCALL(3, 0);
}

/* mmioAdvance(h, info, flags): the whole file is already in the buffer, so this only takes the
 * caller's position and hands back the rest of the file (nothing more at end of file) */
IMPORT(WINMM, mmioAdvance) {
    MFile *f = mf(ARG(0));
    uint32_t info = ARG(1);
    if (info) {
        uint32_t next = M32(info + 28);
        if (next >= f->base && next <= f->base + f->size) f->pos = next - f->base;
        fill_info(ARG(0), info);
    }
    RETURN_STDCALL(3, 0);
}
