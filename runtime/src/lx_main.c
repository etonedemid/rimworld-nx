// Start and system call dispatch. main() does what execve does: maps the program and its dynamic loader, puts arguments,
// environment and auxv on a new stack and jumps to the loader.
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <malloc.h>
#include <sys/iosupport.h>
#include <elf.h>
#include <sys/stat.h>
#include <unistd.h>
#include "lx.h"

FILE *lx_log;
static int lx_log_sync;   // args.txt: @logsync writes every line to the card at once
uintptr_t lx_main_stack_lo, lx_main_stack_hi;
static Mutex log_lock;

// Lines collect in memory and go to the file in one open/append/close (the debug service can read it while we run: an
// open file is locked). The watchdog flushes every 100 ms and before it traps, the fatal paths flush; a hard crash
// loses at most the last 100 ms. Opening the file per line cost ~6 ms a line, a third of startup with chatty mods.
static char log_buf[64 << 10];
static size_t log_len;
static void log_flush_locked(void) {
    if (!log_len) return;
    FILE *f = fopen(LX_ROOT "/lx.log", "ab");
    if (f) { fwrite(log_buf, 1, log_len, f); fclose(f); }
    log_len = 0;
}
// never block for long: a thread that dies or overflows its stack while logging would otherwise freeze every logger,
// the watchdog and its hang detector included (seen with Minecraft's server thread)
static int log_lock_try(void) {
    for (int i = 0; i < 200; i++) { if (mutexTryLock(&log_lock)) return 1; svcSleepThread(1000000); }
    return 0;
}
void lx_log_flush(void) {
    if (!lx_log || !log_lock_try()) return;
    log_flush_locked();
    mutexUnlock(&log_lock);
}
void lx_log_write(const void *buf, size_t n) {
    if (!lx_log || !log_lock_try()) return;
    if (log_len + n > sizeof log_buf) log_flush_locked();
    if (n > sizeof log_buf) { FILE *f = fopen(LX_ROOT "/lx.log", "ab"); if (f) { fwrite(buf, 1, n, f); fclose(f); } }
    else { memcpy(log_buf + log_len, buf, n); log_len += n; }
    mutexUnlock(&log_lock);
}

void lx_logf(const char *fmt, ...) {
    if (!lx_log) return;
    char line[1024];
    va_list ap; va_start(ap, fmt);
    int k = snprintf(line, sizeof line, "[%8.3f] ", armTicksToNs(armGetSystemTick()) / 1e9);
    vsnprintf(line + k, sizeof line - k, fmt, ap);
    va_end(ap);
    lx_log_write(line, strlen(line));
    if (lx_log_sync) lx_log_flush();
}

static int lx_started;   // the guest runs
_Noreturn void lx_fatal(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    char line[1024];
    vsnprintf(line, sizeof line, fmt, ap);
    lx_log_write("FATAL: ", 7); lx_log_write(line, strlen(line));
    va_end(ap);
    lx_log_flush();
    if (lx_started) svcExitProcess();   // as in lx_exit_process
    ErrorApplicationConfig e;
    errorApplicationCreate(&e, line, NULL);
    errorApplicationShow(&e);
    exit(1);
}

extern char __start__[];
// newlib's abort() (Mesa asserts, libstdc++) quits silently; log who called it, then trap for a crash report with a stack
_Noreturn void abort(void) {
    lx_logf("abort() from app+%#lx\n", (uintptr_t)__builtin_return_address(0) - (uintptr_t)__start__);
    lx_log_flush();
    __builtin_trap();
}

// Linked with --wrap=fatalThrow,--wrap=diagAbortWithResult: Mesa's Switch winsys calls these when the display queue
// fails, which takes the whole console down until a reboot. Log the result and caller, then crash just this app so
// Atmosphere writes a report with every thread's stack.
static _Noreturn void app_fatal(const char *what, Result rc, void *caller) {
    lx_logf("%s(%#x = %u-%04u) from app+%#lx\n", what, rc, 2000 + R_MODULE(rc), R_DESCRIPTION(rc), (uintptr_t)caller - (uintptr_t)__start__);
    lx_log_flush();
    svcBreak(BreakReason_Panic, 0, 0);
    for (;;) svcSleepThread(1000000000ll);
}
void __wrap_fatalThrow(Result rc) { app_fatal("fatalThrow", rc, __builtin_return_address(0)); }
void __wrap_diagAbortWithResult(Result rc) { app_fatal("diagAbortWithResult", rc, __builtin_return_address(0)); }

static void at_exit(void) { lx_logf("atexit: process exiting\n"); lx_log_flush(); }

_Noreturn void lx_exit_process(int code) {
    lx_logf("exit(%d)\n", code);
    lx_log_flush();
    // not exit(): that goes back into the loader, which takes our memory away while the guest's other threads still run in it
    svcExitProcess();
}

int lx_sys_trace, lx_emulator;   // args.txt: @trace logs every system call but futex, yield and clock
const char *lx_exe = "/app";
long lx_sys_signal(long n, long a, long b, long c, long d, int *handled);
long __lx_syscall(long n, long a, long b, long c, long d, long e, long f) {
    int handled;
    if (n == LX_HOST_SYMBOL) return lx_host_symbol ? (long)lx_host_symbol((const char *)a) : 0;
    long r = lx_sys_fs(n, a, b, c, d, e, f, &handled);
    if (!handled) r = lx_sys_mem(n, a, b, c, d, e, f, &handled);
    if (!handled) r = lx_sys_thread(n, a, b, c, d, e, f, &handled);
    if (!handled) r = lx_sys_signal(n, a, b, c, d, &handled);
    if (!handled) { lx_logf("unimplemented system call %ld (%lx, %lx, %lx)\n", n, a, b, c); r = -LX_ENOSYS; }
    if (lx_sys_trace && n != LX_futex && n != LX_sched_yield && n != LX_clock_gettime)
        lx_logf("sys %ld(%lx, %lx, %lx, %lx) = %ld%s%s\n", n, a, b, c, d, r, n == LX_openat || n == LX_newfstatat ? " " : "", n == LX_openat || n == LX_newfstatat ? (const char *)b : "");
    return r;
}
void lx_svc_dispatch(LxFrame *f) {   // from lx_svc.S
    long n = f->x[8];
    if (n == LX_rt_sigreturn) lx_sigreturn(f);
    else f->x[0] = n == LX_clone ? lx_clone(f) : __lx_syscall(n, f->x[0], f->x[1], f->x[2], f->x[3], f->x[4], f->x[5]);
    lx_signals(f);
}

// what the Horizon side prints (Mesa) goes to the log too
static ssize_t out_write(struct _reent *r, void *fd, const char *p, size_t n) { (void)r; (void)fd; lx_log_write(p, n); return n; }
static const devoptab_t out_dev = { .name = "log", .write_r = out_write };

void lx_fs_init(void);
void lx_fs_own(const char *dir);
void lx_tarfs_init(void);
void lx_thread_init_main(void);
static uint8_t at_random[16];

// Debug aid for hangs: creating <root>/crashnow makes us crash on purpose, so Atmosphère writes a report with
// every thread's backtrace.
volatile u64 lx_last_swap;   // hang detector: no frame for a minute once frames started -> crash report with every stack
volatile u64 lx_gl_last_tick;   // set by the GL tracer (gl/lx_glfw.c)
volatile int lx_gl_armed;
// The watchdog takes no locks (no malloc, no log, no newlib FILE): a thread stuck holding newlib's heap lock froze
// it once, hang detector included. It breaks first; the statistics line lives in its own thread (statlog).
static void watchdog(void *arg) {
    (void)arg;
    u64 prev = armGetSystemTick();
    for (int n = 0;; n++) {
        svcSleepThread(100000000ll);
        lx_log_flush();
        // The system tick keeps running while the console sleeps (or we sit suspended behind the HOME menu), and all
        // our threads stop. Back from that, the time since the last frame says nothing: start counting again.
        u64 now = armGetSystemTick();
        if ((s64)(now - prev) > (s64)armNsToTicks(2000000000ull)) {
            if (lx_last_swap) lx_last_swap = now;
            lx_gl_last_tick = now;
        }
        prev = now;
        if (lx_gl_armed && (s64)(armGetSystemTick() - lx_gl_last_tick) > (s64)armNsToTicks(400000000ull))
            svcBreak(BreakReason_Panic, 0, 0);   // debug trap armed by the GL tracer
        if (lx_last_swap && (s64)(armGetSystemTick() - lx_last_swap) > (s64)armNsToTicks(180000000000ull))
            svcBreak(BreakReason_Panic, 0, 0);   // no frame for 3 min: crash report with every thread's stack (loading mods on a slow SD card can take over 30 s without one)
        struct stat st;
        if (n % 20 == 0 && stat(LX_ROOT "/crashnow", &st) == 0) { unlink(LX_ROOT "/crashnow"); svcBreak(BreakReason_Panic, 0, 0); }
    }
}

volatile unsigned long lx_frames, lx_frame_max_us;   // eglSwapBuffers calls and the longest frame, for the stats line
static void statlog(void *arg) {
    (void)arg;
    unsigned long last_frames = 0;
    for (;;) {
        svcSleepThread(2000000000ll);
        unsigned long fr = lx_frames;
        if (fr) lx_logf("fps %.1f, longest frame %lu ms\n", (fr - last_frames) / 2.0, lx_frame_max_us / 1000);
        lx_frame_max_us = 0;
        last_frames = fr;
        struct mallinfo mi = mallinfo();
        char m[200]; lx_mem_stats(m, sizeof m);
        lx_logf("memory: %s; Horizon side %lu MiB\n", m, (unsigned long)mi.uordblks >> 20);
    }
}

// rename.txt: "NAME THERE<TAB>REAL NAME" a line, both from the root of the card. For files that came over a connection which cannot
// send every name (tools/mtp-sync.py), and for files that have to move. The list goes away when all of it is done.
static void rename_files(void) {
    FILE *f = fopen(LX_ROOT "/rename.txt", "r");
    if (!f) return;
    static char line[2048], from[2060], real[2060], to[2060];
    int done = 0, left = 0;
    struct stat st;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = 0;
        snprintf(from, sizeof from, "sdmc:/%s", line); snprintf(real, sizeof real, "/%s", tab + 1); lx_card_path("sdmc:", real, to, sizeof to, 0);
        int there = !stat(from, &st), e = errno;
        Result r = fsdevGetLastResult();
        if (!stat(to, &st)) {
            if (!there) continue;   // done at an earlier start
            char *end = strrchr(line, '.');
            if (!end || strcmp(end, ".new")) { there = 0; e = EEXIST; r = 0; }   // that may be what the player saved since. Only NAME.new replaces NAME
        }
        if (there && !lx_card_rename(from, to)) { if (done++ < 10) lx_logf("rename.txt: %s is %s now\n", line, to); continue; }
        if (there) { e = errno; r = fsdevGetLastResult(); }
        if (left++ < 10) lx_logf("rename.txt: %s keeps its name: %s, result %#x\n", line, strerror(e), r);
    }
    fclose(f);
    lx_logf("rename.txt: %d files have their names, %d do not\n", done, left);
    if (!left) unlink(LX_ROOT "/rename.txt");
}

static char *args[256];
static const char *envs[128] = { "HOME=/home", "PATH=/bin", "LANG=C.UTF-8", "USER=switch", "TZ=UTC", "TMPDIR=/tmp", "GLIBC_TUNABLES=glibc.malloc.arena_max=1" };
static int nargs;
static size_t host = LX_HOST_HEAP;
static const char *dir;
static void set_env(const char *s) {   // NAME=value
    int i = 0;
    while (envs[i] && strncmp(envs[i], s, strcspn(s, "=") + 1)) i++;
    if (i < 126) envs[i] = s;
}
// One argument a line, the program first. Lines that start with @ are settings, # is a comment. The file on the card comes after the
// one the program brings along: it adds arguments and changes settings, or replaces all arguments if its first one is a path.
static void read_args(const char *path) {
    static char line[1024];
    FILE *f = fopen(path, "r");
    for (int first = 1; f && nargs < 255 && fgets(line, sizeof line, f);) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "@cwd=", 5)) dir = strdup(line + 5);
        else if (!strncmp(line, "@env=", 5)) set_env(strdup(line + 5));
        else if (!strncmp(line, "@hostheap=", 10)) host = strtoul(line + 10, NULL, 0) << 20;
        else if (!strcmp(line, "@emulator")) lx_emulator = 1;
        else if (!strcmp(line, "@nogpu")) lx_emulator = 2;   // src/vk/ryujinx.c
        else if (!strcmp(line, "@logsync")) lx_log_sync = 1;
        else if (!strncmp(line, "@lazyfiles=", 11)) lx_lazy_files = atoi(line + 11);
        else if (!strcmp(line, "@trace")) lx_sys_trace = 1;
        else if (!strcmp(line, "@memtrace")) { extern int lx_mem_trace; lx_mem_trace = 1; }
        else if (*line && *line != '#') { if (first && *line == '/') nargs = 0; first = 0; args[nargs++] = strdup(line); }
    }
    if (f) fclose(f);
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    lx_fs_init();
    appletSetAutoSleepDisabled(true);   // long installs / play sessions without input must not suspend us
    appletSetMediaPlaybackState(true);
    unlink(LX_ROOT "/lx-before.log"); rename(LX_ROOT "/lx.log", LX_ROOT "/lx-before.log");
    lx_log = fopen(LX_ROOT "/lx.log", "w");   // lx_log stays as the "logging on" marker
    if (lx_log) fclose(lx_log);
    s64 sd_free = 0, sd_total = 0;
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    if (sd) { fsFsGetFreeSpace(sd, "/", &sd_free); fsFsGetTotalSpace(sd, "/", &sd_total); }
    freopen(LX_ROOT "/h.log", "w", stderr);   // Horizon-side stderr (Mesa)
    setvbuf(stderr, NULL, _IONBF, 0);
    atexit(at_exit);
    lx_logf("lxnx start, SD %lld of %lld MiB free\n", (long long)(sd_free >> 20), (long long)(sd_total >> 20));

    mkdir(LX_ROOT "/tmp", 0777); mkdir(LX_ROOT "/home", 0777);
    devoptab_list[STD_OUT] = devoptab_list[STD_ERR] = &out_dev;
    setvbuf(stdout, NULL, _IOLBF, 1024); setvbuf(stderr, NULL, _IOLBF, 1024);
    rename_files();
    lx_tarfs_init();
    if (R_SUCCEEDED(romfsInit())) lx_fs_own("");
    if (lx_app_init) lx_app_init();

    read_args("romfs:/nx/args.txt");
    read_args(LX_ROOT "/args.txt");
    if (!nargs) lx_fatal("args.txt names no program\n");
    for (int k = 0; lx_app_env && lx_app_env[k]; k++) set_env(lx_app_env[k]);
    int h;
    if (dir) lx_sys_fs(LX_chdir, (long)dir, 0, 0, 0, 0, 0, &h);
    lx_exe = args[0];

    extern char *fake_heap_start, *fake_heap_end;
    size_t heap = fake_heap_end - fake_heap_start;
    lx_logf("heap %lu MiB, %lu MiB of it for the Horizon side\n", heap >> 20, host >> 20);
    if (heap < host + (64ul << 20))
        lx_fatal("This program needs all of the console's memory, and it was started as an applet.\n\n"
                 "Hold R while you open any installed game: that opens hbmenu with all of the memory. Then start this program from there.\n");
    lx_mem_init((heap - host) & ~((2ul << 20) - 1));
    if (threadTlsAlloc(NULL) != 0) lx_fatal("libnx's first TLS slot is taken\n");
    threadTlsSet(0, (void *)(((uintptr_t)__builtin_frame_address(0) - 0x2000) & ~15ul));   // this thread's kernel stack
    lx_thread_init_main();

    long stack = __lx_syscall(LX_mmap, 0, LX_MAIN_STACK, 3, LX_MAP_PRIVATE | LX_MAP_ANONYMOUS, -1, 0);
    if (stack < 0) lx_fatal("no memory for the main stack\n");
    lx_main_stack_lo = stack; lx_main_stack_hi = stack + LX_MAIN_STACK;
    static long img[8][2];
    uintptr_t start = lx_elf_load(args[0], img);
    if (!start) lx_fatal("%s cannot be started\n", args[0]);
    randomGet(at_random, sizeof at_random);

    // what execve leaves on the stack: argc, argv, envp, auxv
    long *block = (long *)(lx_main_stack_hi - 8192);
    int i = 0;
    block[i++] = nargs;
    for (int k = 0; k < nargs; k++) block[i++] = (long)args[k];
    block[i++] = 0;
    for (int k = 0; envs[k]; k++) block[i++] = (long)envs[k];
    block[i++] = 0;
    for (int k = 0; img[k][0]; k++) { block[i++] = img[k][0]; block[i++] = img[k][1]; }
    const long aux[][2] = {
        { AT_PAGESZ, 4096 }, { AT_HWCAP, 0xff },  // fp asimd evtstrm aes pmull sha1 sha2 crc32 (Cortex-A57)
        { AT_CLKTCK, 100 }, { AT_UID, 1000 }, { AT_EUID, 1000 }, { AT_GID, 1000 }, { AT_EGID, 1000 }, { AT_SECURE, 0 },
        { AT_RANDOM, (long)at_random }, { AT_EXECFN, (long)args[0] }, { AT_PLATFORM, (long)"aarch64" }, { AT_NULL, 0 },
    };
    memcpy(block + i, aux, sizeof aux);

    static Thread wd, sl;
    if (R_SUCCEEDED(threadCreate(&wd, watchdog, NULL, NULL, 0x4000, 0x2C, -2))) threadStart(&wd);
    if (R_SUCCEEDED(threadCreate(&sl, statlog, NULL, NULL, 0x4000, 0x2C, -2))) threadStart(&sl);
    void lx_prof_start(void); lx_prof_start();
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3B);
    lx_logf("start: %s\n", args[0]);
    lx_started = 1;
    lx_enter_guest(start, (uintptr_t)block);
}
