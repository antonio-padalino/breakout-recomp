/* Record what one process plays (and only that process: Windows 10 2004+ process loopback),
 * to a 16-bit 44.1 kHz stereo WAV. For checking the game's sound without capturing anything
 * else on the machine.
 *
 * Build: gcc -O2 -o build/proc_capture.exe tools/proc_capture.c -lole32 -lmmdevapi -luuid
 * Usage: build/proc_capture.exe PID SECONDS out.wav */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef enum { ACT_DEFAULT = 0, ACT_PROCESS_LOOPBACK = 1 } ActType;
typedef struct { DWORD TargetProcessId; DWORD ProcessLoopbackMode; } LoopParams;   /* 0 = include tree */
typedef struct { ActType ActivationType; LoopParams p; } ActParams;

typedef struct {
    IActivateAudioInterfaceCompletionHandler iface;
    LONG refs;
    HANDLE done;
} Handler;

static HRESULT STDMETHODCALLTYPE h_qi(IActivateAudioInterfaceCompletionHandler *t, REFIID riid, void **out) {
    static const GUID IID_IAgileObject_ = {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IActivateAudioInterfaceCompletionHandler) ||
        IsEqualIID(riid, &IID_IAgileObject_)) {
        *out = t;
        t->lpVtbl->AddRef(t);
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE h_add(IActivateAudioInterfaceCompletionHandler *t) { return InterlockedIncrement(&((Handler *)t)->refs); }
static ULONG STDMETHODCALLTYPE h_rel(IActivateAudioInterfaceCompletionHandler *t) { return InterlockedDecrement(&((Handler *)t)->refs); }
static HRESULT STDMETHODCALLTYPE h_done(IActivateAudioInterfaceCompletionHandler *t, IActivateAudioInterfaceAsyncOperation *op) {
    SetEvent(((Handler *)t)->done);
    return S_OK;
}
static IActivateAudioInterfaceCompletionHandlerVtbl VT = {h_qi, h_add, h_rel, h_done};

static void wav_header(FILE *f, uint32_t data) {
    uint32_t v;
    fwrite("RIFF", 1, 4, f); v = 36 + data; fwrite(&v, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    v = 16; fwrite(&v, 4, 1, f);
    WAVEFORMATEX w = {WAVE_FORMAT_PCM, 2, 44100, 176400, 4, 16, 0};
    fwrite(&w, 16, 1, f);
    fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
}

int main(int argc, char **argv) {
    if (argc < 4) { fprintf(stderr, "usage: proc_capture PID SECONDS out.wav\n"); return 2; }
    DWORD pid = (DWORD)atoi(argv[1]);
    double secs = atof(argv[2]);
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    ActParams ap = {ACT_PROCESS_LOOPBACK, {pid, 0}};
    PROPVARIANT pv;
    PropVariantInit(&pv);
    pv.vt = VT_BLOB;
    pv.blob.cbSize = sizeof ap;
    pv.blob.pBlobData = (BYTE *)&ap;
    Handler h = {{&VT}, 1, CreateEventA(NULL, FALSE, FALSE, NULL)};
    IActivateAudioInterfaceAsyncOperation *op = NULL;
    HRESULT r = ActivateAudioInterfaceAsync(L"VAD\\Process_Loopback", &IID_IAudioClient, &pv, &h.iface, &op);
    if (FAILED(r)) { fprintf(stderr, "activate failed %08lX\n", r); return 1; }
    WaitForSingleObject(h.done, 5000);
    HRESULT ar;
    IUnknown *unk = NULL;
    IActivateAudioInterfaceAsyncOperation_GetActivateResult(op, &ar, &unk);
    if (FAILED(ar) || !unk) { fprintf(stderr, "activation result %08lX\n", ar); return 1; }
    IAudioClient *ac = NULL;
    IUnknown_QueryInterface(unk, &IID_IAudioClient, (void **)&ac);
    WAVEFORMATEX wf = {WAVE_FORMAT_PCM, 2, 44100, 176400, 4, 16, 0};
    r = IAudioClient_Initialize(ac, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
                                2000000, 0, &wf, NULL);
    if (FAILED(r)) { fprintf(stderr, "initialize failed %08lX\n", r); return 1; }
    IAudioCaptureClient *cc = NULL;
    IAudioClient_GetService(ac, &IID_IAudioCaptureClient, (void **)&cc);
    FILE *f = fopen(argv[3], "wb");
    wav_header(f, 0);
    uint32_t total = 0, want = (uint32_t)(secs * 44100);
    unsigned silent_flags = 0, glitches = 0;
    IAudioClient_Start(ac);
    while (total < want) {
        Sleep(10);
        UINT32 n;
        while (SUCCEEDED(IAudioCaptureClient_GetNextPacketSize(cc, &n)) && n) {
            BYTE *d;
            DWORD fl;
            UINT32 frames;
            if (FAILED(IAudioCaptureClient_GetBuffer(cc, &d, &frames, &fl, NULL, NULL))) break;
            if (fl & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) glitches++;
            if (fl & AUDCLNT_BUFFERFLAGS_SILENT) { silent_flags++; d = NULL; }
            if (d) fwrite(d, 4, frames, f);
            else { static BYTE z[4 * 4096]; for (UINT32 left = frames; left;) { UINT32 k = left > 4096 ? 4096 : left; fwrite(z, 4, k, f); left -= k; } }
            total += frames;
            IAudioCaptureClient_ReleaseBuffer(cc, frames);
        }
    }
    IAudioClient_Stop(ac);
    fseek(f, 0, SEEK_SET);
    wav_header(f, total * 4);
    fclose(f);
    printf("captured %.1f s, %u silent packets, %u capture discontinuities\n", total / 44100.0, silent_flags, glitches);
    return 0;
}
