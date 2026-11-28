/* Host audio backend: a 44.1 kHz stereo s16 mixing ring drained by winmm waveOut.
 *
 * The PSP mixes up to 8 sceAudio output channels in hardware; each guest channel that calls
 * sceAudioOutput*Blocking pushes its buffer here. Channels keep their own write cursor over a
 * shared int32 accumulator ring, so concurrently-playing channels overlap (sum) instead of
 * interleaving in time. A feeder thread clamps accumulated samples to s16 and hands fixed-size
 * blocks to waveOut; if the game outruns real time the push clamps (drops), if it falls behind
 * the feeder emits silence. This favours "keeps running, sounds right enough" over hi-fi sync —
 * the scheduler's virtual-time pacing of the *Blocking calls stays the authority on game speed.
 *
 * Android: a native AAudio stream (shared mode, low latency) pulls from the ring in its data
 * callback; SDL3's audio stream is only the fallback when AAudio cannot open (SR_AUDIO=sdl
 * forces it, for A/B).
 */

#define _CRT_SECURE_NO_WARNINGS
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#else
#include "win_compat.h"
#include <SDL3/SDL.h>
#include <pthread.h>
#include <string.h>
#include <time.h>
#ifdef __ANDROID__
#include <aaudio/AAudio.h>
#endif
#endif
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>

#define RING_FRAMES  (1 << 16)            /* 64k frames ≈ 1.5 s of headroom */
#define RING_MASK    (RING_FRAMES - 1)
#define BLOCK_FRAMES 1024                 /* waveOut block: ~23 ms */
#define NUM_BLOCKS   4                    /* device queue ~93 ms (keeps voice near subtitles) */

static int32_t  s_accL[RING_FRAMES], s_accR[RING_FRAMES];
static uint64_t s_play = 0;               /* feeder (read) cursor, frames */
static uint64_t s_chw[8];                 /* per-channel write cursors, frames */
static int s_inited = 0, s_ok = 0;

/* win_compat's CRITICAL_SECTION is a no-op (the runtime is single-threaded there), but the audio
 * device pulls on its own thread: use a real mutex off Windows. */
#ifdef _WIN32
static CRITICAL_SECTION s_lock;
#define AUDIO_LOCK_INIT() InitializeCriticalSection(&s_lock)
#define AUDIO_LOCK()      EnterCriticalSection(&s_lock)
#define AUDIO_UNLOCK()    LeaveCriticalSection(&s_lock)
#else
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
#define AUDIO_LOCK_INIT() ((void)0)
#define AUDIO_LOCK()      pthread_mutex_lock(&s_lock)
#define AUDIO_UNLOCK()    pthread_mutex_unlock(&s_lock)
#endif

static int16_t clamp16(int32_t v) { return v < -32768 ? -32768 : v > 32767 ? 32767 : (int16_t)v; }

/* Take the next BLOCK_FRAMES from the ring as s16 stereo and advance the playhead. */
static void take_block(int16_t *out) {
    AUDIO_LOCK();
    for (int i = 0; i < BLOCK_FRAMES; i++) {
        uint32_t idx = (uint32_t)((s_play + (uint64_t)i) & RING_MASK);
        out[i * 2 + 0] = clamp16(s_accL[idx]);
        out[i * 2 + 1] = clamp16(s_accR[idx]);
        s_accL[idx] = s_accR[idx] = 0;
    }
    s_play += BLOCK_FRAMES;
    AUDIO_UNLOCK();
}

#ifdef _WIN32
static HWAVEOUT s_wo = NULL;
static WAVEHDR  s_hdr[NUM_BLOCKS];
static int16_t  s_blk[NUM_BLOCKS][BLOCK_FRAMES * 2];
static HANDLE   s_event = NULL, s_thread = NULL;
static volatile int s_run = 0;

static DWORD WINAPI feeder(LPVOID arg) {
    (void)arg;
    int next = 0;
    while (s_run) {
        WaitForSingleObject(s_event, 100);
        while (s_run) {
            WAVEHDR *h = &s_hdr[next];
            if (!(h->dwFlags & WHDR_DONE)) break;          /* block still queued */
            take_block(s_blk[next]);
            h->dwFlags &= ~WHDR_DONE;
            waveOutWrite(s_wo, h, sizeof(*h));
            next = (next + 1) % NUM_BLOCKS;
        }
    }
    return 0;
}

int sr_audio_init(void) {
    if (s_inited) return s_ok;
    s_inited = 1;
    if (getenv("SR_NOAUDIO")) return s_ok = 0;
    WAVEFORMATEX wf = {0};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 2;
    wf.nSamplesPerSec = 44100;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4;
    wf.nAvgBytesPerSec = 44100 * 4;
    s_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (waveOutOpen(&s_wo, WAVE_MAPPER, &wf, (DWORD_PTR)s_event, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        fprintf(stderr, "audio: waveOutOpen failed (silent run)\n");
        return s_ok = 0;
    }
    AUDIO_LOCK_INIT();
    for (int i = 0; i < NUM_BLOCKS; i++) {
        s_hdr[i].lpData = (LPSTR)s_blk[i];
        s_hdr[i].dwBufferLength = BLOCK_FRAMES * 4;
        waveOutPrepareHeader(s_wo, &s_hdr[i], sizeof(WAVEHDR));
        s_hdr[i].dwFlags |= WHDR_DONE;                     /* available immediately */
    }
    s_run = 1;
    s_thread = CreateThread(NULL, 0, feeder, NULL, 0, NULL);
    SetEvent(s_event);
    fprintf(stderr, "audio: waveOut 44100 Hz stereo open\n");
    return s_ok = 1;
}
#else
/* Stats for the 5 s "audio:" log line (same format on both Android backends): frames the device
 * took, and frames it found short while a channel was playing (heard as a gap / click). */
static unsigned long s_taken, s_short;

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* Called from the game thread (sr_audio_push): never print from the device callback. */
static void audio_stats(void) {
    static uint64_t t0;
    const uint64_t now = now_ms();
    if (!t0) { t0 = now; return; }
    if (now - t0 < 5000) return;
    extern unsigned long g_audio_frames[8];
    static unsigned long last[8];
    const double secs = (now - t0) / 1000.0;
    char prod[160]; int pl = 0;
    for (int ch = 0; ch < 8; ch++) {
        const unsigned long d = g_audio_frames[ch] - last[ch];
        last[ch] = g_audio_frames[ch];
        if (d) pl += snprintf(prod + pl, sizeof(prod) - (size_t)pl, " ch%d %.0f%%", ch, 100.0 * d / 44100.0 / secs);
    }
    prod[pl] = 0;
    AUDIO_LOCK();
    const unsigned long taken = s_taken, shrt = s_short;
    s_taken = s_short = 0;
    AUDIO_UNLOCK();
    fprintf(stderr, "audio: %lu frames in %.1f s (%.0f%% of real time), %lu short; produced:%s\n",
            taken, secs, 100.0 * taken / 44100.0 / secs, shrt, prod);
    t0 = now;
}

/* A channel that played within the last ~0.37 s: a short ring for it is an audible gap. */
static int any_channel_recent(void) {
    for (int ch = 0; ch < 8; ch++)
        if (s_chw[ch] > 0 && s_chw[ch] + RING_FRAMES / 4 > s_play) return 1;
    return 0;
}

/* ---- SDL3 fallback ----------------------------------------------------------------------
 * The device asks for data and gets whole BLOCK_FRAMES blocks from the ring, which is what the
 * feeder thread does with waveOut. SDL keeps the stream's own queue short, so the playhead still
 * advances in real time and sr_audio_queued() paces the game's blocking output calls. */
static void SDLCALL sdl_pull(void *ud, SDL_AudioStream *st, int additional, int total) {
    (void)ud; (void)total; (void)additional;
    static int16_t blk[BLOCK_FRAMES * 2];
    /* Keep NUM_BLOCKS blocks queued ahead of the device, like waveOut's block queue: the game
     * thread renders audio between frames, and this lead absorbs a slow frame instead of
     * playing the gap as silence. */
    while (SDL_GetAudioStreamQueued(st) < NUM_BLOCKS * (int)sizeof(blk)) {
        AUDIO_LOCK();
        for (int ch = 0; ch < 8; ch++)       /* a channel that played recently but is short now */
            if (s_chw[ch] + RING_FRAMES / 4 > s_play && s_chw[ch] > 0 && s_chw[ch] < s_play + BLOCK_FRAMES) {
                s_short += BLOCK_FRAMES; break;
            }
        s_taken += BLOCK_FRAMES;
        AUDIO_UNLOCK();
        take_block(blk);
        SDL_PutAudioStreamData(st, blk, (int)sizeof(blk));
    }
}

static int sdl_open(void) {
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "1024");
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        fprintf(stderr, "audio: SDL audio init failed: %s (silent run)\n", SDL_GetError());
        return 0;
    }
    const SDL_AudioSpec spec = { SDL_AUDIO_S16LE, 2, 44100 };
    SDL_AudioStream *st = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, sdl_pull, NULL);
    if (!st) {
        fprintf(stderr, "audio: SDL_OpenAudioDeviceStream failed: %s (silent run)\n", SDL_GetError());
        return 0;
    }
    SDL_ResumeAudioStreamDevice(st);
    fprintf(stderr, "audio: SDL %s 44100 Hz stereo open\n", SDL_GetCurrentAudioDriver());
    return 1;
}

#ifdef __ANDROID__
/* ---- native AAudio ------------------------------------------------------------------------
 * The callback takes only what the channels have written (never a half-written block), and
 * fills a shortfall with a fade of the last sample instead of hard zeros (a step to 0 is a
 * click). Shared mode: exclusive mode is refused on most phones and only adds a failed attempt. */
static AAudioStream *s_aa = NULL;
static int16_t s_aa_last_l, s_aa_last_r;
static volatile int s_aa_reopening = 0;
static volatile int32_t s_aa_burst = 0;
static int aa_open(void);

static aaudio_data_callback_result_t aa_data_cb(AAudioStream *st, void *ud, void *audioData, int32_t numFrames) {
    (void)st; (void)ud;
    int16_t *out = (int16_t *)audioData;
    AUDIO_LOCK();
    uint64_t max_w = s_play;
    for (int c = 0; c < 8; c++) if (s_chw[c] > max_w) max_w = s_chw[c];
    const uint64_t avail = max_w - s_play;
    const int take = avail < (uint64_t)numFrames ? (int)avail : numFrames;
    for (int i = 0; i < take; i++) {
        const uint32_t idx = (uint32_t)((s_play + (uint64_t)i) & RING_MASK);
        s_aa_last_l = out[i * 2 + 0] = clamp16(s_accL[idx]);
        s_aa_last_r = out[i * 2 + 1] = clamp16(s_accR[idx]);
        s_accL[idx] = s_accR[idx] = 0;
    }
    if (take < numFrames && any_channel_recent()) s_short += (unsigned long)(numFrames - take);
    for (int i = take; i < numFrames; i++) {
        s_aa_last_l = (int16_t)((s_aa_last_l * 63) >> 6);
        s_aa_last_r = (int16_t)((s_aa_last_r * 63) >> 6);
        out[i * 2 + 0] = s_aa_last_l;
        out[i * 2 + 1] = s_aa_last_r;
    }
    s_play += (uint64_t)take;
    s_taken += (unsigned long)take;
    AUDIO_UNLOCK();
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

/* The stream dies when the output route changes (headphones, Bluetooth): reopen it, from a
 * thread of our own (AAudio forbids closing a stream from its callbacks). */
static void *aa_reopen_thread(void *arg) {
    (void)arg;
    if (s_aa) {
        AAudioStream_requestStop(s_aa);
        AAudioStream_close(s_aa);
        s_aa = NULL;
    }
    if (!aa_open()) fprintf(stderr, "audio: AAudio reopen failed (silent)\n");
    __atomic_store_n(&s_aa_reopening, 0, __ATOMIC_SEQ_CST);
    return NULL;
}

static void aa_err_cb(AAudioStream *st, void *ud, aaudio_result_t error) {
    (void)st; (void)ud;
    fprintf(stderr, "audio: AAudio error %d (%s)\n", (int)error, AAudio_convertResultToText(error));
    if (error == AAUDIO_ERROR_DISCONNECTED && !__atomic_exchange_n(&s_aa_reopening, 1, __ATOMIC_SEQ_CST)) {
        pthread_t th;
        if (pthread_create(&th, NULL, aa_reopen_thread, NULL) == 0) pthread_detach(th);
        else __atomic_store_n(&s_aa_reopening, 0, __ATOMIC_SEQ_CST);
    }
}

/* App lifecycle: the stream keeps the audio HAL awake (and plays a silent stream) in the
 * background unless paused. */
static bool SDLCALL aa_lifecycle(void *ud, SDL_Event *e) {
    (void)ud;
    if (__atomic_load_n(&s_aa_reopening, __ATOMIC_SEQ_CST)) return true;
    AAudioStream *st = s_aa;
    if (!st) return true;
    if (e->type == SDL_EVENT_DID_ENTER_BACKGROUND) AAudioStream_requestPause(st);
    else if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) AAudioStream_requestStart(st);
    return true;
}

static int aa_open(void) {
    AAudioStreamBuilder *b = NULL;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK || !b) return 0;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSampleRate(b, 44100);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setDataCallback(b, aa_data_cb, NULL);
    AAudioStreamBuilder_setErrorCallback(b, aa_err_cb, NULL);
    AAudioStream *st = NULL;
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &st);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK || !st) {
        fprintf(stderr, "audio: AAudio openStream failed (%d %s)\n", (int)r, AAudio_convertResultToText(r));
        return 0;
    }
    /* Device buffer: 6 bursts (~12-24 ms on most phones), so a late callback thread does not
     * underrun; the game-side lead (sr_audio_block_frames) covers game-thread stalls. */
    const int32_t burst = AAudioStream_getFramesPerBurst(st);
    const int32_t cap = AAudioStream_getBufferCapacityInFrames(st);
    if (burst > 0) {
        int32_t target = burst * 6;
        if (cap > 0 && target > cap) target = cap;
        AAudioStream_setBufferSizeInFrames(st, target);
        s_aa_burst = burst;
    }
    s_aa = st;
    r = AAudioStream_requestStart(st);
    if (r != AAUDIO_OK) {
        fprintf(stderr, "audio: AAudio requestStart failed (%d %s)\n", (int)r, AAudio_convertResultToText(r));
        AAudioStream_close(st);
        s_aa = NULL;
        return 0;
    }
    static int watch;                    /* SDL paused its own audio in the background; do the same */
    if (!watch) watch = SDL_AddEventWatch(aa_lifecycle, NULL) ? 1 : -1;
    fprintf(stderr, "audio: AAudio %d Hz stereo open (burst %d, buffer %d of %d, %s)\n",
            AAudioStream_getSampleRate(st), (int)burst, (int)AAudioStream_getBufferSizeInFrames(st), (int)cap,
            AAudioStream_getPerformanceMode(st) == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY ? "low latency" : "normal");
    return 1;
}
#endif /* __ANDROID__ */

int sr_audio_init(void) {
    if (s_inited) return s_ok;
    s_inited = 1;
    if (getenv("SR_NOAUDIO")) return s_ok = 0;
    AUDIO_LOCK_INIT();
#ifdef __ANDROID__
    const char *be = getenv("SR_AUDIO");
    if (!(be && !strcmp(be, "sdl")) && aa_open()) return s_ok = 1;
#endif
    return s_ok = sdl_open();
}
#endif

/* Mix nframes of interleaved stereo s16 into the channel's slice of the ring.
 * volL/volR are 0..0x8000 (PSP panned-output volumes). */
unsigned long g_audio_frames[8];         /* frames submitted per channel (SR_SCHEDSTAT) */

/* A channel further than this ahead of the playhead (it kept writing while the device was not
 * pulling, e.g. the stream was reopening) snaps back near the playhead instead of playing
 * seconds late. Normal pacing keeps channels within n + 2 blocks (hle.c audio_output). */
static volatile uint64_t s_max_ahead = 16384;
void sr_audio_set_max_ahead(int frames) {
    if (frames < 8192) frames = 8192;
    if (frames > RING_FRAMES) frames = RING_FRAMES;
    s_max_ahead = (uint64_t)frames;
}

void sr_audio_push(int ch, const int16_t *lr, int nframes, int volL, int volR) {
    if (!sr_audio_init() || nframes <= 0) return;
    if (ch < 0) ch = 0;
    ch &= 7;
    g_audio_frames[ch] += (unsigned long)nframes;
    /* SR_WAVDUMP=1: append every submitted buffer (volume applied) to audio_ch<N>.raw
     * (s16 stereo 44.1 kHz) -- what the game produced, independent of host playback timing. */
    {
        static int dump = -1; static FILE *f[8];
        if (dump < 0) dump = getenv("SR_WAVDUMP") ? 1 : 0;
        if (dump) {
            if (!f[ch]) { char p[32]; snprintf(p, sizeof p, "audio_ch%d.raw", ch); f[ch] = fopen(p, "wb"); }
            if (f[ch]) {
                for (int i = 0; i < nframes; i++) {
                    int16_t o[2] = { (int16_t)(((int32_t)lr[i * 2] * volL) >> 15),
                                     (int16_t)(((int32_t)lr[i * 2 + 1] * volR) >> 15) };
                    fwrite(o, sizeof o, 1, f[ch]);
                }
                fflush(f[ch]);
            }
        }
    }
    AUDIO_LOCK();
    uint64_t w = s_chw[ch];
    if (w < s_play) w = s_play;                            /* channel fell behind: snap to now */
#ifdef __ANDROID__
    if (w > s_play + s_max_ahead) {                        /* far ahead: drop the stale tail */
        const uint64_t snap = s_play + 4096;
        for (uint64_t k = snap; k < w; k++) {
            const uint32_t idx = (uint32_t)(k & RING_MASK);
            s_accL[idx] = s_accR[idx] = 0;
        }
        w = snap;
    }
#endif
    if (w + (uint64_t)nframes > s_play + RING_FRAMES)      /* too far ahead: clamp (drop tail) */
        nframes = (int)(s_play + RING_FRAMES - w);
    for (int i = 0; i < nframes; i++) {
        uint32_t idx = (uint32_t)((w + (uint64_t)i) & RING_MASK);
        s_accL[idx] += ((int32_t)lr[i * 2 + 0] * volL) >> 15;
        s_accR[idx] += ((int32_t)lr[i * 2 + 1] * volR) >> 15;
    }
    s_chw[ch] = w + (uint64_t)(nframes > 0 ? nframes : 0);
    AUDIO_UNLOCK();
#ifndef _WIN32
    audio_stats();
#endif
}

/* The feeder hands waveOut BLOCK_FRAMES at a time, so a channel must stay at least that far
 * ahead of the playhead or the block is taken half-written. With AAudio the callback never takes
 * half-written data, so this is only the lead that absorbs game-thread stalls (GPU fence waits at
 * 3x/4x 144 Hz reach 35+ ms): 3 bursts, at least 2048 frames, at most 4096. */
int sr_audio_block_frames(void) {
#ifdef __ANDROID__
    const int32_t burst = s_aa_burst;
    if (s_aa && burst > 0) {
        int b = (int)burst * 3;
        if (b < 2048) b = 2048;
        if (b > 4096) b = 4096;
        return b;
    }
#endif
    return BLOCK_FRAMES;
}

/* Frames this channel has queued ahead of the playhead (-1: no host audio). The blocking
 * output calls pace against this, like real hardware, so drift self-corrects instead of
 * accumulating (an open-loop sleep of the buffer duration always runs slightly slow). */
int sr_audio_queued(int ch) {
    if (!s_ok) return -1;
    ch &= 7;
    AUDIO_LOCK();
    uint64_t w = s_chw[ch], p = s_play;
    AUDIO_UNLOCK();
    return w > p ? (int)(w - p) : 0;
}
