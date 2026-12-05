/* Runtime-internal declarations shared by the hand-written runtime and generated tables. */
#pragma once

#include "recomp.h"

typedef struct { uint32_t addr; GuestFn fn; } FuncEntry;
/* target != 0: the import is an export of another lifted module (the IAT holds its address) */
typedef struct { uint32_t iat; const char *dll; const char *name; GuestFn fn; uint32_t target; } ImportEntry;
typedef struct { const char *name; uint32_t addr; } ExportEntry;
typedef struct {
    const char *file;           /* e.g. "TAZ.EXE", "binkw32.dll" */
    uint32_t base, size, timestamp, entry;
    GuestFn entry_fn;
    int is_dll;
    const ExportEntry *exports;
    uint32_t nexports;
} ModuleInfo;

extern const ModuleInfo MODULES[];   /* MODULES[0] is the executable */
extern const uint32_t NUM_MODULES;

extern const FuncEntry FUNCS[];
extern const uint32_t NUM_FUNCS;
extern const ImportEntry IMPORTS[];
extern const uint32_t NUM_IMPORTS;

/* IAT slots are filled with fake addresses IMPORT_BASE + 4 * index, so that imports read
 * into registers (`mov esi, [iat]; call esi`) still dispatch correctly. */
#define IMPORT_BASE 0xFFF00000u
/* Native method addresses (vtable entries of COM shim objects) */
#define NATIVE_BASE 0xFFE00000u
uint32_t native_register(GuestFn fn);

/* Guest address-space layout */
#define STACK_LIMIT   0x00100000u
#define STACK_TOP     0x00300000u
#define HEAP_START    0x10100000u   /* HeapAlloc & friends (SRx.dll occupies 0x10000000-0x1005C000) */
#define HEAP_END      0x30000000u
#define VIRT_START    0x40000000u   /* VirtualAlloc reservations */
#define VIRT_END      0x70000000u
#define TEB_ADDR      0x7FFDE000u
#define PEB_ADDR      0x7FFDF000u

/* Implemented imports are found by tools/lift.py by scanning for this macro at line start. */
#define IMPORT(dll, name) void imp_##dll##_##name(Ctx *c)

#define ARG(i) M32(c->esp.d + 4 + 4 * (i))
#define RETURN_STDCALL(nargs, value) \
    do { c->eax.d = (uint32_t)(value); c->esp.d += 4 + 4 * (nargs); return; } while (0)

static inline char *gstr(uint32_t a) { return (char *)(RAM + a); }

/* main.c */
extern const char *g_exe_host_path;     /* host path of the game exe */
extern Ctx *g_main_ctx;                  /* the main thread's context */
extern _Thread_local Ctx *t_ctx;          /* the calling thread's context */
void guest_commit(uint32_t addr, uint32_t size);
void setup_teb(Ctx *c, uint32_t teb, uint32_t stack_top, uint32_t stack_limit);
void register_ctx(Ctx *c);                /* for the watchdog */
const ModuleInfo *module_by_name(const char *name);     /* "binkw32", "binkw32.dll", case-insensitive */
const ModuleInfo *module_by_base(uint32_t base);
uint32_t module_export(const ModuleInfo *m, const char *name);

/* settings.c: settings.ini written by the launcher (environment variables override) */
typedef enum { DISPLAY_WINDOWED, DISPLAY_BORDERLESS, DISPLAY_FULLSCREEN } DisplayMode;
int setting_int(const char *section, const char *key, int def);
void setting_write_int(const char *section, const char *key, int v);
int skip_intro_on(void);
void setting_str(const char *section, const char *key, const char *def, char *out, size_t n);
DisplayMode setting_display_mode(void);
int setting_fps(void);

/* post9.c: presentation passes and the F9 effects menu (pauses the game while open) */
int post9_menu_key(unsigned msg, uintptr_t vk);   /* keyboard message: 1 = the menu used it */
void post9_menu_set(int open);
int post9_menu_open(void);
int post9_menu_serial(void);                       /* changes each time the menu closes */
int post9_atoc_on(void);
void post9_pause_add(uint32_t ms, int64_t qpc);
extern volatile uint32_t post9_paused_ms;          /* game clocks leave the pauses out */
extern volatile int64_t post9_paused_qpc;

/* texkeys.c: which file a texture was loaded from (HD replacements) */
void tex_note_bitmap(void *hbitmap, const char *path);
void tex_note_blit(void *src_hdc, int w, int h);
const char *tex_take_pending(int w, int h);

/* files.c */
int vfs_host_path(const char *guest, char *host, size_t n);   /* 0 if the path is not mapped */
void guest_decommit(uint32_t addr, uint32_t size);
_Noreturn void fatal(Ctx *c, const char *fmt, ...);
void logf_(const char *fmt, ...);
extern int g_trace_imports;
extern _Thread_local uint32_t g_last_error;   /* guest GetLastError() value, per thread */
extern char g_cmdline[512];            /* guest command line */
/* ddraw.c presentation (refresh): F11 / Alt+Enter, F10 */
void display_toggle_fullscreen(void);
void display_cycle_scaling(void);
extern volatile uint32_t g_frame;      /* frames presented so far (ddraw.c) */

/* heap.c */
void heap_init(void);
uint32_t guest_alloc(uint32_t size);
void guest_free(uint32_t addr);
uint32_t guest_realloc(uint32_t addr, uint32_t size);
uint32_t guest_size(uint32_t addr);
uint32_t guest_strdup(const char *s);
uint32_t guest_reserve(uint32_t size);

/* services.c */
uint32_t guest_call(Ctx *c, uint32_t fn, int nargs, const uint32_t *args);
uint32_t guest_call_ex(Ctx *c, uint32_t fn, int nargs, const uint32_t *args, uint32_t extra, uint32_t *scratch,
                       void *data);
