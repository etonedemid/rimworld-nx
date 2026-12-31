// Sound for the guest: a short queue of 48 kHz stereo s16 buffers into libnx audout. guest/jack-stub.c (libjack.so.0) finds
// these functions by name (LX_HOST_SYMBOL) and calls them on its own thread. None of them waits: the waiting is done in the
// guest, so that a thread is never parked on the Horizon side.
#include <stdlib.h>
#include <string.h>
#include "lx.h"

#define FRAMES 1024   // one buffer is 4096 bytes, audout's unit; the same number is in guest/jack-stub.c
#define NBUF 3        // 64 ms of queue

static s16 mem[NBUF][FRAMES * 2] __attribute__((aligned(0x1000)));
static AudioOutBuffer bufs[NBUF];
static int queued[NBUF], nqueued, next, up, peak;   // peak: the loudest sample so far, 0 as long as all is silence
static struct { uint64_t appended, released, underruns, errors; } st;   // guest/jack-stub.c has the same four

static int au_open(void) {
    if (up) return 0;
    Result rc = audoutInitialize();
    if (R_FAILED(rc)) { lx_logf("audio: audoutInitialize %#x\n", rc); return -1; }
    up = 1;
    return 0;
}

static int au_start(void) {
    if (au_open()) return -1;
    memset(queued, 0, sizeof queued);
    memset(&st, 0, sizeof st);
    nqueued = next = peak = 0;
    Result rc = audoutStartAudioOut();
    if (R_FAILED(rc)) { lx_logf("audio: audoutStartAudioOut %#x\n", rc); return -1; }
    lx_logf("audio: audout up, %u Hz, %u channels\n", audoutGetSampleRate(), audoutGetChannelCount());
    return 0;
}

static void reclaim(void) {
    AudioOutBuffer *rel = NULL;
    u32 n = 0;
    while (R_SUCCEEDED(audoutGetReleasedAudioOutBuffer(&rel, &n)) && n && rel) {
        for (int i = 0; i < NBUF; i++)
            if (rel == &bufs[i] && queued[i]) { queued[i] = 0; nqueued--; st.released++; }
        rel = NULL; n = 0;
    }
}

// FRAMES stereo frames: 1 taken, 0 the queue is full (come back in a few ms), -1 audout refused them
static int au_write(const s16 *samples) {
    reclaim();
    if (queued[next]) return 0;
    if (st.appended && !nqueued && !st.underruns++) lx_logf("audio: first underrun after %lu buffers\n", st.appended);
    memcpy(mem[next], samples, sizeof mem[next]);
    armDCacheFlush(mem[next], sizeof mem[next]);
    int loud = 0;
    for (int i = 0; i < FRAMES * 2; i++) if (abs(samples[i]) > loud) loud = abs(samples[i]);
    if (loud && !peak) lx_logf("audio: first sound in buffer %lu\n", st.appended);
    if (loud > peak) peak = loud;
    bufs[next] = (AudioOutBuffer){ .buffer = mem[next], .buffer_size = sizeof mem[next], .data_size = sizeof mem[next] };
    Result rc = audoutAppendAudioOutBuffer(&bufs[next]);
    if (R_FAILED(rc)) {
        if (!st.errors++) lx_logf("audio: audoutAppendAudioOutBuffer %#x\n", rc);
        return -1;
    }
    queued[next] = 1; nqueued++;
    next = (next + 1) % NBUF;
    if (++st.appended % 2813 == 0)   // once a minute
        lx_logf("audio: %lu buffers, %lu underruns, peak %d\n", st.appended, st.underruns, peak);
    return 1;
}

// closing the session is what makes the service let go of the queued buffers
static void au_stop(void) {
    if (!up) return;
    reclaim();
    lx_logf("audio: stop, %lu appended, %lu released, %lu underruns, %lu errors, peak %d\n", st.appended, st.released, st.underruns, st.errors, peak);
    audoutStopAudioOut();
    audoutExit();
    up = 0;
}

// The mixing thread sleeps nearly all the time and has to run the moment it wakes. At 59, the priority of guest threads, it
// only gets a turn when the 10 ms rotation comes round to it, again after every IPC: three busy threads starve it.
// 0x2B is one above the main thread, which never gives its core up to an equal.
static void au_priority(void) {
    Result rc = svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2B);
    if (R_FAILED(rc)) lx_logf("audio: svcSetThreadPriority %#x\n", rc);
}

static void au_stats(void *out) { memcpy(out, &st, sizeof st); }

void *lx_audio_symbol(const char *name) {
    static const struct { const char *name; void *fn; } table[] = {
        { "lxau_open", au_open }, { "lxau_start", au_start }, { "lxau_write", au_write }, { "lxau_stop", au_stop }, { "lxau_stats", au_stats }, { "lxau_priority", au_priority },
    };
    for (size_t i = 0; i < sizeof table / sizeof *table; i++)
        if (!strcmp(table[i].name, name)) return table[i].fn;
    return NULL;
}
