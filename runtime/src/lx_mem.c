// The guest's address space. All memory comes from one block of the process heap, the pool, handed out in 4 KiB pages.
//
// - Ordinary mappings are pool pages, used in place: no kernel calls, no protection.
// - A space is address space outside the pool. Every PROT_NONE reservation gets one: ld.so's for libraries, the garbage
//   collector's, and the brk heap. Memory is put behind it when something in it is committed: 2 MiB at a time for big ones,
//   all of it for small ones. Only spaces can hold code.
// - The code space is where CoreCLR puts DLL images and compiled code. It has a second view of everything, read-write, at a
//   constant distance, which is what its double mapping (a memfd mapped twice) wants.
//
// - Big read-only mappings of files are spaces too, read in pieces when they are first touched (a CPU fault, see lx_mem_fault).
// - Memory to write and to run at the same time (detours: Harmony mods) does not exist on Horizon. Such a page is one or the
//   other, and the fault of whoever wants the other one changes it.
//
// Memory is put behind a space with svcMapProcessCodeMemory on ourselves. That works anywhere outside the heap and alias
// regions, and 2 MiB that are aligned on both sides cost the kernel no page table.
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "lx.h"
#include "lx_thread.h"

#define PG 4096ul
#define GR (2ul << 20)
#define GPAGES (GR / PG)
#define ROUND(x, a) (((x) + (a) - 1) & ~((a) - 1))

static Mutex mem_lock;
static Handle self;

// ---- pool ----
// Per granule: which pages are taken, which hold old data (cleared before the guest sees them again), which came from a file,
// how many are free.
typedef struct { uint64_t used[8], dirty[8], file[8]; uint32_t nfree; } Gran;
static uintptr_t pool;
static size_t ngran, pool_free, pool_low;   // pages
static Gran *gran;
static size_t small_hint;

static void bits(uint64_t *m, size_t i, size_t n, int v) {
    while (n) {
        size_t b = i % 64, k = 64 - b < n ? 64 - b : n;
        uint64_t mask = (k == 64 ? ~0ull : (1ull << k) - 1) << b;
        if (v) m[i / 64] |= mask; else m[i / 64] &= ~mask;
        i += k; n -= k;
    }
}
static int bit(const uint64_t *m, size_t i) { return m[i / 64] >> (i % 64) & 1; }

static void pool_mark(size_t page, size_t n, int v) {
    pool_free += v ? -n : n;
    if (pool_free < pool_low) pool_low = pool_free;
    while (n) {
        size_t g = page / GPAGES, i = page % GPAGES, k = GPAGES - i < n ? GPAGES - i : n;
        bits(gran[g].used, i, k, v);
        gran[g].nfree += v ? -k : k;
        if (!v && g < small_hint) small_hint = g;
        page += k; n -= k;
    }
}

// n free pages at a multiple of align pages (a power of two up to a granule): small ones packed into the lowest granule with
// room, big ones over whole free granules with the rest of the last one left for others
static long pool_find(size_t n, size_t align) {
    if (n < GPAGES) {
        for (size_t g = small_hint; g < ngran; g++) {
            if (gran[g].nfree < n) { if (g == small_hint && !gran[g].nfree) small_hint++; continue; }
            for (size_t i = 0; i + n <= GPAGES;) {
                size_t k = 0;
                while (k < n && !bit(gran[g].used, i + k)) k++;
                if (k == n) return g * GPAGES + i;
                i = ROUND(i + k + 1, align);
            }
        }
        return -1;
    }
    size_t need = (n + GPAGES - 1) / GPAGES;
    for (size_t g = 0; g + need <= ngran;) {
        size_t k = 0;
        while (k < need && gran[g + k].nfree == GPAGES) k++;
        if (k == need) return g * GPAGES;
        g += k + 1;
    }
    return -1;
}

static int lazy_drop(void);
static uintptr_t pool_alloc(size_t len, size_t align) {
    size_t n = len / PG;
    long p = pool_find(n, align / PG);
    if (p < 0 && lazy_drop()) p = pool_find(n, align / PG);
    if (p < 0) return 0;
    pool_mark(p, n, 1);
    return pool + p * PG;
}
static void pool_note(uintptr_t a, size_t len, int dirty, int file) {
    for (size_t p = (a - pool) / PG, n = len / PG; n;) {
        size_t g = p / GPAGES, i = p % GPAGES, k = GPAGES - i < n ? GPAGES - i : n;
        bits(gran[g].dirty, i, k, dirty);
        bits(gran[g].file, i, k, file);
        p += k; n -= k;
    }
}
static void pool_release(uintptr_t a, size_t len) { pool_note(a, len, 1, 0); pool_mark((a - pool) / PG, len / PG, 0); }
static int in_pool(uintptr_t a) { return a >= pool && a < pool + ngran * GR; }
// zero the pages of [a, a+len) that hold old data
static void pool_clean(uintptr_t a, size_t len) {
    for (uintptr_t p = a; p < a + len; p += PG) {
        size_t n = (p - pool) / PG; Gran *g = &gran[n / GPAGES];
        if (bit(g->dirty, n % GPAGES)) { memset((void *)p, 0, PG); bits(g->dirty, n % GPAGES, 1, 0); }
    }
}

// ---- address space outside the pool ----
static uintptr_t va_first, va_next, va_end;
// The largest hole of the address space that is neither heap, alias nor stack region; everything below takes its addresses there.
// Thread stacks may only live in the stack region: with hbloader that is the first 2 GiB, and taking it left them no place on some starts.
static void va_init(void) {
    u64 r[6] = { 0 };
    svcGetInfo(&r[4], InfoType_StackRegionAddress, CUR_PROCESS_HANDLE, 0); svcGetInfo(&r[5], InfoType_StackRegionSize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&r[0], InfoType_HeapRegionAddress, CUR_PROCESS_HANDLE, 0); svcGetInfo(&r[1], InfoType_HeapRegionSize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&r[2], InfoType_AliasRegionAddress, CUR_PROCESS_HANDLE, 0); svcGetInfo(&r[3], InfoType_AliasRegionSize, CUR_PROCESS_HANDLE, 0);
    u64 as = 0, asz = 0;
    svcGetInfo(&as, InfoType_AslrRegionAddress, CUR_PROCESS_HANDLE, 0); svcGetInfo(&asz, InfoType_AslrRegionSize, CUR_PROCESS_HANDLE, 0);
    MemoryInfo mi; u32 pi;
    uintptr_t best = 0, best_len = 0;
    for (uintptr_t p = as; p < as + asz; p = mi.addr + mi.size) {
        if (R_FAILED(svcQueryMemory(&mi, &pi, p))) break;
        if (mi.type != MemType_Unmapped) continue;
        uintptr_t lo = mi.addr > p ? mi.addr : p, hi = mi.addr + mi.size < as + asz ? mi.addr + mi.size : as + asz;
        for (int k = 0; k < 3 && lo < hi; k++) {   // cut the regions out: keep the bigger side
            uintptr_t a = r[k * 2], b = a + r[k * 2 + 1];
            if (b <= lo || a >= hi) continue;
            uintptr_t left = a > lo ? a - lo : 0, right = hi > b ? hi - b : 0;
            if (left >= right) hi = lo + left; else lo = hi - right;
        }
        if (hi > lo && hi - lo > best_len) { best = lo; best_len = hi - lo; }
    }
    va_first = va_next = ROUND(best, GR) + GR; va_end = (best + best_len) & ~(GR - 1);
    lx_logf("mem: address space %#lx-%#lx, ours from %#lx, %lu MiB\n", as, as + asz, va_next, (va_end - va_next) >> 20);
    virtmemLock();
    virtmemAddReservation((void *)va_next, va_end - va_next);   // libnx keeps its stacks and mappings elsewhere
    virtmemUnlock();
}
static uintptr_t va_take(size_t size, size_t align) {
    uintptr_t a = ROUND(va_next, align);
    if (a + size > va_end) return 0;
    va_next = a + size + GR;   // ponytail: never reused; 60 GiB and more last for a long time
    return a;
}
size_t lx_mem_va_left(void) { return va_end - va_next; }


// ---- spaces ----
enum { K_NONE, K_RW, K_RX, K_MASK = 3, P_LIVE = 4, P_OLD = 8, P_FILE = 16, P_RWX = 32 };   // a page: what the kernel allows; committed; holds old data; came from a file; changes with the faults
typedef struct {
    uintptr_t va, size, unit;   // unit: memory comes in pieces of this size
    uintptr_t *mem;             // per unit: the pool memory behind it, 0 = none
    uint32_t *nlive;            // per unit: committed pages
    uint8_t *pg;                // per page: see above. The three are there from the first commit on
    intptr_t rwd;               // distance to the read-write view, 0 = there is none
    int file; int64_t off;      // a file read on demand: descriptor of our own + 1, and where in it the space begins
    char name[40];
    char *path;                 // the file it came from, for /proc/self/maps
} Space;
static Space *spaces;
static int nspaces, capspaces, code_taken;
static uintptr_t code_va;

#define PIECE (256ul << 10)
int lx_lazy_files = -1;   // args.txt: @lazyfiles=0 or 1; without it: where CPU faults reach us
static size_t lazy_pages;

static Space *find(uintptr_t a) {
    static int last;
    if (last < nspaces && a - spaces[last].va < spaces[last].size) return &spaces[last];
    for (int i = 0; i < nspaces; i++)
        if (a - spaces[i].va < spaces[i].size || (spaces[i].rwd && a - spaces[i].va - spaces[i].rwd < spaces[i].size)) return &spaces[last = i];
    return NULL;
}
static Space *space_new(size_t size, size_t unit, int two_views) {
    if (nspaces == capspaces) {
        capspaces = capspaces ? capspaces * 2 : 256;
        spaces = realloc(spaces, capspaces * sizeof *spaces);
        if (!spaces) lx_fatal("mem: no room for the list of spaces\n");
    }
    size_t align = unit == GR ? GR : unit == PIECE ? PIECE : 0x10000;
    size = ROUND(size, unit == GR ? GR : PG);
    uintptr_t va = va_take(two_views ? size * 2 + GR : size, align);
    if (!va) { lx_logf("mem: address space is used up (%#lx)\n", size); return NULL; }
    Space *s = &spaces[nspaces++];
    *s = (Space){ .va = va, .size = size, .unit = unit < size ? unit : size, .rwd = two_views ? size + GR : 0 };
    return s;
}

// put memory behind unit u
static int back(Space *s, size_t u) {
    size_t np = s->size / PG, nu = (s->size + s->unit - 1) / s->unit;
    if (!s->pg) {
        s->pg = calloc(np, 1); s->mem = calloc(nu, sizeof *s->mem); s->nlive = calloc(nu, sizeof *s->nlive);
        if (!s->pg || !s->mem || !s->nlive) return 0;
    }
    uintptr_t va = s->va + u * s->unit;
    size_t len = s->unit;
    uintptr_t m = pool_alloc(len, len >= GR ? GR : len >= 0x10000 ? 0x10000 : PG);
    if (!m) return 0;
    pool_clean(m, len);
    Result rc = svcMapProcessCodeMemory(self, va, m, len);
    if (R_SUCCEEDED(rc) && s->rwd) rc = svcMapProcessMemory((void *)(va + s->rwd), self, va, len);   // while its state is uniform
    else if (R_SUCCEEDED(rc)) rc = svcSetProcessMemoryPermission(self, va, len, Perm_Rw);
    if (R_FAILED(rc)) { lx_logf("mem: %#lx +%#lx backed by %#lx: %#x\n", va, len, m, rc); return 0; }
    s->mem[u] = m;
    memset(s->pg + (va - s->va) / PG, s->rwd ? K_NONE : K_RW, len / PG);
    return 1;
}

// Read-write is a one-way street for the kernel (code becomes data): the way back is to make the alias anew.
static int perm(Space *s, uintptr_t a, size_t len, int want) {
    for (size_t i = (a - s->va) / PG, e = i + len / PG, j; i < e; i = j) {
        int have = s->pg[i] & K_MASK;
        size_t u = i * PG / s->unit;
        for (j = i; j < e && (s->pg[j] & K_MASK) == have && j * PG / s->unit == u; j++) {}
        if (have == want) continue;
        uintptr_t va = s->va + i * PG, src = s->mem[u] + (i * PG - u * s->unit);
        size_t n = (j - i) * PG;
        Result rc = 0;
        if (have == K_RW && R_SUCCEEDED(rc = svcUnmapProcessCodeMemory(self, va, src, n))) rc = svcMapProcessCodeMemory(self, va, src, n);
        if (R_SUCCEEDED(rc)) rc = svcSetProcessMemoryPermission(self, va, n, want == K_RX ? Perm_Rx : Perm_Rw);
        if (R_FAILED(rc)) { lx_logf("mem: %#lx +%#lx from %d to %d: %#x\n", va, n, have, want, rc); return 0; }
        for (size_t k = i; k < j; k++) s->pg[k] = (s->pg[k] & ~K_MASK) | want;
    }
    return 1;
}

// want: K_RW, K_RX, or K_NONE to leave the permission alone
static int commit(Space *s, uintptr_t a, size_t len, int want) {
    for (size_t u = (a - s->va) / s->unit; u * s->unit < a - s->va + len; u++)
        if ((!s->mem || !s->mem[u]) && !back(s, u)) { char t[200]; lx_mem_stats(t, sizeof t); lx_logf("mem: cannot commit %#lx +%#lx: %s\n", a, len, t); return 0; }
    for (size_t i = (a - s->va) / PG, e = i + len / PG; i < e; i++) {
        if (s->pg[i] & P_OLD) {
            if (!s->rwd && !perm(s, s->va + i * PG, PG, K_RW)) return 0;
            memset((void *)(s->va + i * PG + s->rwd), 0, PG);
        }
        if (!(s->pg[i] & P_LIVE)) s->nlive[i * PG / s->unit]++;
        s->pg[i] = (s->pg[i] & ~P_OLD) | P_LIVE;
    }
    return want == K_NONE || perm(s, a, len, want);
}
static void set_rwx(Space *s, uintptr_t a, size_t len, int on) {
    for (size_t i = (a - s->va) / PG, e = i + len / PG; i < e; i++) s->pg[i] = on ? s->pg[i] | P_RWX : s->pg[i] & ~P_RWX;
}
static void unback(Space *s, size_t u) {
    size_t i = u * s->unit / PG, e = i + s->unit / PG;
    for (size_t j; i < e; i = j) {   // one kind of page at a time
        for (j = i; j < e && (s->pg[j] & K_MASK) == (s->pg[i] & K_MASK); j++) {}
        Result rc = svcUnmapProcessCodeMemory(self, s->va + i * PG, s->mem[u] + (i * PG - u * s->unit), (j - i) * PG);
        if (R_FAILED(rc)) { lx_logf("mem: %#lx given back: %#x\n", s->va + i * PG, rc); return; }
    }
    memset(s->pg + u * s->unit / PG, 0, s->unit / PG);
    pool_release(s->mem[u], s->unit);
    s->mem[u] = 0;
}
static void decommit(Space *s, uintptr_t a, size_t len, int keep) {
    if (!s->pg) return;
    for (size_t i = (a - s->va) / PG, e = i + len / PG; i < e; i++) {
        if (!(s->pg[i] & P_LIVE)) continue;
        s->pg[i] = (s->pg[i] & ~(P_LIVE | P_FILE | P_RWX)) | P_OLD;
        size_t u = i * PG / s->unit;
        if (!--s->nlive[u] && !keep && !s->rwd) unback(s, u);   // ponytail: code memory is never given back; the JIT reuses its own
    }
}

// ---- files read on demand ----
static void unload(Space *s, size_t u) {
    Result rc = svcUnmapProcessCodeMemory(self, s->va + u * s->unit, s->mem[u], s->unit);
    if (R_FAILED(rc)) { lx_logf("mem: %s piece %lu given back: %#x\n", s->name, u, rc); return; }   // in use by a system call
    pool_release(s->mem[u], s->unit);
    lazy_pages -= s->unit / PG;
    s->mem[u] = 0;
}
static int load(Space *s, size_t u) {
    uintptr_t m = pool_alloc(s->unit, 0x10000), va = s->va + u * s->unit;
    if (!m) { lx_logf("mem: no room for a piece of %s\n", s->name); return 0; }
    size_t have = 0;
    long n = -1;
    if (lseek(s->file - 1, s->off + u * s->unit, SEEK_SET) >= 0)
        while ((n = read(s->file - 1, (char *)m + have, s->unit - have)) > 0 && (have += n) < s->unit) {}
    if (n < 0) { lx_logf("mem: %s cannot be read at %#lx\n", s->name, s->off + u * s->unit + have); pool_release(m, s->unit); return 0; }
    memset((char *)m + have, 0, s->unit - have);
    // others see the piece when it is complete: until then their access is a fault too, and lx_mem_fault makes them wait
    Result rc = svcMapProcessCodeMemory(self, va, m, s->unit);
    if (R_FAILED(rc)) { lx_logf("mem: %s piece at %#lx: %#x\n", s->name, va, rc); pool_release(m, s->unit); return 0; }
    s->mem[u] = m;
    lazy_pages += s->unit / PG;
    rc = svcSetProcessMemoryPermission(self, va, s->unit, Perm_R);
    if (R_FAILED(rc)) { lx_logf("mem: %s piece at %#lx readable: %#x\n", s->name, va, rc); unload(s, u); return 0; }
    return 1;
}
static int lazy_drop(void) {   // the pool is empty: these can be read again
    size_t before = lazy_pages;
    for (int i = 0; i < nspaces && lazy_pages; i++)
        for (size_t u = 0; spaces[i].file && u < spaces[i].size / spaces[i].unit; u++) if (spaces[i].mem[u]) unload(&spaces[i], u);
    static size_t told, sum;   // once per 64 MiB: with little memory this happens all the time
    sum += before - lazy_pages;
    if (sum >= told) { lx_logf("mem: dropped %lu MiB of files so far\n", sum >> 8); told = sum + (64ul << 20) / PG; }
    return lazy_pages < before;
}
static long map_lazy(size_t len, int fd, int64_t off) {
    int own = lx_fd_again(fd);
    if (own < 0) return 0;
    Space *s = space_new(ROUND(len, PIECE), PIECE, 0);
    if (s) s->mem = calloc(s->size / s->unit, sizeof *s->mem);
    if (!s || !s->mem) { close(own); if (s) nspaces--; return 0; }
    const char *path = lx_fd_path(fd), *name = strrchr(path, '/');
    snprintf(s->name, sizeof s->name, "%s", name ? name + 1 : path);
    s->path = strdup(path);
    s->file = own + 1; s->off = off;
    return s->va;
}
// Something went wrong at a (a read, a write or running it): true if it works now. A piece of a file that had not been read
// yet, or a page for writing and running that was the other one. Runs in the exception handler.
int lx_mem_fault(uintptr_t a, int why) {
    if (a - va_first >= va_next - va_first) return 0;
    mutexLock(&mem_lock);
    Space *s = find(a);
    int ok = 0;
    if (s && s->file) {
        size_t u = (a - s->va) / s->unit;
        ok = why == LX_READING && (s->mem[u] || load(s, u));
    } else if (s && s->pg && a - s->va < s->size && s->pg[(a - s->va) / PG] & P_RWX) {
        MemoryInfo mi; u32 pi;
        a &= ~(PG - 1);
        ok = (why == LX_READING || perm(s, a, PG, why == LX_RUNNING ? K_RX : K_RW))   // a read: another thread was changing it
             && R_SUCCEEDED(svcQueryMemory(&mi, &pi, a)) && mi.perm & (why == LX_READING ? Perm_R : why == LX_RUNNING ? Perm_X : Perm_W);
    }
    mutexUnlock(&mem_lock);
    return ok;
}
// For a system call that has to fail with EFAULT: is all of it there?
int lx_mem_there(const void *p, size_t n) {
    uintptr_t a = (uintptr_t)p;
    if (!n) return 1;
    if (a - va_first >= va_next - va_first) return a >= 0x10000;
    int ok = 1;
    mutexLock(&mem_lock);
    Space *s = find(a);
    if (s && s->file) ok = a + n <= s->va + s->size;
    else if (!s || !s->pg) ok = 0;
    else {
        int view = a - s->va >= s->size;   // the read-write view of code is there as soon as there is memory
        a -= s->va + (view ? s->rwd : 0);
        for (size_t i = a / PG; ok && i * PG < a + n; i++) ok = i * PG < s->size && s->pg[i] & (view ? P_LIVE : K_MASK);
    }
    mutexUnlock(&mem_lock);
    return ok;
}
// memory that is given to the system must be there: the kernel does not call our handler
void lx_mem_touch(const void *p, size_t n) {
    uintptr_t a = (uintptr_t)p, e = a + n;
    if (n && a - va_first < va_next - va_first) for (a &= ~(PIECE - 1); a < e; a += PIECE) lx_mem_fault(a, LX_READING);
}

static void space_drop(Space *s) {
    if (s->rwd) return;
    if (s->file) {
        for (size_t u = 0; u < s->size / s->unit; u++) if (s->mem[u]) unload(s, u);
        close(s->file - 1);
        free(s->mem);
        *s = spaces[--nspaces];
        return;
    }
    for (size_t u = 0; s->mem && u < (s->size + s->unit - 1) / s->unit; u++) if (s->mem[u]) unback(s, u);
    free(s->mem); free(s->nlive); free(s->pg);
    *s = spaces[--nspaces];
}

// ---- the double mapping: which address of the code space a piece of the memfd was mapped at ----
typedef struct { uintptr_t va; size_t len; int64_t off; } Piece;
static Piece *pieces;
static int npieces, cappieces;
static long map_memfd(uintptr_t addr, size_t len, int prot, int64_t off, int fixed) {
    if (fixed) {
        Space *s = find(addr);
        if (!s || !s->rwd) { lx_logf("mmap: memfd mapped outside the code space (%#lx)\n", addr); return -LX_EINVAL; }
        for (int i = 0; i < npieces; i++) if (pieces[i].off < off + (int64_t)len && off < pieces[i].off + (int64_t)pieces[i].len) pieces[i--] = pieces[--npieces];
        if (npieces == cappieces) pieces = realloc(pieces, (cappieces = cappieces ? cappieces * 2 : 256) * sizeof *pieces);
        pieces[npieces++] = (Piece){ addr, len, off };
        decommit(s, addr, len, 1);
        return prot == LX_PROT_NONE || commit(s, addr, len, prot & 4 ? K_RX : K_RW) ? (long)addr : -LX_ENOMEM;
    }
    for (int i = 0; i < npieces; i++) {
        if (off < pieces[i].off || off + len > pieces[i].off + pieces[i].len) continue;
        uintptr_t a = pieces[i].va + (off - pieces[i].off);
        Space *s = find(a);
        return commit(s, a, len, K_NONE) ? (long)(a + s->rwd) : -LX_ENOMEM;
    }
    lx_logf("mmap: memfd offset %#lx +%#lx was never mapped as code\n", (long)off, len);
    return -LX_EINVAL;
}

// ---- brk ----
static uintptr_t brk_lo, brk_now;
static long do_brk(uintptr_t want) {
    if (!brk_lo) {
        Space *s = space_new(LX_BRK_MAX, GR, 0);
        if (!s) return 0;
        snprintf(s->name, sizeof s->name, "[heap]");
        brk_lo = brk_now = s->va;
    }
    if (want < brk_lo || want > brk_lo + LX_BRK_MAX) return brk_now;
    uintptr_t have = ROUND(brk_now, PG), need = ROUND(want, PG);
    if (need > have && !commit(find(brk_lo), have, need - have, K_RW)) return brk_now;
    if (need < have) decommit(find(brk_lo), need, have - need, 0);
    return brk_now = want;
}

// A real handle of our own process. hbloader passes one; without it, a message to ourselves turns the pseudo handle into one.
static void receive_handle(void *arg) {
    Handle session = (Handle)(uintptr_t)arg;
    s32 idx;
    hipcMakeRequestInline(armGetTls());
    if (R_FAILED(svcReplyAndReceive(&idx, &session, 1, INVALID_HANDLE, UINT64_MAX))) return;
    HipcParsedRequest r = hipcParseRequest(armGetTls());
    if (r.meta.num_copy_handles) self = r.data.copy_handles[0];
    svcCloseHandle(session);
}
static void own_process(void) {
    Handle server, client;
    Thread t;
    if ((self = envGetOwnProcessHandle())) return;
    if (R_FAILED(svcCreateSession(&server, &client, 0, 0))) return;
    if (R_FAILED(threadCreate(&t, receive_handle, (void *)(uintptr_t)server, NULL, 0x2000, 0x20, 0))) return;
    threadStart(&t);
    hipcMakeRequestInline(armGetTls(), .num_copy_handles = 1).copy_handles[0] = CUR_PROCESS_HANDLE;
    svcSendSyncRequest(client);
    svcCloseHandle(client);
    threadWaitForExit(&t); threadClose(&t);
}

// ---- the calls ----
void lx_mem_init(size_t size) {   // the pool is the end of the process heap: newlib's malloc cannot hand out 2 GiB and more
    extern char *fake_heap_end;
    own_process();
    pool = ((uintptr_t)fake_heap_end - size) & ~(GR - 1);
    fake_heap_end = (char *)pool;
    ngran = size / GR; pool_free = pool_low = ngran * GPAGES;
    gran = calloc(ngran, sizeof *gran);
    for (size_t i = 0; i < ngran; i++) { gran[i].nfree = GPAGES; memset(gran[i].dirty, 0xff, sizeof gran[i].dirty); }
    va_init();
    Space *s = space_new(LX_CODE_SIZE, GR, 1);
    snprintf(s->name, sizeof s->name, "[code]");
    code_va = s->va;
    lx_logf("mem: pool %#lx, %lu MiB, process handle %#x, code space %#lx\n", pool, size >> 20, self, code_va);
}
void lx_mem_usage(size_t *total, size_t *avail) { *total = ngran * GR; *avail = (pool_free + lazy_pages) * PG; }
void lx_mem_stats(char *out, size_t cap) {
    size_t w = 0;
    for (int i = 0; i < nspaces; i++) for (size_t u = 0; spaces[i].mem && u * spaces[i].unit < spaces[i].size; u++) if (spaces[i].mem[u]) w += spaces[i].unit;
    snprintf(out, cap, "pool %lu of %lu MiB free (lowest %lu), %lu MiB behind %d spaces, %lu of it files, %lu MiB of addresses left", pool_free >> 8, ngran * 2, pool_low >> 8, w >> 20, nspaces, lazy_pages >> 8, lx_mem_va_left() >> 20);
}

static long fill(uintptr_t a, size_t len, int fd, int64_t off) {   // private file contents; the rest of the last page is zero
    long n = lx_fd_pread(fd, (void *)a, len, off);
    return n < 0 ? n : 0;
}

static long map_into(Space *s, uintptr_t addr, size_t len, int prot, int fd, int64_t off) {
    if (addr - s->va >= s->size || addr + len > s->va + s->size) return -LX_EINVAL;
    if (prot == LX_PROT_NONE && fd < 0) { decommit(s, addr, len, 0); return addr; }
    int x = prot & 4;
    uintptr_t w = addr + s->rwd;
    decommit(s, addr, len, 1);
    if (!commit(s, addr, len, x && s->rwd ? K_NONE : K_RW)) return -LX_ENOMEM;
    if (fd < 0) return x ? -LX_EACCES : (long)addr;
    for (size_t i = (addr - s->va) / PG, e = i + len / PG; i < e; i++) s->pg[i] |= P_FILE;
    LxText t;
    int elf = lx_elf_text(fd, off, len, &t);
    long e = fill(w, t.first && t.first < len ? t.first : len, fd, off);   // ld.so maps the whole library with the first segment
    if (e < 0) return e;
    const char *path = lx_fd_path(fd), *name = path ? strrchr(path, '/') : NULL;
    if (!s->rwd && !s->name[0]) { snprintf(s->name, sizeof s->name, "%s", name ? name + 1 : "?"); s->path = path ? strdup(path) : NULL; }
    size_t have = x ? t.end : t.first && t.first < len ? t.first : len;
    if (elf && lx_app_image) lx_app_image(name ? name + 1 : "?", fd, (uint8_t *)w, addr, off, have, x);
    if (!x) return addr;
    int calls = elf ? lx_patch_code((uint8_t *)w, addr, &t) : 0;
    if (calls < 0) { lx_logf("mem: %s has no room for the system call stubs\n", s->name); return -LX_ENOMEM; }
    armDCacheFlush((void *)w, len);
    if (!perm(s, addr, len, K_RX)) return -LX_EACCES;
    armICacheInvalidate((void *)addr, len);
    if (elf) lx_logf("mem: %s code at %#lx +%#lx, %d system calls redirected\n", s->name, addr, t.end, calls);
    return addr;
}

// All of these come from one space: a detour library asks for single pages, and it asks often.
#define RWX_SIZE (64ul << 20)
static long map_rwx(size_t len) {
    static uintptr_t at;
    Space *s;
    if (!at && (s = space_new(RWX_SIZE, GR, 0))) { at = s->va; snprintf(s->name, sizeof s->name, "[rwx]"); }
    if (!at || len > RWX_SIZE) return -LX_ENOMEM;
    s = find(at);
    size_t n = len / PG, i = 0, k = 0;
    while (s->pg && k < n && i + k < RWX_SIZE / PG) if (s->pg[i + k] & P_LIVE) { i += k + 1; k = 0; } else k++;
    if ((s->pg && k < n) || !commit(s, at + i * PG, len, K_RW)) return -LX_ENOMEM;
    set_rwx(s, at + i * PG, len, 1);
    return at + i * PG;
}

static long do_mmap(uintptr_t addr, size_t len, int prot, int flags, int fd, int64_t off) {
    len = ROUND(len, PG);
    if (!len) return -LX_EINVAL;
    if (flags & LX_MAP_ANONYMOUS) fd = -1;
    int fixed = flags & (LX_MAP_FIXED | LX_MAP_FIXED_NOREPLACE);
    if (fd >= 0 && lx_fd_is_memfd(fd)) return map_memfd(addr, len, prot, off, fixed);
    if (fixed) {
        Space *s = find(addr);
        if (s) return map_into(s, addr, len, prot, fd, off);
        if (in_pool(addr) && in_pool(addr + len - 1) && !(prot & 4)) {
            pool_note(addr, len, 1, 0);
            if (prot == LX_PROT_NONE) return addr;
            pool_clean(addr, len);
            if (fd >= 0) pool_note(addr, len, 0, 1);
            long e = fd >= 0 ? fill(addr, len, fd, off) : 0;
            return e < 0 ? e : (long)addr;
        }
        lx_logf("mmap: fixed address %#lx +%#lx prot %d is not possible\n", addr, len, prot);
        return flags & LX_MAP_FIXED_NOREPLACE ? -LX_EEXIST : -LX_ENOMEM;
    }
    if (prot == LX_PROT_NONE && fd < 0 && !(flags & LX_MAP_STACK)) {
        if (!code_taken && len >= LX_CODE_SIZE / 2 && len <= LX_CODE_SIZE) { code_taken = 1; return code_va; }
        Space *s = space_new(len, len >= 2 * GR ? GR : len, 0);
        return s ? (long)s->va : -LX_ENOMEM;
    }
    if (fd >= 0 && ((prot & 4) || (flags & LX_MAP_DENYWRITE))) {   // a library, mapped without a reservation first
        Space *s = space_new(len, len, 0);
        if (!s) return -LX_ENOMEM;
        long r = map_into(s, s->va, len, prot, fd, off);
        if (r < 0) space_drop(s);
        return r;
    }
    if (fd >= 0 && prot == 1 && len >= 4 * PIECE && (lx_lazy_files < 0 ? !lx_emulator : lx_lazy_files)) {
        long r = map_lazy(len, fd, off);
        if (r) return r;
    }
    if (prot & 4) return map_rwx(len);
    uintptr_t p = pool_alloc(len, len >= GR ? GR : len >= 0x10000 ? 0x10000 : PG);
    if (!p) { char t[200]; lx_mem_stats(t, sizeof t); lx_logf("mmap: out of memory for %#lx: %s\n", len, t); return -LX_ENOMEM; }
    if (prot != LX_PROT_NONE) pool_clean(p, len); else pool_note(p, len, 1, 0);
    if (fd >= 0) pool_note(p, len, prot == LX_PROT_NONE, 1);
    long e = fd >= 0 ? fill(p, len, fd, off) : 0;   // ponytail: writes to a MAP_SHARED file never reach the file
    if (e < 0) { pool_release(p, len); return e; }
    return p;
}

static long do_munmap(uintptr_t a, size_t len) {
    len = ROUND(len, PG);
    if (in_pool(a)) {
        if (a + len > pool + ngran * GR) return -LX_EINVAL;
        for (uintptr_t p = a; p < a + len; p += PG) {   // only what is mapped: unmapping a hole is fine on Linux
            size_t n = (p - pool) / PG;
            if (bit(gran[n / GPAGES].used, n % GPAGES)) pool_release(p, PG);
        }
        return 0;
    }
    Space *s = find(a);
    if (!s || a - s->va >= s->size) return 0;   // the read-write view of code stays
    if (a + len > s->va + s->size) len = s->va + s->size - a;
    if (s->file) {
        if (a == s->va && ROUND(len, PIECE) == s->size) space_drop(s);
        else for (size_t u = ROUND(a - s->va, PIECE) / PIECE; (u + 1) * PIECE <= a - s->va + len; u++) if (s->mem[u]) unload(s, u);
        return 0;
    }
    if (len == s->size) { space_drop(s); return 0; }
    if (!s->pg && s->unit != GR && (a == s->va || a + len == s->va + s->size)) {   // trimmed before use
        if (a == s->va) s->va += len;
        s->unit = s->size -= len;
        return 0;
    }
    decommit(s, a, len, 0);
    return 0;
}

static long do_mprotect(uintptr_t a, size_t len, int prot) {
    len = ROUND(a + len, PG) - (a & ~(PG - 1)); a &= ~(PG - 1);
    if (prot == LX_PROT_NONE) return 0;
    Space *s = find(a);
    if (s && a - s->va < s->size) {
        if (a + len > s->va + s->size) return -LX_ENOMEM;
        if (s->file) return prot & (2 | 4) ? -LX_EACCES : 0;
        // relocations in a DLL's code ask for all three: read-write now, and the next call makes it code again. For a detour
        // library there is no next call: the first one to run it does that.
        if (!commit(s, a, len, prot & 2 ? K_RW : prot & 4 ? K_RX : K_NONE)) return -LX_ENOMEM;
        set_rwx(s, a, len, (prot & 6) == 6);
        return 0;
    }
    if (in_pool(a)) {
        if (prot & 4) { lx_logf("mprotect: %#lx +%#lx executable is not possible\n", a, len); return -LX_EACCES; }
        pool_clean(a, len);
    }
    return 0;
}

static long do_mremap(uintptr_t a, size_t old, size_t len, int flags) {
    old = ROUND(old, PG); len = ROUND(len, PG);
    if (!in_pool(a)) return -LX_EFAULT;
    if (len <= old) { if (len < old) pool_release(a + len, old - len); return a; }
    size_t p = (a + old - pool) / PG, more = (len - old) / PG, k = 0;
    while (k < more && (p + k) / GPAGES < ngran && !bit(gran[(p + k) / GPAGES].used, (p + k) % GPAGES)) k++;
    if (k == more) { pool_mark(p, more, 1); pool_clean(a + old, len - old); return a; }
    if (!(flags & LX_MREMAP_MAYMOVE)) return -LX_ENOMEM;
    long b = do_mmap(0, len, 3, LX_MAP_PRIVATE | LX_MAP_ANONYMOUS, -1, 0);
    if (b > 0) { memcpy((void *)b, (void *)a, old); pool_release(a, old); }
    return b;
}

// Linux reads dropped pages of a file again when they are next used, and so do files read on demand. Other pages of files
// are never dropped: the game does this to its packs of textures after loading and goes on reading them.   ponytail: changes to a private mapping of a file stay too
static long do_madvise(uintptr_t a, size_t len, int advice) {
    if (advice != LX_MADV_DONTNEED) return 0;   // MADV_FREE may keep the contents, the others are hints
    uintptr_t lo = ROUND(a, PG), hi = ROUND(a + len, PG);
    if (hi <= lo) return 0;
    Space *s = find(lo);
    if (s && s->file) {
        for (size_t u = ROUND(lo - s->va, PIECE) / PIECE; u < s->size / PIECE && (u + 1) * PIECE <= ROUND(hi - s->va, PIECE); u++) if (s->mem[u]) unload(s, u);
        return 0;
    }
    if (!s) {
        for (; lo < hi && in_pool(lo); lo += PG) { size_t n = (lo - pool) / PG; if (!bit(gran[n / GPAGES].file, n % GPAGES)) memset((void *)lo, 0, PG); }
        return 0;
    }
    for (size_t i = (lo - s->va) / PG; s->pg && lo < hi; lo += PG, i++) if ((s->pg[i] & (P_LIVE | P_FILE)) == P_LIVE && (s->rwd || perm(s, lo, PG, K_RW))) memset((void *)(lo + s->rwd), 0, PG);
    return 0;
}

// what the guest can learn from /proc/self/maps: its main stack (pthread_getattr_np looks for it) and the spaces
size_t lx_proc_maps(char *buf, size_t cap) {
    size_t n = 0;
    mutexLock(&mem_lock);
    for (int i = 0; i < nspaces && n < cap - 300; i++)
        n += snprintf(buf + n, cap - n, "%08lx-%08lx r-xp 00000000 00:01 %d %s\n", spaces[i].va, spaces[i].va + spaces[i].size, i + 100, spaces[i].path ? spaces[i].path : spaces[i].name);
    n += snprintf(buf + n, cap - n, "%08lx-%08lx rw-p 00000000 00:00 0 [stack]\n", lx_main_stack_lo, lx_main_stack_hi);
    mutexUnlock(&mem_lock);
    return n;
}

intptr_t lx_code_rw(void) { return LX_CODE_SIZE + GR; }
int lx_is_code(uintptr_t pc) { return pc - code_va < LX_CODE_SIZE; }
// Asked by the exception handler, so no walk through spaces[]: another thread may be moving it. Guest code is only ever in
// the part of the address space that the spaces come from.
int lx_is_guest_code(uintptr_t pc) { return !(pc & 3) && pc - va_first < va_next - va_first; }
int lx_readable(uintptr_t p) {
    MemoryInfo mi; u32 pi;
    return !(p & 7) && p >= 0x8000000 && R_SUCCEEDED(svcQueryMemory(&mi, &pi, p)) && (mi.perm & Perm_R) && p + 16 <= mi.addr + mi.size;
}
const char *lx_where(uintptr_t pc) {   // for the log only
    extern char __start__[], __end__[];
    static char b[80];
    Space *s = find(pc);
    if (s) snprintf(b, sizeof b, "%s+%#lx", s->name, pc - ROUND(s->va, 0x10000));
    else if (pc - (uintptr_t)__start__ < (uintptr_t)(__end__ - __start__)) snprintf(b, sizeof b, "nro+%#lx", pc - (uintptr_t)__start__);
    else snprintf(b, sizeof b, "?");
    return b;
}

int lx_mem_trace;
long lx_sys_mem(long n, long a, long b, long c, long d, long e, long f, int *handled) {
    long ret = 0;
    *handled = 1;
    mutexLock(&mem_lock);
    switch (n) {
    case LX_mmap: ret = do_mmap(a, b, c, d, (int)e, f); break;
    case LX_munmap: ret = do_munmap(a, b); break;
    case LX_mprotect: ret = do_mprotect(a, b, c); break;
    case LX_madvise: ret = do_madvise(a, b, c); break;
    case LX_mremap: ret = do_mremap(a, b, c, d); break;
    case LX_brk: ret = do_brk(a); break;
    case LX_msync: case LX_mlock: case 229: break;   // munlock
    case LX_mincore: ret = -LX_ENOSYS; break;
    default: *handled = 0;
    }
    mutexUnlock(&mem_lock);
    if (*handled && lx_mem_trace) {
        static const char *const names[] = { "mmap", "munmap", "mprotect", "madvise", "mremap", "brk" };
        static const short nr[] = { LX_mmap, LX_munmap, LX_mprotect, LX_madvise, LX_mremap, LX_brk };
        for (int i = 0; i < 6; i++) if (nr[i] == n) lx_logf("%s(%#lx, %#lx, %#lx, %#lx, %ld, %#lx) = %#lx\n", names[i], a, b, c, d, (long)(int)e, f, ret);
    }
    return ret;
}
