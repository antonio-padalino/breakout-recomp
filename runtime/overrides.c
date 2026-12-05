/* Native replacements for guest functions. tools/lift.py skips lifting any function named in
 * an OVERRIDE(address) at line start; calls and indirect dispatch reach these instead.
 * Overrides follow the guest calling convention: arguments at ARG(i), result in eax, and the
 * stack adjusted exactly as the original's `ret` would. */
#include "runtime.h"

#define OVERRIDE(addr) void f_##addr(Ctx *c)
#define RETURN_CDECL(value) do { c->eax.d = (uint32_t)(value); c->esp.d += 4; return; } while (0)

/* MSVC 6 CRT memcpy / memmove: the same overlap-safe asm routine, whose jump tables defeat the
 * CFG pass. Two copies in breakout.exe, two in SRx.dll. */

OVERRIDE(0049D390) { uint32_t d = ARG(0), s = ARG(1), n = ARG(2); memmove(RAM + d, RAM + s, n); RETURN_CDECL(d); }
OVERRIDE(0049C620) { uint32_t d = ARG(0), s = ARG(1), n = ARG(2); memmove(RAM + d, RAM + s, n); RETURN_CDECL(d); }
OVERRIDE(10007F30) { uint32_t d = ARG(0), s = ARG(1), n = ARG(2); memmove(RAM + d, RAM + s, n); RETURN_CDECL(d); }
OVERRIDE(10006E10) { uint32_t d = ARG(0), s = ARG(1), n = ARG(2); memmove(RAM + d, RAM + s, n); RETURN_CDECL(d); }
