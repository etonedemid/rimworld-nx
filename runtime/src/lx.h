// lxnx: a Linux (aarch64, asm-generic) syscall personality on top of libnx, for a guest program linked against musl.
// Everything here is Horizon-side code (newlib); Linux ABI values are spelled out because <linux/*> can't coexist with newlib.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <switch.h>

// --- syscall numbers (asm-generic, aarch64) ---
enum {
    LX_eventfd2 = 19, LX_epoll_create1 = 20, LX_epoll_ctl = 21, LX_epoll_pwait = 22, LX_getcwd = 17, LX_fcntl = 25, LX_ioctl = 29, LX_mkdirat = 34, LX_unlinkat = 35, LX_renameat = 38,
    LX_statfs = 43, LX_fstatfs = 44, LX_ftruncate = 46, LX_faccessat = 48, LX_chdir = 49, LX_fchmod = 52, LX_fchmodat = 53, LX_fchownat = 54, LX_fchown = 55,
    LX_openat = 56, LX_close = 57, LX_pipe2 = 59, LX_getdents64 = 61, LX_lseek = 62, LX_read = 63, LX_write = 64,
    LX_readv = 65, LX_writev = 66, LX_pread64 = 67, LX_pwrite64 = 68, LX_pselect6 = 72, LX_ppoll = 73, LX_readlinkat = 78,
    LX_newfstatat = 79, LX_fstat = 80, LX_fsync = 82, LX_fdatasync = 83, LX_utimensat = 88,
    LX_exit = 93, LX_exit_group = 94, LX_set_tid_address = 96, LX_futex = 98, LX_set_robust_list = 99, LX_nanosleep = 101,
    LX_clock_gettime = 113, LX_clock_getres = 114, LX_clock_nanosleep = 115, LX_sched_setaffinity = 122,
    LX_sched_getaffinity = 123, LX_sched_yield = 124, LX_kill = 129, LX_tkill = 130, LX_tgkill = 131,
    LX_sigaltstack = 132, LX_rt_sigaction = 134, LX_rt_sigprocmask = 135, LX_times = 153, LX_uname = 160,
    LX_getrlimit = 163, LX_getrusage = 165, LX_umask = 166, LX_prctl = 167, LX_gettimeofday = 169,
    LX_getpid = 172, LX_getppid = 173, LX_getuid = 174, LX_geteuid = 175, LX_getgid = 176, LX_getegid = 177,
    LX_gettid = 178, LX_sysinfo = 179, LX_socket = 198, LX_brk = 214, LX_munmap = 215, LX_mremap = 216,
    LX_mmap = 222, LX_mprotect = 226, LX_msync = 227, LX_mlock = 228, LX_madvise = 233, LX_prlimit64 = 261,
    LX_renameat2 = 276, LX_getrandom = 278, LX_membarrier = 283, LX_statx = 291, LX_rseq = 293,
    LX_dup = 23, LX_dup3 = 24, LX_mincore = 232,
    LX_clone = 220, LX_rt_sigreturn = 139, LX_memfd_create = 279, LX_clone3 = 435,
};

// --- errno (asm-generic) ---
enum {
    LX_EPERM = 1, LX_ENOENT = 2, LX_EINTR = 4, LX_EIO = 5, LX_EBADF = 9, LX_EAGAIN = 11, LX_ENOMEM = 12,
    LX_EACCES = 13, LX_EFAULT = 14, LX_EEXIST = 17, LX_ENOTDIR = 20, LX_EISDIR = 21, LX_EINVAL = 22,
    LX_EMFILE = 24, LX_ENOTTY = 25, LX_ENOSPC = 28, LX_ESPIPE = 29, LX_ERANGE = 34, LX_ENOSYS = 38,
    LX_ENOTEMPTY = 39, LX_ETIMEDOUT = 110, LX_EAFNOSUPPORT = 97, LX_EOPNOTSUPP = 95,
};

// --- flags ---
#define LX_O_ACCMODE 03
#define LX_O_CREAT 0100
#define LX_O_EXCL 0200
#define LX_O_TRUNC 01000
#define LX_O_APPEND 02000
#define LX_O_NONBLOCK 04000
#define LX_O_DIRECTORY 040000
#define LX_O_CLOEXEC 02000000
#define LX_AT_FDCWD (-100)
#define LX_AT_REMOVEDIR 0x200
#define LX_AT_SYMLINK_NOFOLLOW 0x100
#define LX_AT_EMPTY_PATH 0x1000

#define LX_PROT_NONE 0
#define LX_MAP_SHARED 0x01
#define LX_MAP_PRIVATE 0x02
#define LX_MAP_FIXED 0x10
#define LX_MAP_ANONYMOUS 0x20
#define LX_MAP_DENYWRITE 0x800
#define LX_MAP_NORESERVE 0x4000
#define LX_MAP_STACK 0x20000
#define LX_MAP_FIXED_NOREPLACE 0x100000
#define LX_MREMAP_MAYMOVE 1
#define LX_MADV_DONTNEED 4

#define LX_FUTEX_WAIT 0
#define LX_FUTEX_WAKE 1
#define LX_FUTEX_REQUEUE 3
#define LX_FUTEX_CMP_REQUEUE 4
#define LX_FUTEX_WAIT_BITSET 9
#define LX_FUTEX_WAKE_BITSET 10
#define LX_FUTEX_CMD_MASK 0x7f  // strips PRIVATE (128) and CLOCK_REALTIME (256)

#define LX_CLONE_THREAD 0x00010000
#define LX_CLONE_SETTLS 0x00080000
#define LX_CLONE_PARENT_SETTID 0x00100000
#define LX_CLONE_CHILD_CLEARTID 0x00200000

#define LX_S_IFDIR 0040000
#define LX_S_IFREG 0100000

// aarch64 generic struct stat (128 bytes)
struct lx_stat {
    uint64_t st_dev, st_ino;
    uint32_t st_mode, st_nlink, st_uid, st_gid;
    uint64_t st_rdev, __pad1;
    int64_t st_size;
    int32_t st_blksize, __pad2;
    int64_t st_blocks;
    int64_t st_atime_sec, st_atime_nsec, st_mtime_sec, st_mtime_nsec, st_ctime_sec, st_ctime_nsec;
    uint32_t unused_[2];
};

struct lx_timespec { int64_t tv_sec, tv_nsec; };

// --- shared state / helpers ---
#ifndef LX_ROOT
#define LX_ROOT "sdmc:/lxnx"         // Linux "/" lives here on the SD card (per app: make ROOT=...)
#endif
#ifndef LX_MAIN_STACK
#define LX_MAIN_STACK (8u << 20)      // the guest's main thread stack
#endif
#ifndef LX_HOST_HEAP
#define LX_HOST_HEAP (384ul << 20)    // left for the Horizon side (libnx, Mesa); all other memory is the guest's pool
#endif
#define LX_BRK_MAX (1ul << 30)
#define LX_CODE_SIZE (1ul << 30)      // what CoreCLR reserves for code

extern FILE *lx_log;
void lx_logf(const char *fmt, ...);
void lx_log_write(const void *buf, size_t n);
void lx_log_flush(void);
_Noreturn void lx_fatal(const char *fmt, ...);

long lx_sys_mem(long n, long a, long b, long c, long d, long e, long f, int *handled);
long lx_sys_fs(long n, long a, long b, long c, long d, long e, long f, int *handled);
long lx_sys_thread(long n, long a, long b, long c, long d, long e, long f, int *handled);

long __lx_syscall(long n, long a, long b, long c, long d, long e, long f);

// the guest's registers while it is in a system call or a signal is being delivered (offsets: lx_svc.S)
typedef struct {
    uint64_t x[31], sp, pc, nzcv, fpsr, fpcr;
    uint64_t how, pad;          // how lx_resume goes on: see there
    __uint128_t v[32];
} LxFrame;
enum { LX_BY_STUB, LX_BY_JUMP, LX_EXACT };
_Noreturn void lx_resume(LxFrame *f);
_Noreturn void lx_enter_guest(uintptr_t entry, uintptr_t sp);
long lx_clone(LxFrame *f);
void lx_signals(LxFrame *f);    // deliver what is pending; f is where the thread goes on
void lx_sigreturn(LxFrame *f);

// files, memory and programs
long lx_fd_pread(int fd, void *buf, size_t n, int64_t off);
int lx_fd_is_memfd(int fd);
const char *lx_fd_path(int fd);
int lx_fd_again(int fd);
void lx_card_path(const char *root, const char *lp, char *out, size_t cap, int look);
int lx_card_rename(const char *from, const char *to);
typedef struct {
    size_t code, code_end;      // where instructions are, from the start of the mapping
    size_t end, room;           // where the segment's contents end, and the space up to the next segment
    size_t first;               // where the first segment ends, if the mapping starts with it
} LxText;
int lx_elf_text(int fd, int64_t off, size_t len, LxText *t);
int lx_patch_code(uint8_t *img, uintptr_t va, const LxText *t);
uintptr_t lx_elf_load(const char *path, long (*aux)[2]);
void lx_mem_init(size_t pool);
void lx_mem_stats(char *out, size_t cap);
void lx_mem_usage(size_t *total, size_t *avail);
enum { LX_READING, LX_WRITING, LX_RUNNING };
int lx_mem_fault(uintptr_t a, int why);
int lx_mem_there(const void *p, size_t n);
void lx_mem_touch(const void *p, size_t n);
extern int lx_lazy_files;
size_t lx_proc_maps(char *buf, size_t cap);
extern const char *lx_exe;      // /proc/self/exe

// main thread stack bounds
extern uintptr_t lx_main_stack_lo, lx_main_stack_hi;
// lx_main.c: leave the guest (exit_group from any thread)
_Noreturn void lx_exit_process(int code);

// --- optional, supplied by the application (APP= in the Makefile) ---
// runs on the Horizon side before the guest starts: create folders and default settings, start services
__attribute__((weak)) void lx_app_init(void);
// "NAME=value" strings added to the guest's environment, NULL at the end
__attribute__((weak)) extern const char *const lx_app_env[];
// called for every piece of a library that is mapped, before anything uses it: img is a writable view of [va, va + len)
__attribute__((weak)) void lx_app_image(const char *name, int fd, uint8_t *img, uintptr_t va, int64_t off, size_t len, int exec);
int lx_elf_sym(int fd, const char *const *names, int64_t *file_off, int n);   // file offsets of functions, from .symtab
#define LX_HOST_SYMBOL 0x4c58   // a system call of our own: the address of a function on the Horizon side, by name
void *lx_audio_symbol(const char *name);                         // src/lx_audio.c
__attribute__((weak)) void *lx_host_symbol(const char *name);
__attribute__((weak)) void *lx_vk_symbol(const char *name);     // src/vk/vulkan.c
