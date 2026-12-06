/* Linux build: the waveOut subset the CD music player uses (runtime/mci.c), on an SDL audio
 * device. Buffers written with waveOutWrite play in order from SDL's audio callback; a finished
 * buffer gets WHDR_DONE and, with CALLBACK_EVENT, the event is set - as on Windows. */
#include <stdio.h>
#include <string.h>

#include <SDL2/SDL.h>
#include <windows.h>

#define MAXQ 64

typedef struct {
    SDL_AudioDeviceID dev;
    HANDLE event;
    WAVEHDR *q[MAXQ];
    int head, count;
    DWORD pos;                       /* bytes of q[head] already played */
} WaveOut;

static void callback(void *user, Uint8 *out, int len) {
    WaveOut *w = user;
    while (len > 0) {
        if (!w->count) { memset(out, 0, (size_t)len); return; }
        WAVEHDR *h = w->q[w->head];
        DWORD left = h->dwBufferLength - w->pos, n = left < (DWORD)len ? left : (DWORD)len;
        memcpy(out, h->lpData + w->pos, n);
        out += n;
        len -= (int)n;
        w->pos += n;
        if (w->pos >= h->dwBufferLength) {
            h->dwFlags |= WHDR_DONE;
            w->head = (w->head + 1) % MAXQ;
            w->count--;
            w->pos = 0;
            if (w->event) SetEvent(w->event);
        }
    }
}

UINT waveOutOpen(HWAVEOUT *out, UINT dev, const WAVEFORMATEX *wf, DWORD_PTR cb, DWORD_PTR inst, DWORD flags) {
    (void)dev; (void)inst;
    if (!SDL_WasInit(SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        fprintf(stderr, "[winmm] SDL audio: %s\n", SDL_GetError());
        return 1;
    }
    WaveOut *w = calloc(1, sizeof *w);
    w->event = (flags & CALLBACK_EVENT) ? (HANDLE)cb : NULL;
    SDL_AudioSpec want = {0}, have;
    want.freq = (int)wf->nSamplesPerSec;
    want.format = wf->wBitsPerSample == 8 ? AUDIO_U8 : AUDIO_S16LSB;
    want.channels = (Uint8)wf->nChannels;
    want.samples = 1024;
    want.callback = callback;
    want.userdata = w;
    w->dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!w->dev) { fprintf(stderr, "[winmm] waveOutOpen: %s\n", SDL_GetError()); free(w); return 1; }
    SDL_PauseAudioDevice(w->dev, 0);
    *out = (HWAVEOUT)w;
    return MMSYSERR_NOERROR;
}

UINT waveOutPrepareHeader(HWAVEOUT h, WAVEHDR *hdr, UINT size) {
    (void)h; (void)size;
    hdr->dwFlags |= WHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

UINT waveOutWrite(HWAVEOUT h, WAVEHDR *hdr, UINT size) {
    (void)size;
    WaveOut *w = (WaveOut *)h;
    SDL_LockAudioDevice(w->dev);
    hdr->dwFlags &= ~(DWORD)WHDR_DONE;
    if (w->count < MAXQ) w->q[(w->head + w->count++) % MAXQ] = hdr;
    SDL_UnlockAudioDevice(w->dev);
    return MMSYSERR_NOERROR;
}

UINT waveOutReset(HWAVEOUT h) {
    WaveOut *w = (WaveOut *)h;
    SDL_LockAudioDevice(w->dev);
    while (w->count) { w->q[w->head]->dwFlags |= WHDR_DONE; w->head = (w->head + 1) % MAXQ; w->count--; }
    w->pos = 0;
    SDL_UnlockAudioDevice(w->dev);
    return MMSYSERR_NOERROR;
}

UINT waveOutClose(HWAVEOUT h) {
    WaveOut *w = (WaveOut *)h;
    SDL_CloseAudioDevice(w->dev);
    free(w);
    return MMSYSERR_NOERROR;
}
