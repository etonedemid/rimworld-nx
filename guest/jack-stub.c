// libjack.so.0 for the guest: only what miniaudio's JACK backend (inside libwaylithaudio.so) looks up. miniaudio tries
// PulseAudio and ALSA first, finds no library for them, and takes this one. There is one stereo output; a thread of our own
// asks miniaudio for FRAMES frames and hands them to audout in runtime/src/lx_audio.c, found with system call 0x4c58.
// Under qemu-user that call does not exist: jack_client_open fails and miniaudio stays on its null output, as before.
// build: aarch64-linux-gnu-gcc -O2 -Wall -shared -fPIC -Wl,-soname,libjack.so.0 -o libjack.so.0 jack-stub.c -lpthread
#define _GNU_SOURCE
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define FRAMES 1024   // the same as in lx_audio.c
#define RATE 48000
enum { PortIsInput = 1, PortIsPhysical = 4 };

typedef struct { uint64_t appended, released, underruns, errors; } Stats;
static int (*au_open)(void), (*au_start)(void), (*au_write)(const int16_t *);
static void (*au_stop)(void), (*au_stats)(Stats *), (*au_priority)(void);

typedef struct { float buf[FRAMES]; } Port;
typedef struct {
    int (*process)(uint32_t, void *);
    void *arg;
    Port port[2];
    int nports, running;
    atomic_int stop;
    pthread_t thread;
} Client;

static void *host(const char *name) {
    long r = syscall(0x4c58, name);
    return r == -1 || !r ? NULL : (void *)r;
}

static void pause_ms(int ms) {
    struct timespec t = { 0, ms * 1000000 };
    nanosleep(&t, NULL);
}

static void *run(void *p) {
    Client *c = p;
    int16_t out[FRAMES * 2];
    pthread_setname_np(pthread_self(), "audout");
    au_priority();
    while (!c->stop) {
        for (int i = 0; i < c->nports; i++) __builtin_memset(c->port[i].buf, 0, sizeof c->port[i].buf);
        c->process(FRAMES, c->arg);
        for (int i = 0; i < FRAMES * 2; i++) {
            float v = c->port[i & 1].buf[i >> 1];
            out[i] = v >= 1.f ? 32767 : v <= -1.f ? -32768 : v == v ? (int16_t)(v * 32767.f) : 0;
        }
        int r;
        while (!(r = au_write(out)) && !c->stop) pause_ms(5);
        if (r < 0) pause_ms(1000 * FRAMES / RATE);   // refused: drop them, at the normal speed
    }
    return NULL;
}

int jack_client_name_size(void) { return 64; }

void *jack_client_open(const char *name, int options, int *status, ...) {
    (void)name; (void)options;
    au_open = host("lxau_open"); au_start = host("lxau_start"); au_write = host("lxau_write");
    au_stop = host("lxau_stop"); au_stats = host("lxau_stats"); au_priority = host("lxau_priority");
    if (status) *status = 0;
    if (!au_open || !au_start || !au_write || !au_stop || !au_stats || !au_priority || au_open()) {
        if (status) *status = 1;   // JackFailure
        return NULL;
    }
    return calloc(1, sizeof(Client));
}

int jack_deactivate(Client *c) {
    if (!c->running) return 0;
    c->stop = 1;
    pthread_join(c->thread, NULL);
    c->running = 0;
    au_stop();
    return 0;
}

int jack_client_close(Client *c) {
    jack_deactivate(c);
    free(c);
    return 0;
}

int jack_activate(Client *c) {
    if (c->running) return 0;
    if (!c->process || au_start()) return 1;
    c->stop = 0;
    if (pthread_create(&c->thread, NULL, run, c)) { au_stop(); return 1; }
    c->running = 1;
    return 0;
}

int jack_set_process_callback(Client *c, int (*process)(uint32_t, void *), void *arg) {
    c->process = process; c->arg = arg;
    return 0;
}
int jack_set_buffer_size_callback(Client *c, void *fn, void *arg) { (void)c; (void)fn; (void)arg; return 0; }   // it never changes
void jack_on_shutdown(Client *c, void *fn, void *arg) { (void)c; (void)fn; (void)arg; }
uint32_t jack_get_sample_rate(Client *c) { (void)c; return RATE; }
uint32_t jack_get_buffer_size(Client *c) { (void)c; return FRAMES; }

// the two "physical" playback ports, and nothing to record from
const char **jack_get_ports(Client *c, const char *pattern, const char *type, unsigned long flags) {
    (void)c; (void)pattern; (void)type;
    if ((flags & (PortIsInput | PortIsPhysical)) != (PortIsInput | PortIsPhysical)) return NULL;
    const char **p = calloc(3, sizeof *p);
    if (p) p[0] = "system:playback_1", p[1] = "system:playback_2";
    return p;
}
void *jack_port_register(Client *c, const char *name, const char *type, unsigned long flags, unsigned long size) {
    (void)name; (void)type; (void)flags; (void)size;
    return c->nports < 2 ? &c->port[c->nports++] : NULL;
}
const char *jack_port_name(const Port *p) { (void)p; return "lx:playback"; }
void *jack_port_get_buffer(Port *p, uint32_t frames) { (void)frames; return p->buf; }
int jack_connect(Client *c, const char *from, const char *to) { (void)c; (void)from; (void)to; return 0; }
void jack_free(void *p) { free(p); }

// not JACK: for the test program
void lx_jack_stats(Stats *out) { if (au_stats) au_stats(out); else *out = (Stats){ 0 }; }
