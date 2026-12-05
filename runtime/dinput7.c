/* DirectInput 7 (ANSI) on top of the host dinput.dll, via the generic COM bridge.
 * Ported from the Taz runtime's DirectInput 8 bridge: IDirectInputDevice7A is the first 29
 * methods of IDirectInputDevice8A, and the structures the game passes hold no pointers except
 * the data format, which is translated. */
#define DIRECTINPUT_VERSION 0x0700
#include <initguid.h>
#include <dinput.h>
#include <stdlib.h>

#include "com.h"

static int T_DI7, T_DIDEV7;
static IDirectInputDevice7A *keyboard;     /* the system keyboard device, for RECOMP_KEYS */

/* property "GUIDs" are usually MAKEDIPROP(n) integers, not pointers */
static const GUID *guid_or_const(uint32_t a) {
    return a < 0x10000 ? (const GUID *)(uintptr_t)a : (const GUID *)(RAM + a);
}

static void unsupported_1(Ctx *c) { RETURN_STDCALL(2, DIERR_UNSUPPORTED); }
static void unsupported_2(Ctx *c) { RETURN_STDCALL(3, DIERR_UNSUPPORTED); }
static void unsupported_3(Ctx *c) { RETURN_STDCALL(4, DIERR_UNSUPPORTED); }
static void unsupported_4(Ctx *c) { RETURN_STDCALL(5, DIERR_UNSUPPORTED); }

/* ------------------------------------------------------- enumeration callbacks */

typedef struct { Ctx *c; uint32_t cb, ref; } EnumCtx;

/* the struct goes on the guest stack; its address is the callback's first argument */
static BOOL call_with_struct(EnumCtx *e, const void *data, size_t size) {
    Ctx saved = *e->c;
    e->c->esp.d -= (uint32_t)((size + 15) & ~15u);
    uint32_t area = e->c->esp.d;
    memcpy(RAM + area, data, size);
    uint32_t args[2] = {area, e->ref};
    uint32_t r = guest_call(e->c, e->cb, 2, args);
    *e->c = saved;
    return r;
}

static BOOL CALLBACK enum_devices_cb(LPCDIDEVICEINSTANCEA d, LPVOID p) {
    if (GET_DIDEVICE_TYPE(d->dwDevType) == DIDEVTYPE_JOYSTICK)
        logf_("[dinput] game controller: %s\n", d->tszProductName);
    return call_with_struct(p, d, sizeof *d);
}

static BOOL CALLBACK enum_objects_cb(LPCDIDEVICEOBJECTINSTANCEA d, LPVOID p) {
    return call_with_struct(p, d, sizeof *d);
}

/* ----------------------------------------------------------- IDirectInput7A */

static uint32_t create_device(Ctx *c, uint32_t self_g, uint32_t guid, uint32_t out) {
    IDirectInput7A *self = com_host(c, self_g);
    IDirectInputDevice7A *dev = NULL;
    const GUID *g = (const GUID *)(RAM + guid);
    HRESULT r = self->lpVtbl->CreateDeviceEx(self, g, &IID_IDirectInputDevice7A, (void **)&dev, NULL);
    if (SUCCEEDED(r) && IsEqualGUID(g, &GUID_SysKeyboard)) keyboard = dev;
    logf_("[dinput] CreateDevice(%s) -> %08lX\n",
          IsEqualGUID(g, &GUID_SysKeyboard) ? "keyboard" : IsEqualGUID(g, &GUID_SysMouse) ? "mouse" : "other", r);
    M32(out) = SUCCEEDED(r) ? com_wrap(dev, T_DIDEV7) : 0;
    return (uint32_t)r;
}

/* CreateDevice(this, rguid, device**, outer): every device is handed out as IDirectInputDevice7A,
 * whose vtable starts like the older device interfaces */
static void di_CreateDevice(Ctx *c)   { RETURN_STDCALL(4, create_device(c, ARG(0), ARG(1), ARG(2))); }
/* CreateDeviceEx(this, rguid, riid, device**, outer) */
static void di_CreateDeviceEx(Ctx *c) { RETURN_STDCALL(5, create_device(c, ARG(0), ARG(1), ARG(3))); }

static void di_EnumDevices(Ctx *c) {
    /* this, devType, callback, ref, flags */
    IDirectInput7A *self = com_host(c, ARG(0));
    EnumCtx e = {c, ARG(2), ARG(3)};
    RETURN_STDCALL(5, (uint32_t)self->lpVtbl->EnumDevices(self, ARG(1), enum_devices_cb, &e, ARG(4)));
}

static void di_GetDeviceStatus(Ctx *c) {
    IDirectInput7A *self = com_host(c, ARG(0));
    RETURN_STDCALL(2, (uint32_t)self->lpVtbl->GetDeviceStatus(self, (REFGUID)GP(1)));
}

static void di_RunControlPanel(Ctx *c) { RETURN_STDCALL(3, DI_OK); }
static void di_Initialize(Ctx *c)      { RETURN_STDCALL(3, DI_OK); }

static void di_FindDevice(Ctx *c) {
    IDirectInput7A *self = com_host(c, ARG(0));
    RETURN_STDCALL(4, (uint32_t)self->lpVtbl->FindDevice(self, (REFGUID)GP(1), GP(2), GP(3)));
}

static const GuestFn VT_DI7[] = {
    com_QueryInterface, com_AddRef, com_Release,
    di_CreateDevice, di_EnumDevices, di_GetDeviceStatus, di_RunControlPanel, di_Initialize, di_FindDevice,
    di_CreateDeviceEx,
};

/* ----------------------------------------------------- IDirectInputDevice7A */

#define SELF IDirectInputDevice7A *self = com_host(c, ARG(0))

static void dev_GetCapabilities(Ctx *c) { SELF; RETURN_STDCALL(2, (uint32_t)self->lpVtbl->GetCapabilities(self, GP(1))); }

static void dev_EnumObjects(Ctx *c) {
    SELF;
    EnumCtx e = {c, ARG(1), ARG(2)};
    RETURN_STDCALL(4, (uint32_t)self->lpVtbl->EnumObjects(self, enum_objects_cb, &e, ARG(3)));
}

static void dev_GetProperty(Ctx *c) { SELF; RETURN_STDCALL(3, (uint32_t)self->lpVtbl->GetProperty(self, guid_or_const(ARG(1)), GP(2))); }
static void dev_SetProperty(Ctx *c) { SELF; RETURN_STDCALL(3, (uint32_t)self->lpVtbl->SetProperty(self, guid_or_const(ARG(1)), GP(2))); }

/* ------------------------------------------------------------- input script
 * RECOMP_KEYS="frame:KEY[*hold],..." presses KEY (a DIK name or 0xNN scancode) at the given
 * frame for `hold` sixtieths of a second (default 6), on the keyboard in both immediate and
 * buffered mode. While a script is set, the keyboard also works when the window is not focused. */

typedef struct { uint32_t frame, hold; uint8_t dik; uint8_t down_sent, up_sent; ULONGLONG start; } ScriptKey;

static int key_active(ScriptKey *k) {
    if (g_frame < k->frame) return 0;
    ULONGLONG now = GetTickCount64();
    if (!k->start) k->start = now;
    return now - k->start < (ULONGLONG)k->hold * 1000 / 60;
}

static ScriptKey script[256];
static int nscript = -1;

static const struct { const char *name; uint8_t dik; } DIK_NAMES[] = {
    {"ESCAPE", DIK_ESCAPE}, {"RETURN", DIK_RETURN}, {"ENTER", DIK_RETURN}, {"SPACE", DIK_SPACE},
    {"TAB", DIK_TAB}, {"BACK", DIK_BACK}, {"UP", DIK_UP}, {"DOWN", DIK_DOWN}, {"LEFT", DIK_LEFT},
    {"RIGHT", DIK_RIGHT}, {"LCONTROL", DIK_LCONTROL}, {"RCONTROL", DIK_RCONTROL}, {"LSHIFT", DIK_LSHIFT},
    {"RSHIFT", DIK_RSHIFT}, {"LMENU", DIK_LMENU}, {"ALT", DIK_LMENU}, {"F1", DIK_F1}, {"F2", DIK_F2},
    {"F3", DIK_F3}, {"F4", DIK_F4}, {"NUMPAD0", DIK_NUMPAD0}, {"NUMPADENTER", DIK_NUMPADENTER},
    {"A", DIK_A}, {"B", DIK_B}, {"C", DIK_C}, {"D", DIK_D}, {"E", DIK_E}, {"F", DIK_F}, {"G", DIK_G},
    {"H", DIK_H}, {"I", DIK_I}, {"J", DIK_J}, {"K", DIK_K}, {"L", DIK_L}, {"M", DIK_M}, {"N", DIK_N},
    {"O", DIK_O}, {"P", DIK_P}, {"Q", DIK_Q}, {"R", DIK_R}, {"S", DIK_S}, {"T", DIK_T}, {"U", DIK_U},
    {"V", DIK_V}, {"W", DIK_W}, {"X", DIK_X}, {"Y", DIK_Y}, {"Z", DIK_Z}, {"1", DIK_1}, {"2", DIK_2},
    {"3", DIK_3}, {"4", DIK_4}, {"5", DIK_5}, {"6", DIK_6}, {"7", DIK_7}, {"8", DIK_8}, {"9", DIK_9},
    {"0", DIK_0},
};

static void load_script(void) {
    if (nscript >= 0) return;
    nscript = 0;
    const char *e = getenv("RECOMP_KEYS");
    while (e && *e && nscript < 256) {
        ScriptKey k = {(uint32_t)strtoul(e, (char **)&e, 10), 6, 0, 0, 0, 0};
        if (*e++ != ':') break;
        char name[32];
        int n = 0;
        while (*e && *e != ',' && *e != '*' && n < 31) name[n++] = *e++;
        name[n] = 0;
        if (*e == '*') { e++; k.hold = (uint32_t)strtoul(e, (char **)&e, 10); }
        if (*e == ',') e++;
        if (!strncmp(name, "0x", 2)) k.dik = (uint8_t)strtoul(name, NULL, 16);
        for (size_t i = 0; i < sizeof DIK_NAMES / sizeof *DIK_NAMES && !k.dik; i++)
            if (!_stricmp(name, DIK_NAMES[i].name)) k.dik = DIK_NAMES[i].dik;
        if (!k.dik) { logf_("[dinput] RECOMP_KEYS: unknown key \"%s\"\n", name); continue; }
        script[nscript++] = k;
    }
    if (nscript) logf_("[dinput] input script: %d key presses\n", nscript);
}

static int scripted(IDirectInputDevice7A *dev) {
    load_script();
    return nscript > 0 && dev == keyboard;
}

static void dev_Acquire(Ctx *c) {
    SELF;
    HRESULT r = self->lpVtbl->Acquire(self);
    if (FAILED(r) && scripted(self)) r = DI_OK;        /* headless: pretend we have the keyboard */
    RETURN_STDCALL(1, (uint32_t)r);
}
static void dev_Unacquire(Ctx *c)   { SELF; RETURN_STDCALL(1, (uint32_t)self->lpVtbl->Unacquire(self)); }
static void dev_Poll(Ctx *c)        { SELF; RETURN_STDCALL(1, (uint32_t)self->lpVtbl->Poll(self)); }

/* After the F9 effects menu closes (post9.c): input made while it was open is dropped
 * (buffered events flushed once per device) and keys still held stay hidden until released. */
static struct { IDirectInputDevice7A *dev; int serial; } seen[8];
static uint8_t held_hidden[256];

static int menu_closed_since(IDirectInputDevice7A *dev) {
    int s = post9_menu_serial();
    if (!s) return 0;
    int i = 0;
    while (i < 8 && seen[i].dev && seen[i].dev != dev) i++;
    if (i == 8) return 0;
    if (seen[i].dev == dev && seen[i].serial == s) return 0;
    seen[i].dev = dev;
    seen[i].serial = s;
    return 1;
}

static void hide_held(IDirectInputDevice7A *dev, uint8_t *k, int fresh) {
    if (dev != keyboard) return;
    for (int i = 0; i < 256; i++) {
        if (fresh) held_hidden[i] = k[i] & 0x80;
        else if (!(k[i] & 0x80)) held_hidden[i] = 0;
        if (held_hidden[i]) k[i] = 0;
    }
}

static void dev_GetDeviceState(Ctx *c) {
    SELF;
    HRESULT r = self->lpVtbl->GetDeviceState(self, ARG(1), GP(2));
    if (SUCCEEDED(r) && ARG(2) && ARG(1) >= 256) hide_held(self, RAM + ARG(2), menu_closed_since(self));
    if (scripted(self) && ARG(2) && ARG(1) >= 256) {
        if (FAILED(r)) { memset(RAM + ARG(2), 0, ARG(1)); r = DI_OK; }
        for (int i = 0; i < nscript; i++)
            if (key_active(&script[i])) M8(ARG(2) + script[i].dik) = 0x80;
    }
    RETURN_STDCALL(3, (uint32_t)r);
}

static void dev_GetDeviceData(Ctx *c) {
    /* this, cbObjectData (16: DirectInput 7 has no uAppData), rgdod*, inOut*, flags */
    SELF;
    uint32_t gsize = ARG(1), garr = ARG(2), n = ARG(3) ? M32(ARG(3)) : 0;
    DIDEVICEOBJECTDATA *host = garr && n ? calloc(n, sizeof *host) : NULL;
    DWORD inout = n;
    if (menu_closed_since(self)) {           /* drop what was pressed while the menu was open */
        DWORD all = INFINITE;
        self->lpVtbl->GetDeviceData(self, sizeof(DIDEVICEOBJECTDATA), NULL, &all, 0);
    }
    HRESULT r = self->lpVtbl->GetDeviceData(self, sizeof(DIDEVICEOBJECTDATA), host, &inout, ARG(4));
    if (scripted(self)) {
        if (FAILED(r)) { inout = 0; r = DI_OK; }
        for (int i = 0; i < nscript && host && !(ARG(4) & DIGDD_PEEK); i++) {
            ScriptKey *k = &script[i];
            int active = key_active(k);
            int down = !k->down_sent && active, up = k->down_sent && !k->up_sent && !active;
            if ((down || up) && inout < n) {
                host[inout] = (DIDEVICEOBJECTDATA){k->dik, down ? 0x80u : 0u, GetTickCount(), 0};
                inout++;
                if (down) k->down_sent = 1; else k->up_sent = 1;
            }
        }
    }
    if (host) {
        for (DWORD i = 0; i < inout; i++) {
            uint32_t g = garr + i * gsize;
            M32(g) = host[i].dwOfs;
            M32(g + 4) = host[i].dwData;
            M32(g + 8) = host[i].dwTimeStamp;
            M32(g + 12) = host[i].dwSequence;
        }
        free(host);
    }
    if (ARG(3)) M32(ARG(3)) = inout;
    RETURN_STDCALL(5, (uint32_t)r);
}

static void dev_SetDataFormat(Ctx *c) {
    /* 32-bit DIDATAFORMAT: size, objSize, flags, dataSize, numObjs, rgodf*;
       32-bit DIOBJECTDATAFORMAT: pguid*, ofs, type, flags */
    SELF;
    uint32_t g = ARG(1), nobj = M32(g + 16), objs = M32(g + 20), objsize = M32(g + 4);
    DIOBJECTDATAFORMAT *o = calloc(nobj ? nobj : 1, sizeof *o);
    for (uint32_t i = 0; i < nobj; i++) {
        uint32_t e = objs + i * objsize;
        o[i].pguid = M32(e) ? (const GUID *)(RAM + M32(e)) : NULL;
        o[i].dwOfs = M32(e + 4);
        o[i].dwType = M32(e + 8);
        o[i].dwFlags = M32(e + 12);
    }
    DIDATAFORMAT f = {sizeof f, sizeof *o, M32(g + 8), M32(g + 12), nobj, o};
    HRESULT r = self->lpVtbl->SetDataFormat(self, &f);
    free(o);                                    /* DirectInput copies the format */
    RETURN_STDCALL(2, (uint32_t)r);
}

static void dev_SetEventNotification(Ctx *c) {
    SELF;
    RETURN_STDCALL(2, (uint32_t)self->lpVtbl->SetEventNotification(self, (HANDLE)(uintptr_t)ARG(1)));
}

static void dev_SetCooperativeLevel(Ctx *c) {
    SELF;
    HRESULT r = self->lpVtbl->SetCooperativeLevel(self, (HWND)(uintptr_t)ARG(1), ARG(2));
    logf_("[dinput] SetCooperativeLevel(flags %X) -> %08lX\n", ARG(2), r);
    RETURN_STDCALL(3, (uint32_t)r);
}

static void dev_GetObjectInfo(Ctx *c) { SELF; RETURN_STDCALL(4, (uint32_t)self->lpVtbl->GetObjectInfo(self, GP(1), ARG(2), ARG(3))); }
static void dev_GetDeviceInfo(Ctx *c) { SELF; RETURN_STDCALL(2, (uint32_t)self->lpVtbl->GetDeviceInfo(self, GP(1))); }
static void dev_RunControlPanel(Ctx *c) { RETURN_STDCALL(3, DI_OK); }
static void dev_Initialize(Ctx *c)      { RETURN_STDCALL(4, DI_OK); }
static void dev_GetForceFeedbackState(Ctx *c) { RETURN_STDCALL(2, DIERR_UNSUPPORTED); }
static void dev_SendForceFeedbackCommand(Ctx *c) { RETURN_STDCALL(2, DIERR_UNSUPPORTED); }

static const GuestFn VT_DIDEV7[] = {
    com_QueryInterface, com_AddRef, com_Release,
    dev_GetCapabilities, dev_EnumObjects, dev_GetProperty, dev_SetProperty, dev_Acquire, dev_Unacquire,
    dev_GetDeviceState, dev_GetDeviceData, dev_SetDataFormat, dev_SetEventNotification,
    dev_SetCooperativeLevel, dev_GetObjectInfo, dev_GetDeviceInfo, dev_RunControlPanel, dev_Initialize,
    unsupported_4 /* CreateEffect */, unsupported_3 /* EnumEffects */, unsupported_2 /* GetEffectInfo */,
    dev_GetForceFeedbackState, dev_SendForceFeedbackCommand, unsupported_3 /* EnumCreatedEffectObjects */,
    unsupported_3 /* Escape */, dev_Poll, unsupported_4 /* SendDeviceData */,
    unsupported_4 /* EnumEffectsInFile */, unsupported_4 /* WriteEffectToFile */,
};

_Static_assert(sizeof VT_DI7 / sizeof *VT_DI7 == 10, "IDirectInput7A has 10 methods");
_Static_assert(sizeof VT_DIDEV7 / sizeof *VT_DIDEV7 == 29, "IDirectInputDevice7A has 29 methods");

/* ------------------------------------------------------------------- entry */

IMPORT(DINPUT, DirectInputCreateEx) {
    /* hinst, version, riid, out**, outer */
    static int registered;
    if (!registered) {
        T_DI7 = com_register_type("IDirectInput7A", &IID_IDirectInput7A, 10, VT_DI7);
        T_DIDEV7 = com_register_type("IDirectInputDevice7A", &IID_IDirectInputDevice7A, 29, VT_DIDEV7);
        /* the older device interfaces are prefixes of IDirectInputDevice7A */
        com_register_type("IDirectInputDevice2A", &IID_IDirectInputDevice2A, 29, VT_DIDEV7);
        com_register_type("IDirectInputDeviceA", &IID_IDirectInputDeviceA, 29, VT_DIDEV7);
        registered = 1;
    }
    IDirectInput7A *di = NULL;
    HRESULT r = DirectInputCreateEx(GetModuleHandleA(NULL), ARG(1), &IID_IDirectInput7A, (void **)&di, NULL);
    logf_("[dinput] DirectInputCreateEx(version %04X) -> %08lX\n", ARG(1), r);
    if (ARG(3)) M32(ARG(3)) = SUCCEEDED(r) ? com_wrap(di, T_DI7) : 0;
    RETURN_STDCALL(5, (uint32_t)r);
}
