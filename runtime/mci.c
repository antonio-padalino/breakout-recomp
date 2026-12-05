/* WINMM MCI: the game's CD-audio music ("cdaudio" device), played from the disc image.
 *
 * The disc's 48 audio tracks follow the data track in game/Breakout.iso as raw 44.1 kHz 16-bit
 * stereo PCM without a track table. tools/cd_tracks.py finds them by their silent gaps and
 * writes game/cd_tracks.txt ("track offset length", offsets into the image); this file streams
 * the requested range from the image to a host waveOut device on its own thread.
 *
 * The game opens "cdaudio", sets the time format to TMSF and plays one track at a time
 * (from track N to track N+1, or to 2:59 into track 49), with MCI_NOTIFY. It sets the CD volume
 * with auxSetVolume on the MCI device id, per frame, and pauses the CD in its pause menu.
 * Notifications follow MCI: SUCCESSFUL at the end of the range, SUPERSEDED when a new PLAY
 * replaces a pending one, ABORTED on STOP/PAUSE.
 *
 * RECOMP_CD_IMAGE / RECOMP_CD_TRACKS override the image and track table paths; without them
 * the drive plays silently (every command still succeeds). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#include "runtime.h"

#define CD_DEVICE_ID   1
#define MAX_TRACKS     99
#define BYTES_PER_SEC  176400u
#define FRAME_BYTES    2352u            /* one CD frame (sector) = 1/75 s */
#define BUF_BYTES      (FRAME_BYTES * 2)   /* ~27 ms per waveOut buffer: volume follows the game closely */
#define NUM_BUFS       14                  /* ~370 ms queued */

#define MM_MCINOTIFY_         0x3B9

typedef struct { uint64_t off, len; } Track;
static Track tracks[MAX_TRACKS + 1];    /* index = track number; 2..ntracks audio */
static int last_track = 1;              /* highest track number (1 = data only) */

static CRITICAL_SECTION lock;
static HANDLE thread, wake;
static FILE *image;
static uint32_t time_format = 0;        /* MCI_FORMAT_MILLISECONDS */
static int playing, paused;
static uint64_t pos, end_pos;           /* byte offsets into the image */
static int report_level;                /* log the level of the next buffer (after PLAY) */
static uint32_t notify_hwnd;            /* 0: no notification pending */
uint32_t g_cd_volume = 0xFFFFFFFFu;     /* aux volume: low word left, high word right */

/* ------------------------------------------------------------- track table */

static void load_tracks(void) {
    const char *img = getenv("RECOMP_CD_IMAGE"), *tab = getenv("RECOMP_CD_TRACKS");
    if (!img) img = "game\\Breakout.iso";
    if (!tab) tab = "game\\cd_tracks.txt";
    FILE *t = fopen(tab, "r");
    if (t) {
        int n;
        unsigned long long off, len;
        while (fscanf(t, "%d %llu %llu", &n, &off, &len) == 3)
            if (n >= 2 && n <= MAX_TRACKS) { tracks[n] = (Track){off, len}; if (n > last_track) last_track = n; }
        fclose(t);
    }
    image = last_track > 1 ? fopen(img, "rb") : NULL;
    if (image) logf_("[mci] CD audio: %d tracks from %s\n", last_track - 1, img);
    else { logf_("[mci] CD audio: no %s or %s (run tools/cd_tracks.py): music is silent\n", tab, img); last_track = 49; }
}

/* the track holding image offset p (2..last_track), or 0 */
static int track_at(uint64_t p) {
    for (int n = 2; n <= last_track; n++)
        if (p >= tracks[n].off && p < tracks[n].off + tracks[n].len) return n;
    return 0;
}

/* a TMSF position (track | min << 8 | sec << 16 | frame << 24) to an image offset */
static uint64_t tmsf_to_offset(uint32_t v) {
    int n = v & 0xFF;
    if (n < 2) n = 2;
    if (n > last_track) return tracks[last_track].off + tracks[last_track].len;
    uint64_t o = ((uint64_t)((v >> 8) & 0xFF) * 60 + ((v >> 16) & 0xFF)) * BYTES_PER_SEC + ((v >> 24) & 0xFF) * FRAME_BYTES;
    if (o > tracks[n].len) o = tracks[n].len;
    return tracks[n].off + o;
}

static uint32_t offset_to_tmsf(uint64_t p) {
    int n = track_at(p);
    if (!n) return 0;
    uint64_t f = (p - tracks[n].off) / FRAME_BYTES;
    return (uint32_t)n | (uint32_t)(f / 4500) << 8 | (uint32_t)(f / 75 % 60) << 16 | (uint32_t)(f % 75) << 24;
}

static uint64_t disc_end(void) { return tracks[last_track].off + tracks[last_track].len; }

/* MSF length (min | sec << 8 | frame << 16) of a byte count */
static uint32_t bytes_to_msf(uint64_t b) {
    uint64_t f = b / FRAME_BYTES;
    return (uint32_t)(f / 4500) | (uint32_t)(f / 75 % 60) << 8 | (uint32_t)(f % 75) << 16;
}

/* ------------------------------------------------------------------ player */

static void post_notify(uint32_t code) {
    if (!notify_hwnd) return;
    PostMessageA((HWND)(uintptr_t)notify_hwnd, MM_MCINOTIFY_, code, CD_DEVICE_ID);
    notify_hwnd = 0;
}

/* the next buffer of music. The image is read outside the lock (only this thread reads it),
 * so a slow read never holds up the game's MCI calls. The game's aux volume is applied as a
 * ramp from the previous buffer's gain: its fades (one step per frame) come out smooth instead
 * of as steps, which click. */
static void fill(int16_t *buf) {
    static float gl = -1, gr = -1;                  /* gain at the end of the last buffer */
    uint32_t got = 0, want = 0;
    uint64_t at = 0;
    EnterCriticalSection(&lock);
    if (playing && image) {
        uint64_t left = end_pos > pos ? end_pos - pos : 0;
        want = left < BUF_BYTES ? (uint32_t)left : BUF_BYTES;
        at = pos;
        pos += want;
        if (want < BUF_BYTES) {                     /* end of the range */
            playing = 0;
            logf_("[mci] end of range, notify %s\n", notify_hwnd ? "SUCCESSFUL" : "none");
            post_notify(MCI_NOTIFY_SUCCESSFUL);
        }
    }
    uint32_t vol = g_cd_volume;
    LeaveCriticalSection(&lock);
    if (want) {
        _fseeki64(image, (long long)at, SEEK_SET);
        got = (uint32_t)fread(buf, 1, want, image) & ~3u;
    }
    memset((uint8_t *)buf + got, 0, BUF_BYTES - got);
    if (report_level && got) {
        int peak = 0;
        for (uint32_t i = 0; i < got / 2; i++) peak = abs(buf[i]) > peak ? abs(buf[i]) : peak;
        logf_("[mci] streaming: first buffer peak %d, volume %08X\n", peak, vol);
        report_level = 0;
    }
    float tl = (float)(vol & 0xFFFF) / 65535.0f, tr = (float)(vol >> 16) / 65535.0f;
    if (gl < 0) { gl = tl; gr = tr; }
    uint32_t n = BUF_BYTES / 4;
    if (gl != 1.0f || gr != 1.0f || tl != 1.0f || tr != 1.0f)
        for (uint32_t i = 0; i < n; i++) {
            float k = (float)(i + 1) / (float)n;
            buf[2 * i] = (int16_t)lrintf(buf[2 * i] * (gl + (tl - gl) * k));
            buf[2 * i + 1] = (int16_t)lrintf(buf[2 * i + 1] * (gr + (tr - gr) * k));
        }
    gl = tl; gr = tr;
}

static DWORD WINAPI player(void *unused) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);   /* as audio threads are */
    WAVEFORMATEX wf = {WAVE_FORMAT_PCM, 2, 44100, BYTES_PER_SEC, 4, 16, 0};
    HWAVEOUT wo;
    if (waveOutOpen(&wo, WAVE_MAPPER, &wf, (DWORD_PTR)wake, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        logf_("[mci] waveOutOpen failed: music is silent\n");
        return 0;
    }
    static int16_t data[NUM_BUFS][BUF_BYTES / 2];
    WAVEHDR hdr[NUM_BUFS];
    for (int i = 0; i < NUM_BUFS; i++) {
        hdr[i] = (WAVEHDR){(LPSTR)data[i], BUF_BYTES, 0, 0, 0, 0, NULL, 0};
        waveOutPrepareHeader(wo, &hdr[i], sizeof hdr[i]);
        fill(data[i]);
        waveOutWrite(wo, &hdr[i], sizeof hdr[i]);
    }
    /* buffers go back in the order they were queued (next): the data stays in sequence */
    int next = 0, underruns = 0;
    for (;;) {
        WaitForSingleObject(wake, 20);
        int ndone = 0;
        for (int i = 0; i < NUM_BUFS; i++) ndone += (hdr[i].dwFlags & WHDR_DONE) != 0;
        if (ndone == NUM_BUFS && playing && underruns++ < 20) logf_("[mci] music buffer underrun\n");
        while (hdr[next].dwFlags & WHDR_DONE) {
            fill(data[next]);
            waveOutWrite(wo, &hdr[next], sizeof hdr[next]);
            next = (next + 1) % NUM_BUFS;
        }
    }
}

static void init(void) {
    static int done;
    if (done) return;
    done = 1;
    InitializeCriticalSection(&lock);
    load_tracks();
    wake = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (image) thread = CreateThread(NULL, 0, player, NULL, 0, NULL);
}

/* --------------------------------------------------------------- commands */

static const char *cmd_name(uint32_t m) {
    switch (m) {
    case 0x803: return "OPEN"; case 0x804: return "CLOSE"; case 0x806: return "PLAY"; case 0x807: return "SEEK";
    case 0x808: return "STOP"; case 0x809: return "PAUSE"; case 0x80D: return "SET"; case 0x814: return "STATUS";
    case 0x855: return "RESUME";
    default: return "?";
    }
}

/* a position argument in the current time format to an image offset */
static uint64_t pos_arg(uint32_t v) {
    if (time_format == 10) return tmsf_to_offset(v);                     /* TMSF */
    if (time_format == 0) return tracks[2].off + (uint64_t)v * BYTES_PER_SEC / 1000;   /* ms (approx.) */
    return tracks[2].off;
}

static uint32_t status(uint32_t flags, uint32_t item, uint32_t track) {
    int has_track = (flags & 0x10) != 0;                                  /* MCI_TRACK */
    switch (item) {
    case 1:                                                               /* LENGTH */
        if (has_track) return track >= 2 && (int)track <= last_track ? bytes_to_msf(tracks[track].len) : 0;
        return bytes_to_msf(disc_end() - tracks[2].off);
    case 2:                                                               /* POSITION */
        if (has_track) return track >= 2 && (int)track <= last_track ? (uint32_t)track : 0;
        return time_format == 10 ? offset_to_tmsf(pos) : (uint32_t)((pos - tracks[2].off) * 1000 / BYTES_PER_SEC);
    case 3: return (uint32_t)last_track;                                  /* NUMBER_OF_TRACKS */
    case 4: return playing ? 526 : paused ? 529 : 525;                    /* MODE: PLAY / PAUSE / STOP */
    case 5: return 1;                                                     /* MEDIA_PRESENT */
    case 6: return time_format;                                           /* TIME_FORMAT */
    case 7: return 1;                                                     /* READY */
    case 8: { int n = track_at(pos); return n ? (uint32_t)n : 2; }        /* CURRENT_TRACK */
    case 0x4001: return track == 1 ? 1089 : 1088;                         /* TYPE_TRACK: OTHER / AUDIO */
    default: logf_("[mci] STATUS item %X not handled\n", item); return 0;
    }
}

IMPORT(WINMM, mciSendCommandA) {
    /* device, message, flags, params */
    uint32_t dev = ARG(0), msg = ARG(1), flags = ARG(2), p = ARG(3);
    uint32_t r = 0;
    init();
    EnterCriticalSection(&lock);
    switch (msg) {
    case 0x803:                                     /* MCI_OPEN: dwCallback, wDeviceID, type, element, alias */
        if (p) M32(p + 4) = CD_DEVICE_ID;
        break;
    case 0x80D:                                     /* MCI_SET: dwCallback, dwTimeFormat, dwAudio */
        if ((flags & 0x400) && p) time_format = M32(p + 4);     /* MCI_SET_TIME_FORMAT */
        break;
    case 0x806: {                                   /* MCI_PLAY: dwCallback, dwFrom, dwTo */
        if (notify_hwnd) post_notify((flags & 1) ? MCI_NOTIFY_SUPERSEDED : MCI_NOTIFY_ABORTED);
        if ((flags & 4) && p) pos = pos_arg(M32(p + 4));
        end_pos = (flags & 8) && p ? pos_arg(M32(p + 8)) : disc_end();
        if (end_pos > disc_end()) end_pos = disc_end();
        if (end_pos < pos) end_pos = pos;
        playing = 1;
        paused = 0;
        report_level = 1;
        if (flags & 1) notify_hwnd = p ? M32(p) : 0;
        logf_("[mci] PLAY track %d: %.1f s (from %08X to %08X)\n", track_at(pos),
              (double)(end_pos - pos) / BYTES_PER_SEC, (flags & 4) && p ? M32(p + 4) : 0, (flags & 8) && p ? M32(p + 8) : 0);
        break;
    }
    case 0x808:                                     /* STOP */
    case 0x809:                                     /* PAUSE */
        if (playing || notify_hwnd) logf_("[mci] %s\n", cmd_name(msg));
        if (notify_hwnd) post_notify(MCI_NOTIFY_ABORTED);
        paused = playing && msg == 0x809;
        playing = 0;
        break;
    case 0x855:                                     /* RESUME */
        if (paused) { playing = 1; paused = 0; }
        break;
    case 0x804: playing = paused = 0; notify_hwnd = 0; break;   /* CLOSE */
    case 0x807:                                     /* SEEK: dwCallback, dwTo */
        playing = paused = 0;
        pos = (flags & 8) && p ? pos_arg(M32(p + 4)) : (flags & 0x100) ? tracks[2].off : (flags & 0x200) ? disc_end() : pos;
        break;
    case 0x814: {                                   /* MCI_STATUS: dwCallback, dwReturn, dwItem, dwTrack */
        if (p) M32(p + 4) = status(flags, M32(p + 8), M32(p + 12));
        break;
    }
    default:
        logf_("[mci] command %X (flags %X) not handled\n", msg, flags);
        break;
    }
    LeaveCriticalSection(&lock);
    if (msg != 0x814 && msg != 0x809 && msg != 0x808 && msg != 0x806)
        logf_("[mci] %s (device %u, flags %X) -> %u\n", cmd_name(msg), dev, flags, r);
    RETURN_STDCALL(4, r);
}

IMPORT(WINMM, mciGetErrorStringA) {
    /* error, buffer, length */
    if (ARG(1) && ARG(2)) snprintf((char *)(RAM + ARG(1)), ARG(2), "MCI error %u", ARG(0));
    RETURN_STDCALL(3, 1);
}

/* aux volume: the game passes the MCI device id as the aux device */
IMPORT(WINMM, auxGetVolume) { if (ARG(1)) M32(ARG(1)) = g_cd_volume; RETURN_STDCALL(2, 0); }
IMPORT(WINMM, auxSetVolume) {
    if (ARG(1) != g_cd_volume)
        logf_("[mci] aux volume %08X (music setting %d, fade %d)\n", ARG(1), (int)M32(0x4ACB04), (int)M32(0x4B94F0));
    g_cd_volume = ARG(1);
    RETURN_STDCALL(2, 0);
}
