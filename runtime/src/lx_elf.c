// Dynamic guests: maps an ELF program and its interpreter (glibc's ld-linux-aarch64.so.1) the way execve does, and turns the
// system calls in executable mappings into calls of the layer.
#include <elf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lx.h"
#include "lx_thread.h"

void lx_svc_entry(void);

#define PG 4096ul
#define SVC0 0xd4000001u

static uint32_t br(uint32_t op, uintptr_t from, uintptr_t to) { return op | (((to - from) >> 2) & 0x3ffffff); }

// img: a writable view of the segment that will run at va. Stubs go behind its contents, into the gap the linker leaves before
// the data (segments are 64 KiB apart). Returns the number of redirected system calls, or -1 if the stubs do not fit.
int lx_patch_code(uint8_t *img, uintptr_t va, const LxText *t) {
    uint32_t *code = (uint32_t *)img;
    size_t count = 0;
    for (size_t i = t->code / 4; i < t->code_end / 4; i++) {
        uint32_t reg = code[i] & ~31u;
        if (code[i] == SVC0) count++;
        else if (reg == 0xd53be040) code[i] -= 0x20;   // cntvct_el0: Horizon lets programs read cntpct_el0 only
        // Ryujinx refuses to translate a function that names a register it does not know, even if it is never read:
        // midr_el1, gcspr_el0, por_el0 and tpidr2_el0 read as 0
        else if (lx_emulator && (reg == 0xd5380000 || reg == 0xd53b2520 || reg == 0xd53ba240 || reg == 0xd53bd0a0)) code[i] = 0xd2800000u | (code[i] & 31);
        else if (lx_emulator && (reg == 0xd51ba240 || reg == 0xd51bd0a0)) code[i] = 0xd503201fu;
    }
    if (!count) return 0;
    size_t at = (t->end + 15) & ~15ul;
    if (at + 16 + count * 16 > t->room) return -1;
    uint32_t *island = (uint32_t *)(img + at);
    island[0] = 0x58000050; island[1] = 0xd61f0200;   // ldr x16, .+8; br x16
    uint64_t target = (uintptr_t)lx_svc_entry;
    memcpy(island + 2, &target, 8);
    size_t s = at + 16;
    for (size_t i = t->code / 4; i < t->code_end / 4; i++) {
        if (code[i] != SVC0) continue;
        uint32_t *st = (uint32_t *)(img + s);
        st[0] = 0xa9bf7bf0;                               // stp x16, x30, [sp, #-16]!
        st[1] = br(0x94000000, va + s + 4, va + at);      // bl island
        st[2] = 0xa8c17bf0;                               // ldp x16, x30, [sp], #16
        st[3] = br(0x14000000, va + s + 12, va + i * 4 + 4);
        code[i] = br(0x14000000, va + i * 4, va + s);
        s += 16;
    }
    return count;
}

// Is this file an ELF? Fills in what the mapping at file offset off means. Only the sections that hold instructions are
// searched for some: glibc keeps its symbol tables and constants in the same segment.
int lx_elf_text(int fd, int64_t off, size_t len, LxText *t) {
    Elf64_Ehdr eh; Elf64_Phdr ph[16];
    *t = (LxText){ .end = len, .room = len };
    if (lx_fd_pread(fd, &eh, sizeof eh, 0) != sizeof eh || memcmp(eh.e_ident, ELFMAG, 4) || eh.e_phnum > 16) return 0;
    if (lx_fd_pread(fd, ph, eh.e_phnum * sizeof *ph, eh.e_phoff) != (long)(eh.e_phnum * sizeof *ph)) return 0;
    uintptr_t start = 0, end = 0, next = ~0ul;
    for (int i = 0, seen = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD) continue;
        if (!seen++ && !off && !ph[i].p_offset) t->first = (ph[i].p_filesz + PG - 1) & ~(PG - 1);
        if ((ph[i].p_flags & PF_X) && (int64_t)(ph[i].p_offset & ~(PG - 1)) == off) { start = ph[i].p_vaddr & ~(PG - 1); end = ph[i].p_vaddr + ph[i].p_filesz; }
    }
    if (!end) return 1;
    for (int i = 0; i < eh.e_phnum; i++)
        if (ph[i].p_type == PT_LOAD && ph[i].p_vaddr >= end && (ph[i].p_vaddr & ~(PG - 1)) < next) next = ph[i].p_vaddr & ~(PG - 1);
    t->end = end - start;
    t->room = next == ~0ul || next - start > len ? len : next - start;
    t->code = 0; t->code_end = t->end;
    Elf64_Shdr sh[128];
    if (eh.e_shnum && eh.e_shnum <= 128 && lx_fd_pread(fd, sh, eh.e_shnum * sizeof *sh, eh.e_shoff) == (long)(eh.e_shnum * sizeof *sh)) {
        uintptr_t lo = ~0ul, hi = 0;
        for (int i = 0; i < eh.e_shnum; i++) {
            if (!(sh[i].sh_flags & SHF_EXECINSTR) || sh[i].sh_addr < start || sh[i].sh_addr >= end) continue;
            if (sh[i].sh_addr < lo) lo = sh[i].sh_addr;
            if (sh[i].sh_addr + sh[i].sh_size > hi) hi = sh[i].sh_addr + sh[i].sh_size;
        }
        if (hi) { t->code = lo - start; t->code_end = (hi < end ? hi : end) - start; }
    }
    return 1;
}

// How many of the functions have been found; file_off gets where their code is in the file, or -1
int lx_elf_sym(int fd, const char *const *names, int64_t *file_off, int n) {
    Elf64_Ehdr eh; Elf64_Phdr ph[16];
    int found = 0;
    for (int k = 0; k < n; k++) file_off[k] = -1;
    if (lx_fd_pread(fd, &eh, sizeof eh, 0) != sizeof eh || eh.e_phnum > 16 || eh.e_shnum > 128) return 0;
    Elf64_Shdr sh[128];
    if (lx_fd_pread(fd, ph, eh.e_phnum * sizeof *ph, eh.e_phoff) < 0 || lx_fd_pread(fd, sh, eh.e_shnum * sizeof *sh, eh.e_shoff) < 0) return 0;
    for (int i = 0; i < eh.e_shnum; i++) {
        if (sh[i].sh_type != SHT_SYMTAB || sh[i].sh_link >= eh.e_shnum) continue;
        const Elf64_Shdr *st = &sh[sh[i].sh_link];
        Elf64_Sym *sym = malloc(sh[i].sh_size); char *str = malloc(st->sh_size + 1);
        if (sym && str && lx_fd_pread(fd, sym, sh[i].sh_size, sh[i].sh_offset) == (long)sh[i].sh_size && lx_fd_pread(fd, str, st->sh_size, st->sh_offset) == (long)st->sh_size) {
            str[st->sh_size] = 0;
            for (size_t j = 0; j < sh[i].sh_size / sizeof *sym && found < n; j++) for (int k = 0; k < n; k++) {
                if (file_off[k] >= 0 || sym[j].st_name >= st->sh_size || strcmp(str + sym[j].st_name, names[k])) continue;
                for (int p = 0; p < eh.e_phnum; p++) if (ph[p].p_type == PT_LOAD && sym[j].st_value - ph[p].p_vaddr < ph[p].p_filesz) { file_off[k] = sym[j].st_value - ph[p].p_vaddr + ph[p].p_offset; found++; }
            }
        }
        free(sym); free(str);
    }
    return found;
}

typedef struct { uintptr_t base, entry, phdr, phnum; char interp[256]; } Image;

static long sys(long n, long a, long b, long c, long d, long e, long f) {
    long __lx_syscall(long, long, long, long, long, long, long);
    return __lx_syscall(n, a, b, c, d, e, f);
}

static int map_image(const char *path, Image *im) {
    long fd = sys(LX_openat, LX_AT_FDCWD, (long)path, 0, 0, 0, 0);
    if (fd < 0) { lx_logf("elf: %s: error %ld\n", path, -fd); return 0; }
    Elf64_Ehdr eh; Elf64_Phdr ph[16];
    if (lx_fd_pread(fd, &eh, sizeof eh, 0) != sizeof eh || memcmp(eh.e_ident, ELFMAG, 4) || eh.e_machine != EM_AARCH64 ||
        eh.e_type != ET_DYN || eh.e_phnum > 16 ||
        lx_fd_pread(fd, ph, eh.e_phnum * sizeof *ph, eh.e_phoff) != (long)(eh.e_phnum * sizeof *ph)) {
        lx_logf("elf: %s is no position-independent aarch64 program\n", path);
        sys(LX_close, fd, 0, 0, 0, 0, 0);
        return 0;
    }
    uintptr_t end = 0, base = 0;
    for (int i = 0; i < eh.e_phnum; i++) if (ph[i].p_type == PT_LOAD) end = ph[i].p_vaddr + ph[i].p_memsz;
    end = (end + PG - 1) & ~(PG - 1);
    int ok = 1;
    im->interp[0] = 0;
    for (int i = 0; i < eh.e_phnum && ok; i++) {
        if (ph[i].p_type == PT_INTERP) {
            size_t n = ph[i].p_filesz < sizeof im->interp ? ph[i].p_filesz : sizeof im->interp - 1;
            lx_fd_pread(fd, im->interp, n, ph[i].p_offset);
            im->interp[n] = 0;
        }
        if (ph[i].p_type != PT_LOAD) continue;
        uintptr_t lo = ph[i].p_vaddr & ~(PG - 1), fe = ph[i].p_vaddr + ph[i].p_filesz, me = ph[i].p_vaddr + ph[i].p_memsz;
        int prot = (ph[i].p_flags & PF_R ? 1 : 0) | (ph[i].p_flags & PF_W ? 2 : 0) | (ph[i].p_flags & PF_X ? 4 : 0);
        if (!base) {   // the first segment maps the whole span, the others go into it, like ld.so does it
            long a = sys(LX_mmap, 0, end - lo, prot, LX_MAP_PRIVATE | LX_MAP_DENYWRITE, fd, ph[i].p_offset & ~(PG - 1));
            if (a < 0) { ok = 0; break; }
            base = a - lo;
            im->phdr = base + eh.e_phoff;
        } else if (sys(LX_mmap, base + lo, fe - lo, prot, LX_MAP_PRIVATE | LX_MAP_FIXED, fd, ph[i].p_offset & ~(PG - 1)) < 0) { ok = 0; break; }
        if (me > fe && (prot & 2)) {
            uintptr_t fp = (fe + PG - 1) & ~(PG - 1);
            memset((void *)(base + fe), 0, (me < fp ? me : fp) - fe);
            if (me > fp && sys(LX_mmap, base + fp, me - fp, prot, LX_MAP_PRIVATE | LX_MAP_FIXED | LX_MAP_ANONYMOUS, -1, 0) < 0) ok = 0;
        }
    }
    sys(LX_close, fd, 0, 0, 0, 0, 0);
    im->base = base; im->entry = base + eh.e_entry; im->phnum = eh.e_phnum;
    lx_logf("elf: %s at %#lx%s\n", path, base, ok ? "" : ": could not be mapped");
    return ok;
}

// aux: room for the auxv entries that describe the images; returns the address to start at, or 0
uintptr_t lx_elf_load(const char *path, long (*aux)[2]) {
    static Image prog, interp;
    if (!map_image(path, &prog)) return 0;
    if (prog.interp[0] && !map_image(prog.interp, &interp)) return 0;
    int i = 0;
    aux[i][0] = AT_PHDR; aux[i++][1] = prog.phdr;
    aux[i][0] = AT_PHENT; aux[i++][1] = sizeof(Elf64_Phdr);
    aux[i][0] = AT_PHNUM; aux[i++][1] = prog.phnum;
    aux[i][0] = AT_BASE; aux[i++][1] = interp.base;
    aux[i][0] = AT_ENTRY; aux[i++][1] = prog.entry;
    return prog.interp[0] ? interp.entry : prog.entry;
}
