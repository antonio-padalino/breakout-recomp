/* Which file a texture came from (for HD replacements, d3d7.c).
 *
 * The game loads each texture page with LoadImageA("graphics\<world>\tpageN.bmp"), BitBlts it
 * into a DIB of its own and then writes the converted pixels into a texture surface with Lock.
 * So: LoadImageA remembers the bitmap's file, BitBlt from a DC holding that bitmap makes it the
 * pending source, and the next texture of the same size locked for writing takes its name
 * (ddraw.c). Keys are the path under graphics\, lower case, '\' -> '_', without ".bmp":
 * "egypt_tpage0", "front". */
#include <ctype.h>
#include <string.h>
#include <windows.h>

#include "runtime.h"

#define NBMP 64
static struct { HANDLE h; char key[40]; } bmps[NBMP];
static int next;
static char pending[40];
static int pending_w, pending_h;

void tex_note_bitmap(HANDLE h, const char *path) {
    const char *p = path, *g;
    for (const char *s = path; (g = strstr(s, "raphics\\")) || (g = strstr(s, "RAPHICS\\")); s = g + 1) p = g + 8;
    if (p == path) {
        const char *b = strrchr(path, '\\');
        p = b ? b + 1 : path;
    }
    char key[40];
    int n = 0;
    for (; *p && n < 39; p++) key[n++] = *p == '\\' || *p == '/' ? '_' : (char)tolower((unsigned char)*p);
    key[n] = 0;
    if (n > 4 && !strcmp(key + n - 4, ".bmp")) key[n - 4] = 0;
    for (int i = 0; i < NBMP; i++)              /* a freed bitmap's handle, reused: forget its old file */
        if (bmps[i].h == h) bmps[i].h = NULL;
    bmps[next].h = h;
    strcpy(bmps[next].key, key);
    next = (next + 1) % NBMP;
}

void tex_note_blit(void *src, int w, int h) {
    HGDIOBJ b = GetCurrentObject((HDC)src, OBJ_BITMAP);
    for (int i = 0; i < NBMP; i++)
        if (bmps[i].h && bmps[i].h == b) {
            strcpy(pending, bmps[i].key);
            pending_w = w; pending_h = h;
            return;
        }
}

/* the key for a texture of w x h being written, if a loaded file is pending */
const char *tex_take_pending(int w, int h) {
    static char out[40];
    if (!pending[0] || w != pending_w || h != pending_h) return NULL;
    strcpy(out, pending);
    pending[0] = 0;
    return out;
}
