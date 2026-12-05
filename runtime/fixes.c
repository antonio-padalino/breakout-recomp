/* Fixes for bugs in the original game (WRAP: the original still runs as lifted_XXXXXXXX). */
#include "runtime.h"

#define WRAP(addr) void lifted_##addr(Ctx *c); void f_##addr(Ctx *c)

/* New player profile (0x4181E0) writes save%d.gam from the save buffer without first storing the
 * current options into it (0x44BA90, which every later save does). The options block stays zero,
 * so the first time the profile is loaded music and sound-effect volume become 0 (CD music
 * silent, effects at -10000). Store the options (defaults: volumes 127) before it is written. */
WRAP(004181E0) {
    guest_call(c, 0x0044BA90u, 0, NULL);
    lifted_004181E0(c);
}
