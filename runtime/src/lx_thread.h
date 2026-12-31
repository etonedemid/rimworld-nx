#pragma once
#include "lx.h"
typedef struct LxThread {
    Thread nx;
    int tid, is_main;
    int *ctid;                      // CLONE_CHILD_CLEARTID / set_tid_address target
    void *tls;
    uint64_t mask, pending;         // signals
    uintptr_t alt_sp, alt_size;     // sigaltstack
    LxFrame start;                  // a new thread's first registers
    struct LxThread *next;          // all threads, or the dead ones
} LxThread;
LxThread *lx_self(void);
LxThread *lx_thread_get(int tid);   // takes the thread list's lock if it finds one
void lx_thread_put(void);
int lx_thread_each(int (*f)(LxThread *));   // with the list locked; nonzero if f was for any of them
extern int lx_emulator;             // args.txt says @emulator: no CPU exceptions, no thread contexts
// lx_mem.c
intptr_t lx_code_rw(void);          // distance from code to its writable view
int lx_is_code(uintptr_t pc);       // in the code space: compiled code or a DLL
int lx_is_guest_code(uintptr_t pc); // in any library or the code space
int lx_readable(uintptr_t p);
const char *lx_where(uintptr_t pc);
