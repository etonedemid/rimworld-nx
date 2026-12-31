// Threads, futexes, time and process info.
// A Linux clone() becomes a libnx thread that goes on from a copy of its parent's registers, with its own stack and thread
// pointer. The libnx stack is the thread's kernel stack: system calls run on it. tpidr_el0 is the guest's (this code is built
// -mtp=soft and never touches it). Guest threads have priority 59, the only one that Horizon slices time for.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <time.h>
#include "lx.h"
#include "lx_thread.h"

static __thread LxThread *cur;
static LxThread main_thread = { .tid = 1, .is_main = 1 };
static LxThread *all = &main_thread, *dead;
static int next_tid = 2, next_core;
static Mutex thr_lock;

// ---- sampling profiler (sdmc:/<app>/profile exists): pauses every thread ~200 times a second, reads its PC
// (svcSetThreadActivity + svcGetThreadContext3 work on one's own threads), and every 10 s writes the hottest PCs as
// offsets into the binary to prof.txt - symbolize with addr2line -f on the .elf.
#define PROF_MAX_THREADS 128
#define PROF_SLOTS (1 << 16)
static Handle prof_threads[PROF_MAX_THREADS];
static int prof_tid[PROF_MAX_THREADS];
static Mutex prof_lock;
static void prof_add(Handle h, int tid) {
    mutexLock(&prof_lock);
    for (int i = 0; i < PROF_MAX_THREADS; i++) if (!prof_threads[i]) { prof_threads[i] = h; prof_tid[i] = tid; break; }
    mutexUnlock(&prof_lock);
}
static void prof_remove(Handle h) {
    mutexLock(&prof_lock);
    for (int i = 0; i < PROF_MAX_THREADS; i++) if (prof_threads[i] == h) prof_threads[i] = 0;
    mutexUnlock(&prof_lock);
}
// one entry per distinct (thread, call stack): pc plus up to PROF_DEPTH-1 return addresses from the frame chain
#define PROF_DEPTH 8
typedef struct { uint64_t a[PROF_DEPTH]; uint32_t tid, n; } ProfEnt;
static ProfEnt prof_tab[PROF_SLOTS];
static unsigned long prof_samples, prof_idle;
static void prof_hit(const uint64_t *a, int tid) {
    uint64_t h = tid;
    for (int k = 0; k < PROF_DEPTH; k++) h = (h ^ a[k]) * 1099511628211ull;
    for (uint32_t i = h & (PROF_SLOTS - 1), probes = 0; probes < 64; i = (i + 1) & (PROF_SLOTS - 1), probes++) {
        ProfEnt *e = &prof_tab[i];
        if (e->n && (e->tid != (uint32_t)tid || memcmp(e->a, a, sizeof e->a))) continue;
        if (!e->n) { memcpy(e->a, a, sizeof e->a); e->tid = tid; }
        e->n++;
        return;
    }
}
static int prof_cmp(const void *a, const void *b) { return (int)(*(ProfEnt *const *)b)->n - (int)(*(ProfEnt *const *)a)->n; }
void lx_prof_start(void);
static void prof_dump(void) {
    static ProfEnt *top[PROF_SLOTS];
    int n = 0;
    for (int i = 0; i < PROF_SLOTS; i++) if (prof_tab[i].n) top[n++] = &prof_tab[i];
    qsort(top, n, sizeof top[0], prof_cmp);
    FILE *f = fopen(LX_ROOT "/prof.txt", "w");
    if (!f) return;
    // the anchor gives the load address: base = anchor - (link address of lx_prof_start)
    fprintf(f, "# %lu samples, %lu waiting in svc; anchor lx_prof_start=%p; count tid pc callers...\n",
            prof_samples, prof_idle, (void *)lx_prof_start);
    for (int i = 0; i < n && i < 600; i++) {
        fprintf(f, "%u %u", top[i]->n, top[i]->tid);
        for (int k = 0; k < PROF_DEPTH && top[i]->a[k]; k++) fprintf(f, " %lx", (unsigned long)top[i]->a[k]);
        fputc('\n', f);
    }
    fclose(f);
}
static int readable(uint64_t p) {   // a frame record the paused thread's fp points at: mapped, readable, 16 bytes
    if (p & 7 || p < 0x8000000 || p >= 0x8000000000ull) return 0;
    MemoryInfo mi; u32 pi;
    if (R_FAILED(svcQueryMemory(&mi, &pi, p))) return 0;
    return mi.type != MemType_Unmapped && (mi.perm & Perm_R) && p + 16 <= mi.addr + mi.size;
}
static void profiler(void *arg) {
    (void)arg;
    u64 last = armGetSystemTick();
    for (;;) {
        svcSleepThread(5000000);
        mutexLock(&prof_lock);
        for (int i = 0; i < PROF_MAX_THREADS; i++) {
            Handle h = prof_threads[i];
            if (!h || R_FAILED(svcSetThreadActivity(h, ThreadActivity_Paused))) continue;
            ThreadContext ctx;
            Result rc = svcGetThreadContext3(&ctx, h);
            uint64_t a[PROF_DEPTH] = { 0 };
            if (R_SUCCEEDED(rc)) {
                a[0] = ctx.pc.x; a[1] = ctx.lr;
                uint64_t fp = ctx.fp;   // walk the frame chain while the thread is still paused
                for (int k = 2; k < PROF_DEPTH && readable(fp); k++) { a[k] = ((uint64_t *)fp)[1]; fp = ((uint64_t *)fp)[0]; }
            }
            svcSetThreadActivity(h, ThreadActivity_Runnable);
            if (R_FAILED(rc)) continue;
            prof_samples++;
            uint32_t at = *(volatile uint32_t *)ctx.pc.x, before = *(volatile uint32_t *)(ctx.pc.x - 4);
            if ((at & 0xffe0001f) == 0xd4000001 || (before & 0xffe0001f) == 0xd4000001) prof_idle++;
            prof_hit(a, prof_tid[i]);
        }
        mutexUnlock(&prof_lock);
        if (armTicksToNs(armGetSystemTick() - last) > 10000000000ull) { prof_dump(); last = armGetSystemTick(); }
    }
}
void lx_prof_start(void) {
    FILE *f = fopen(LX_ROOT "/profile", "r");
    if (!f) return;
    fclose(f);
    prof_add(envGetMainThreadHandle(), 1);
    static Thread t;
    if (R_SUCCEEDED(threadCreate(&t, profiler, NULL, NULL, 0x8000, 0x2B, -2))) { threadStart(&t); lx_logf("profiler on\n"); }
}

static void reap(void) {
    while (dead) {
        LxThread *t = dead; dead = t->next;
        threadWaitForExit(&t->nx);
        threadClose(&t->nx);
        free(t);
    }
}

static _Noreturn void thread_exit(int code) {
    LxThread *t = cur;
    if (t->is_main) {   // the process lives on until the last thread ends or somebody calls exit_group
        lx_logf("the main thread ended\n");
        if (t->ctid) { __atomic_store_n(t->ctid, 0, __ATOMIC_SEQ_CST); svcSignalToAddress(t->ctid, SignalType_Signal, 0, -1); }
        for (;;) svcSleepThread(1000000000ll);
    }
    prof_remove(t->nx.handle);
    mutexLock(&thr_lock);
    for (LxThread **p = &all; *p; p = &(*p)->next) if (*p == t) { *p = t->next; break; }
    t->next = dead; dead = t;   // freed by a later clone(): we are still on its stack
    mutexUnlock(&thr_lock);
    if (t->ctid) {
        __atomic_store_n(t->ctid, 0, __ATOMIC_SEQ_CST);
        svcSignalToAddress(t->ctid, SignalType_Signal, 0, -1);
    }
    (void)code;
    threadExit();
}

static void entry(void *p) {
    LxThread *t = cur = p;
    threadTlsSet(0, (void *)(((uintptr_t)__builtin_frame_address(0) - 512) & ~15ul));
    __asm__ volatile("msr tpidr_el0, %0" :: "r"(t->tls));
    lx_resume(&t->start);
}

long lx_clone(LxFrame *f) {
    long flags = f->x[0];
    if (!(flags & LX_CLONE_THREAD)) return -LX_ENOSYS;   // no processes: fork and posix_spawn fail cleanly
    LxThread *t = calloc(1, sizeof *t);
    if (!t) return -LX_ENOMEM;
    mutexLock(&thr_lock);
    reap();
    t->tid = next_tid++;
    int core = next_core++ % 3;
    mutexUnlock(&thr_lock);
    t->start = *f;
    t->start.x[0] = 0; t->start.sp = f->x[1];
    ((uint64_t *)t->start.sp)[-2] = f->x[16]; ((uint64_t *)t->start.sp)[-1] = f->x[30];   // the stub pops them
    if (flags & LX_CLONE_SETTLS) t->tls = (void *)f->x[3];
    if (flags & LX_CLONE_CHILD_CLEARTID) t->ctid = (int *)f->x[4];
    t->mask = lx_self()->mask;
    if (flags & LX_CLONE_PARENT_SETTID) *(int *)f->x[2] = t->tid;
    int tid = t->tid;
    Result rc = threadCreate(&t->nx, entry, t, NULL, 0x10000, 0x3B, core);
    if (R_FAILED(rc)) { lx_logf("clone: threadCreate %#x\n", rc); free(t); return -LX_EAGAIN; }
    svcSetThreadCoreMask(t->nx.handle, core, 0x7);   // any of the three application cores
    prof_add(t->nx.handle, tid);
    mutexLock(&thr_lock); t->next = all; all = t; mutexUnlock(&thr_lock);
    rc = threadStart(&t->nx);
    if (R_FAILED(rc)) lx_fatal("clone: threadStart %#x\n", rc);
    return tid;
}

void lx_thread_init_main(void) { cur = &main_thread; main_thread.nx.handle = envGetMainThreadHandle(); }
LxThread *lx_self(void) {
    if (!cur) {   // a Horizon-side thread calling into guest code
        cur = calloc(1, sizeof *cur);
        mutexLock(&thr_lock); cur->tid = next_tid++; mutexUnlock(&thr_lock);
    }
    return cur;
}
LxThread *lx_thread_get(int tid) {
    mutexLock(&thr_lock);
    for (LxThread *t = all; t; t = t->next) if (t->tid == tid) return t;
    mutexUnlock(&thr_lock);
    return NULL;
}
void lx_thread_put(void) { mutexUnlock(&thr_lock); }
int lx_thread_each(int (*f)(LxThread *)) {
    int any = 0;
    mutexLock(&thr_lock);
    for (LxThread *t = all; t; t = t->next) any |= f(t);
    mutexUnlock(&thr_lock);
    return any;
}

// membarrier: a helper on every application core runs once, so every core has done a full barrier
static Thread mb_thread[3];
static Mutex mb_lock;
static uint32_t mb_go, mb_done;
static void mb_helper(void *arg) {
    (void)arg;
    for (uint32_t seen = 0;;) {
        while (__atomic_load_n(&mb_go, __ATOMIC_SEQ_CST) == seen) svcWaitForAddress(&mb_go, ArbitrationType_WaitIfEqual, seen, -1);
        seen++;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (__atomic_add_fetch(&mb_done, 1, __ATOMIC_SEQ_CST) == 3) svcSignalToAddress(&mb_done, SignalType_Signal, 0, 1);
    }
}
static long membarrier(int cmd) {
    if (cmd == 0) return 1 | 8 | 16;   // GLOBAL, PRIVATE_EXPEDITED and its registration
    mutexLock(&mb_lock);
    if (!mb_thread[0].handle) for (int i = 0; i < 3; i++) if (R_FAILED(threadCreate(&mb_thread[i], mb_helper, NULL, NULL, 0x2000, 0x20, i)) || R_FAILED(threadStart(&mb_thread[i]))) lx_fatal("membarrier: no helper thread\n");
    if (cmd != 16) {
        __atomic_store_n(&mb_done, 0, __ATOMIC_SEQ_CST);
        __atomic_add_fetch(&mb_go, 1, __ATOMIC_SEQ_CST);
        svcSignalToAddress(&mb_go, SignalType_Signal, 0, -1);
        for (uint32_t n; (n = __atomic_load_n(&mb_done, __ATOMIC_SEQ_CST)) < 3;) svcWaitForAddress(&mb_done, ArbitrationType_WaitIfEqual, n, 1000000);
    }
    mutexUnlock(&mb_lock);
    return 0;
}

// --- time ---
static int64_t mono_ns(void) { return armTicksToNs(armGetSystemTick()); }
static int64_t real_ns(void) {
    static int64_t offset;  // wall clock at boot of this process, refined once
    if (!offset) offset = (int64_t)time(NULL) * 1000000000ll - mono_ns();
    return offset + mono_ns();
}
static int64_t ts_ns(const struct lx_timespec *t) { return t->tv_sec * 1000000000ll + t->tv_nsec; }
static void ns_ts(int64_t ns, struct lx_timespec *t) { t->tv_sec = ns / 1000000000ll; t->tv_nsec = ns % 1000000000ll; }

static int64_t thread_cpu_ns(void) {
    u64 ticks = 0;
    svcGetInfo(&ticks, InfoType_ThreadTickCount, CUR_THREAD_HANDLE, (u64)-1);
    return armTicksToNs(ticks);
}

static long futex(int *uaddr, int op, int val, const struct lx_timespec *timeout, int *uaddr2, int val3) {
    switch (op & LX_FUTEX_CMD_MASK) {
    case LX_FUTEX_WAIT:
    case LX_FUTEX_WAIT_BITSET: {
        s64 ns = -1;
        if (timeout) {
            ns = ts_ns(timeout);
            if ((op & LX_FUTEX_CMD_MASK) == LX_FUTEX_WAIT_BITSET)  // absolute
                ns -= (op & 256) ? real_ns() : mono_ns();
            if (ns < 0) ns = 0;
        }
        Result rc = svcWaitForAddress(uaddr, ArbitrationType_WaitIfEqual, val, ns);
        if (R_SUCCEEDED(rc)) return 0;
        if (rc == 0xEA01) return -LX_ETIMEDOUT;
        if (rc == 0xFA01) return -LX_EAGAIN;   // value changed before we slept
        return -LX_EINTR;
    }
    case LX_FUTEX_WAKE:
    case LX_FUTEX_WAKE_BITSET:
        svcSignalToAddress(uaddr, SignalType_Signal, 0, val);
        return val;
    case LX_FUTEX_CMP_REQUEUE:
        if (__atomic_load_n(uaddr, __ATOMIC_SEQ_CST) != val3) return -LX_EAGAIN;
        // fallthrough
    case LX_FUTEX_REQUEUE:
        // ponytail: wake everyone instead of requeueing; waiters re-check their condition (spurious wakeups are legal)
        svcSignalToAddress(uaddr, SignalType_Signal, 0, -1);
        svcSignalToAddress(uaddr2, SignalType_Signal, 0, -1);
        return val;
    }
    return -LX_ENOSYS;
}

long lx_sys_thread(long n, long a, long b, long c, long d, long e, long f, int *handled) {
    (void)f;
    *handled = 1;
    switch (n) {
    case LX_futex: return futex((int *)a, b, c, (const struct lx_timespec *)d, (int *)e, (int)f);
    case LX_exit: thread_exit(a);
    case LX_exit_group: lx_exit_process(a);
    case LX_gettid: return lx_self()->tid;
    case LX_getpid: return 1;
    case LX_getppid: return 0;
    case LX_set_tid_address: lx_self()->ctid = (int *)a; return lx_self()->tid;
    case LX_getuid: case LX_geteuid: case LX_getgid: case LX_getegid: return 0;
    case LX_set_robust_list: case LX_prctl: case LX_sched_setaffinity: return 0;
    case LX_rseq: case LX_clone3: case 236: return -LX_ENOSYS;   // 236: get_mempolicy
    case 156: return 1;   // getsid
    case LX_membarrier: return membarrier(a);
    case 168: if (a) *(uint32_t *)a = svcGetCurrentProcessorNumber(); return 0;   // getcpu
    case 118: case 119: case 140: return 0;                  // sched_setparam/setscheduler, setpriority: accepted, ignored
    case 120: return 0;                                     // sched_getscheduler: SCHED_OTHER
    case 121: if (b) *(int *)b = 0; return 0;               // sched_getparam
    case 125: return a == 0 ? 0 : 99;                       // sched_get_priority_max
    case 126: return a == 0 ? 0 : 1;                        // sched_get_priority_min
    case 141: return 20;                                    // getpriority: nice 0
    case LX_sched_yield: svcSleepThread(-1); return 0;
    case LX_nanosleep: {
        int64_t ns = ts_ns((const struct lx_timespec *)a);
        svcSleepThread(ns > 0 ? ns : 0);
        if (b) memset((void *)b, 0, sizeof(struct lx_timespec));
        return 0;
    }
    case LX_clock_nanosleep: {
        int64_t ns = ts_ns((const struct lx_timespec *)c);
        if (b & 1) ns -= a == 0 ? real_ns() : mono_ns();  // TIMER_ABSTIME
        svcSleepThread(ns > 0 ? ns : 0);
        return 0;
    }
    case LX_clock_gettime: {
        int64_t ns;
        switch (a) {
        case 0: case 5: case 11: ns = real_ns(); break;           // REALTIME(_COARSE), TAI
        case 2: case 3: ns = thread_cpu_ns(); break;              // ponytail: process CPU time = calling thread's
        default: ns = mono_ns(); break;                           // MONOTONIC(_RAW/_COARSE), BOOTTIME
        }
        ns_ts(ns, (struct lx_timespec *)b);
        return 0;
    }
    case LX_clock_getres: if (b) ns_ts(52, (struct lx_timespec *)b); return 0;  // 19.2 MHz tick
    case LX_gettimeofday: {
        int64_t ns = real_ns();
        if (a) { ((int64_t *)a)[0] = ns / 1000000000ll; ((int64_t *)a)[1] = ns % 1000000000ll / 1000; }
        return 0;
    }
    case LX_sched_getaffinity: {
        if (b < 8) return -LX_EINVAL;
        memset((void *)c, 0, b);
        *(uint8_t *)c = 0x7;   // three application cores
        return 8;
    }
    case LX_times: {
        int64_t t = thread_cpu_ns() / 10000000;  // clock ticks at 100 Hz
        if (a) { int64_t *tms = (int64_t *)a; tms[0] = t; tms[1] = tms[2] = tms[3] = 0; }
        return mono_ns() / 10000000;
    }
    case LX_getrusage: {
        memset((void *)b, 0, 144);
        int64_t ns = thread_cpu_ns();
        ((int64_t *)b)[0] = ns / 1000000000; ((int64_t *)b)[1] = ns % 1000000000 / 1000;
        return 0;
    }
    case LX_getrlimit: case LX_prlimit64: {
        int res = n == LX_prlimit64 ? b : a;
        uint64_t *out = (uint64_t *)(n == LX_prlimit64 ? d : b);
        if (!out) return 0;
        uint64_t v = res == 7 ? 1024 : res == 3 ? LX_MAIN_STACK : ~0ull;  // NOFILE, STACK, else unlimited
        out[0] = out[1] = v;
        return 0;
    }
    case LX_sysinfo: {
        size_t total, avail;
        lx_mem_usage(&total, &avail);
        uint8_t *si = (uint8_t *)a;
        memset(si, 0, 112);
        *(int64_t *)si = mono_ns() / 1000000000;
        *(uint64_t *)(si + 32) = total;                                 // totalram
        *(uint64_t *)(si + 40) = avail;                                 // freeram
        *(uint16_t *)(si + 80) = 1;                                     // procs
        *(uint32_t *)(si + 104) = 1;                                    // mem_unit
        return 0;
    }
    case LX_uname: {
        char *u = (char *)a;
        memset(u, 0, 65 * 6);
        strcpy(u, "Linux"); strcpy(u + 65, "switch"); strcpy(u + 130, "5.10.0-horizon");
        strcpy(u + 195, "#1 SMP"); strcpy(u + 260, "aarch64");
        return 0;
    }
    case LX_getrandom: randomGet((void *)a, b); return b;
    case LX_umask: return 022;
    case LX_socket: return -LX_EAFNOSUPPORT;  // TODO: map onto libnx BSD sockets for multiplayer
    }
    *handled = 0;
    return 0;
}
