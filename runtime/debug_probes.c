/* Temporary probes on guest functions (WRAP: the original runs as lifted_XXXXXXXX). */
#include "runtime.h"

#define WRAP(addr) void lifted_##addr(Ctx *c); void f_##addr(Ctx *c)

WRAP(0048DAC9) {                 /* D3DXGetDeviceCount() */
    lifted_0048DAC9(c);
    logf_("[probe] D3DXGetDeviceCount -> %u\n", c->eax.d);
}

WRAP(0048E71B) {                 /* D3DXCheckTextureRequirements(dev, flags*, w*, h*, fmt*) */
    uint32_t pf = M32(c->esp.d + 8), pw = M32(c->esp.d + 12), ph = M32(c->esp.d + 16), pfmt = M32(c->esp.d + 20);
    logf_("[probe] CheckTextureRequirements in: flags %u w %u h %u fmt %u\n", pf ? M32(pf) : 0,
          pw ? M32(pw) : 0, ph ? M32(ph) : 0, pfmt ? M32(pfmt) : 0);
    lifted_0048E71B(c);
    logf_("[probe] CheckTextureRequirements -> %08X: flags %u w %u h %u fmt %u\n", c->eax.d, pf ? M32(pf) : 0,
          pw ? M32(pw) : 0, ph ? M32(ph) : 0, pfmt ? M32(pfmt) : 0);
}
