// Signals. Handlers run on the guest's stack with a Linux signal frame. Three things lead there:
// - a pending signal at the end of a system call,
// - a CPU fault in guest code (a NullReferenceException starts as one),
// - a signal for a thread that is running compiled code (the garbage collector stops threads that way): the thread is paused,
//   the instruction it would run next becomes a BRK, and that fault delivers the signal.
#include <string.h>
#include "lx.h"
#include "lx_thread.h"

#define SI_TKILL (-6)
#define BRK_EXACT 0x4c58u
#define BRK_STOP 0x4c59u
#define BRK_INSN(imm) (0xd4200000u | (imm) << 5)
typedef struct { uint64_t handler, flags, restorer, mask; } KAct;
static KAct act[65];

typedef struct {
    int32_t si[32];
    uint64_t uc_flags, uc_link, ss_sp, ss_flags, ss_size, mask, unused[15], pad;
    uint64_t fault_address, regs[31], sp, pc, pstate, pad2;
    uint32_t fp_magic, fp_size, fpsr, fpcr; __uint128_t v[32];
    struct { uint32_t magic, size; uint64_t esr; } esr;
    struct { uint32_t magic, size; uint64_t stub, pc, pad; } by;   // ours: how the interrupted system call goes on
    uint64_t end, pad3;
    uint8_t reserved[4096 - 528 - 16 - 32 - 16];
    uint64_t fp, lr;
} SigFrame;
_Static_assert(offsetof(SigFrame, fault_address) == 128 + 176, "ucontext");
_Static_assert(offsetof(SigFrame, fp_magic) == 128 + 176 + 288, "sigcontext");
void lx_sigreturn_stub(void);

static uint64_t bit(int sig) { return 1ull << (sig - 1); }

// returns 0 if the signal is ignored
static int deliver(LxThread *t, LxFrame *f, int sig, int code, uint64_t addr, uint64_t esr) {
    KAct *k = &act[sig];
    if (k->handler == 1 || (!k->handler && (sig == 17 || sig == 18 || sig == 23 || sig == 28))) return 0;
    if (!k->handler) lx_fatal("signal %d without a handler, pc %#lx, address %#lx\n", sig, f->pc, addr);
    uintptr_t sp = f->sp;
    if ((k->flags & 0x08000000) && t->alt_size && sp - t->alt_sp >= t->alt_size) sp = t->alt_sp + t->alt_size;   // SA_ONSTACK
    SigFrame *s = (SigFrame *)((sp - sizeof *s) & ~15ul);
    memset(s, 0, offsetof(SigFrame, v));
    s->si[0] = sig; s->si[2] = code;
    if (code == SI_TKILL) s->si[4] = 1; else *(uint64_t *)&s->si[4] = addr;
    s->ss_sp = t->alt_sp; s->ss_size = t->alt_size; s->ss_flags = t->alt_size ? 0 : 2; s->mask = t->mask;
    s->fault_address = addr;
    memcpy(s->regs, f->x, sizeof s->regs);
    s->sp = f->sp; s->pc = f->pc; s->pstate = f->nzcv;
    s->fp_magic = 0x46508001; s->fp_size = 528; s->fpsr = f->fpsr; s->fpcr = f->fpcr;
    memcpy(s->v, f->v, sizeof s->v);
    s->esr.magic = 0x45535201; s->esr.size = 16; s->esr.esr = esr;
    s->by.magic = 0x4c584e58; s->by.size = 32; s->by.stub = 0; s->end = 0;
    if (f->how == LX_BY_STUB) {   // the stub's last instruction branches to where the program goes on
        int32_t b = ((int32_t *)f->pc)[1] << 6 >> 4;
        s->by.stub = f->pc; s->by.pc = s->pc = f->pc + 4 + b;
    }
    s->fp = f->x[29]; s->lr = s->pc;
    t->mask |= k->mask | (k->flags & 0x40000000 ? 0 : bit(sig));   // SA_NODEFER
    f->x[0] = sig; f->x[1] = (uintptr_t)s; f->x[2] = (uintptr_t)&s->uc_flags; f->x[29] = (uintptr_t)&s->fp;
    f->x[30] = k->flags & 0x04000000 ? k->restorer : (uintptr_t)lx_sigreturn_stub;
    f->sp = (uintptr_t)s; f->pc = k->handler; f->how = LX_BY_JUMP;
    if (k->flags & 0x80000000) k->handler = 0;   // SA_RESETHAND
    return 1;
}

void lx_signals(LxFrame *f) {
    LxThread *t = lx_self();
    uint64_t p;
    while ((p = __atomic_load_n(&t->pending, __ATOMIC_ACQUIRE) & ~t->mask)) {
        int sig = __builtin_ctzll(p) + 1;
        __atomic_fetch_and(&t->pending, ~bit(sig), __ATOMIC_ACQ_REL);
        if (deliver(t, f, sig, SI_TKILL, 0, 0)) return;   // the next one when the handler returns
    }
}

void lx_sigreturn(LxFrame *f) {
    LxThread *t = lx_self();
    SigFrame *s = (SigFrame *)f->sp;
    t->mask = s->mask;
    memcpy(f->x, s->regs, sizeof f->x);
    f->sp = s->sp; f->pc = s->pc; f->nzcv = s->pstate & 0xf0000000; f->fpsr = s->fpsr; f->fpcr = s->fpcr;
    memcpy(f->v, s->v, sizeof f->v);
    if (s->by.magic == 0x4c584e58 && s->by.stub && s->by.pc == s->pc) {
        f->how = LX_BY_STUB; f->pc = s->by.stub;
        ((uint64_t *)f->sp)[-2] = f->x[16]; ((uint64_t *)f->sp)[-1] = f->x[30];
    } else f->how = LX_EXACT;
}

// ---- stopping a thread in compiled code ----
static struct { uintptr_t pc; uint32_t insn; } stops[32];
static Mutex stop_lock;
static void set_insn(uintptr_t pc, uint32_t insn) {
    uint32_t *w = (uint32_t *)(pc + lx_code_rw());
    *w = insn;
    armDCacheFlush(w, 4); armICacheInvalidate((void *)pc, 4);
}
// with the thread list locked
static void interrupt(LxThread *t) {
    if (lx_emulator) return;   // no exceptions there: the signal waits for the next system call
    ThreadContext c;
    mutexLock(&stop_lock);
    if (R_SUCCEEDED(svcSetThreadActivity(t->nx.handle, ThreadActivity_Paused))) {
        if (R_SUCCEEDED(svcGetThreadContext3(&c, t->nx.handle)) && lx_is_code(c.pc.x)) {
            int i = 0, k = -1;
            for (; i < 32 && stops[i].pc != c.pc.x; i++) if (!stops[i].pc) k = i;
            if (i == 32 && k < 0) {   // full of stops that nothing will ever run into: give the oldest up
                static int old;
                k = old++ % 32;
                if (*(uint32_t *)stops[k].pc == BRK_INSN(BRK_STOP)) set_insn(stops[k].pc, stops[k].insn);   // not over newer code
            } else if (i < 32 && *(uint32_t *)c.pc.x != BRK_INSN(BRK_STOP)) { k = i; i = 32; }   // the code was written anew
            if (i == 32) { stops[k].pc = c.pc.x; stops[k].insn = *(uint32_t *)c.pc.x; set_insn(c.pc.x, BRK_INSN(BRK_STOP)); }
        }
        svcSetThreadActivity(t->nx.handle, ThreadActivity_Runnable);
    }
    mutexUnlock(&stop_lock);
}

// One try is not enough. The thread may be outside compiled code at that moment (in a library, in a signal handler, on its
// way out of a system call whose lx_signals() has already looked), and another thread running the same code may use the BRK
// up. So a helper tries again, less and less often, for as long as a signal that is not blocked is waiting.
static uint32_t kicks;
static int kick_one(LxThread *t) {
    if (!(__atomic_load_n(&t->pending, __ATOMIC_ACQUIRE) & ~t->mask)) return 0;
    interrupt(t);
    return 1;
}
static void kicker(void *arg) {
    (void)arg;
    uint32_t seen = 0;
    int64_t wait = 100000;
    for (;;) {
        uint32_t now = __atomic_load_n(&kicks, __ATOMIC_SEQ_CST);
        if (now != seen) { seen = now; wait = 100000; }
        if (lx_thread_each(kick_one)) {
            svcSleepThread(wait);
            if (wait < 4000000) wait *= 2;
        } else svcWaitForAddress(&kicks, ArbitrationType_WaitIfEqual, now, -1);
    }
}
static void kick(void) {   // with the thread list locked
    static Thread helper;
    static int started;
    if (lx_emulator) return;
    if (!started) {
        if (R_FAILED(threadCreate(&helper, kicker, NULL, NULL, 0x4000, 0x2C, -2)) || R_FAILED(threadStart(&helper))) { lx_logf("signal: no helper thread\n"); return; }
        started = 1;
    }
    __atomic_add_fetch(&kicks, 1, __ATOMIC_SEQ_CST);
    svcSignalToAddress(&kicks, SignalType_Signal, 0, -1);
}

// ---- CPU exceptions ----
typedef struct { uint64_t x[9], lr, sp, pc; uint32_t pstate, afsr0, afsr1, esr; uint64_t far; } ExcInfo;
typedef struct { uint64_t x9[21], pad, fpsr, fpcr; __uint128_t v[32]; } ExcRegs;

static void to_frame(LxFrame *f, const ExcInfo *in, const ExcRegs *r) {
    memcpy(f->x, in->x, sizeof in->x); memcpy(f->x + 9, r->x9, sizeof r->x9);
    f->x[30] = in->lr; f->sp = in->sp; f->pc = in->pc; f->nzcv = in->pstate; f->fpsr = r->fpsr; f->fpcr = r->fpcr; f->how = LX_EXACT;
    memcpy(f->v, r->v, sizeof f->v);
}
static void from_frame(const LxFrame *f, ExcInfo *in, ExcRegs *r) {
    memcpy(in->x, f->x, sizeof in->x); memcpy(r->x9, f->x + 9, sizeof r->x9);
    in->lr = f->x[30]; in->sp = f->sp; in->pc = f->pc; in->pstate = f->nzcv; r->fpsr = f->fpsr; r->fpcr = f->fpcr;
    memcpy(r->v, f->v, sizeof f->v);
}

Result lx_exception(uint32_t type, ExcInfo *in, ExcRegs *r) {
    static LxFrame f;   // one exception at a time
    uint32_t ec = in->esr >> 26, imm = in->esr & 0xffff;
    LxThread *t = lx_self();
    if ((ec == 0x24 && lx_mem_fault(in->far, in->esr & 0x40 ? LX_WRITING : LX_READING)) || (ec == 0x20 && lx_mem_fault(in->far, LX_RUNNING))) return 0;   // now it works
    if (ec == 0x3c && imm == BRK_EXACT) {   // the end of lx_resume: x0 is the frame, x9-x29 and SIMD are loaded
        const LxFrame *g = (const LxFrame *)in->x[0];
        memcpy(in->x, g->x, sizeof in->x);
        in->lr = g->x[30]; in->sp = g->sp; in->pc = g->pc; in->pstate = g->nzcv;
        return 0;
    }
    if (ec == 0x3c && imm == BRK_STOP) {
        mutexLock(&stop_lock);
        for (int i = 0; i < 32; i++) if (stops[i].pc == in->pc) { set_insn(in->pc, stops[i].insn); stops[i].pc = 0; }
        mutexUnlock(&stop_lock);
        to_frame(&f, in, r);
        lx_signals(&f);
        from_frame(&f, in, r);
        return 0;
    }
    int sig = ec == 0x3c ? 5 : ec == 0 || ec == 0xe ? 4 : type == 0x102 || type == 0x103 || (in->esr & 0x3f) == 0x21 ? 7 : 11;
    if (lx_is_guest_code(in->pc) && act[sig].handler > 1) {
        to_frame(&f, in, r);
        deliver(t, &f, sig, sig == 11 ? ((in->esr & 0x3c) == 4 ? 1 : 2) : 1, sig == 5 || sig == 4 ? in->pc : in->far, in->esr);
        from_frame(&f, in, r);
        return 0;
    }
    lx_logf("exception %#x in thread %d: pc %#lx (%s) lr %#lx sp %#lx far %#lx esr %#x\n", type, t->tid, in->pc, lx_where(in->pc), in->lr, in->sp, in->far, in->esr);
    for (uint64_t fp = r->x9[20], n = 0; n < 24 && lx_readable(fp); n++, fp = *(uint64_t *)fp) lx_logf("  from %#lx (%s)\n", ((uint64_t *)fp)[1], lx_where(((uint64_t *)fp)[1]));
    lx_log_flush();
    return 0xf801;
}

long lx_sys_signal(long n, long a, long b, long c, long d, int *handled) {
    LxThread *t = lx_self();
    *handled = 1;
    switch (n) {
    case LX_rt_sigaction:
        if (a < 1 || a > 64) return -LX_EINVAL;
        KAct old = act[a];
        if (b) act[a] = *(KAct *)b;
        if (c) *(KAct *)c = old;
        return 0;
    case LX_rt_sigprocmask: {
        uint64_t was = t->mask, set = b ? *(uint64_t *)b & ~(bit(9) | bit(19)) : 0;
        if (b) t->mask = a == 0 ? was | set : a == 1 ? was & ~set : set;
        if (c) *(uint64_t *)c = was;
        return 0;
    }
    case LX_sigaltstack: {
        struct stk { uint64_t sp; int flags; uint64_t size; };
        if (b) *(struct stk *)b = (struct stk){ t->alt_sp, t->alt_size ? 0 : 2, t->alt_size };
        if (a) { const struct stk *s = (void *)a; t->alt_sp = s->sp; t->alt_size = s->flags & 2 ? 0 : s->size; }
        return 0;
    }
    case LX_kill: case LX_tkill: case LX_tgkill: {
        int sig = n == LX_tgkill ? c : b, tid = n == LX_tgkill ? b : n == LX_tkill ? a : t->tid;
        if (sig < 0 || sig > 64) return -LX_EINVAL;
        LxThread *o = lx_thread_get(tid);   // locked: it cannot go away
        if (!o) return -3;   // ESRCH
        if (sig) {
            __atomic_fetch_or(&o->pending, bit(sig), __ATOMIC_ACQ_REL);
            if (o != t && !(o->mask & bit(sig))) { interrupt(o); kick(); }
        }
        lx_thread_put();
        return 0;
    }
    }
    (void)d;
    *handled = 0;
    return 0;
}
