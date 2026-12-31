// The frame rate for overlays (Status Monitor and its relatives). They read it from a page of memory that SaltyNX shares. SaltyNX's own
// counter is never loaded into homebrew, so the program writes its numbers there itself. Without SaltyNX nothing happens.
// Worked out in mirrorsedge-nx, sdk/src/ui/switch_saltynx.cpp.
#include <string.h>
#include <switch.h>
#include "lx.h"

typedef struct { u16 width, height, calls; } __attribute__((packed)) Calls;
typedef struct {   // SaltyNX's NxFpsSharedBlock
    u32 magic; u8 fps; float average; u8 active, locked, mode, zero_sync, patched, api; u32 ticks[10];
    u8 buffers[4], display_sync; Calls render[8], viewport[8];
    u8 force_original, no_force_60, suspend, refresh; float read_speed; u8 locked_docked; u64 frame; s8 expected;
} __attribute__((packed)) Block;
_Static_assert(sizeof(Block) == 174, "the size overlays look for");
enum { MAGIC = 0x465053, VULKAN = 3, PAGE = 0x1000 };

static Block *volatile block;
static volatile u64 frames;
static volatile u8 fps;
static u16 width, height;

// A process may hold few sessions, and libnx uses one for sm:. Returns 1 if sm: was closed to make room.
static int make_room(int try) {
    u64 limit; s64 now = 0, max = 0;
    if (R_FAILED(svcGetInfo(&limit, InfoType_ResourceLimit, INVALID_HANDLE, 0))) return 0;
    svcGetResourceLimitCurrentValue(&now, limit, LimitableResource_Sessions);
    svcGetResourceLimitLimitValue(&max, limit, LimitableResource_Sessions);
    int full = now >= max;
    if (full && envIsSyscallHinted(0x7E) && R_SUCCEEDED(svcSetResourceLimitLimitValue(limit, LimitableResource_Sessions, max + 4))) full = 0;
    svcCloseHandle(limit);
    if (!full || try < 3 || (try > 15 && try % 60)) return 0;
    smExit();
    return 1;
}

static Block *open_block(int try, Result *rc) {
    static SharedMemory shm;
    static u8 *page;
    Service s = {0};
    Block *b = NULL;
    int closed = make_room(try);
    *rc = svcConnectToNamedPort(&s.session, "SaltySD");
    if (closed) smInitialize();
    if (R_FAILED(*rc)) return NULL;
    Handle h;
    if (!page && R_SUCCEEDED(*rc = serviceDispatch(&s, 7, .in_send_pid = true, .out_handle_attrs = { SfOutHandleAttr_HipcCopy }, .out_handles = &h))) {
        shmemLoadRemote(&shm, h, PAGE, Perm_Rw);
        if (R_SUCCEEDED(*rc = shmemMap(&shm))) page = shmemGetAddr(&shm);
    }
    if (page) {
        for (u32 i = 0; i + sizeof(Block) <= PAGE && !b; i += 4) if (*(u32 *)(page + i) == MAGIC) b = (Block *)(page + i);
        const u64 size = sizeof(Block);
        u64 at = 0;
        if (b) memset(b, 0, sizeof *b);   // from an earlier start
        else if (R_SUCCEEDED(*rc = serviceDispatchInOut(&s, 6, size, at, .in_send_pid = true)) && at + sizeof(Block) <= PAGE) {
            memset(page + at, 0, PAGE - at);
            b = (Block *)(page + at);
        }
        if (b) b->magic = MAGIC;
    }
    const u64 zero = 0;
    serviceDispatchIn(&s, 0, zero, .in_send_pid = true);   // it serves one program at a time
    svcCloseHandle(s.session);
    return b;
}

static void every_second(void *arg) {
    (void)arg;
    u64 seen = 0, before = armGetSystemTick();
    for (int try = 0, missing = 0, said = 0;;) {
        svcSleepThread(1000000000);
        u64 now = armGetSystemTick(), n = frames;
        float average = (n - seen) * (float)armGetSystemTickFreq() / (now - before);
        fps = average < 255 ? average + 0.5f : 255;
        seen = n; before = now;
        Block *b = block;
        if (!b || b->magic != MAGIC) {
            Result rc;
            block = b = open_block(++try, &rc);
            if (!b && rc == 0xF201 && ++missing == 20) return;   // SaltyNX is not installed
            if (b && !said++) lx_logf("frame rate for overlays: on, after %d tries\n", try);
            if (!b && try == 20) lx_logf("frame rate for overlays: SaltyNX answers %#x\n", rc);
        }
        if (b) { b->fps = fps; b->average = average; b->api = VULKAN; b->active = 1; }
    }
}

void lx_fps_frame(NWindow *w) {   // for every frame that goes to the screen
    static u64 last;
    static Thread t;
    u64 now = armGetSystemTick();
    u32 x, y;
    if (!frames++ && R_SUCCEEDED(threadCreate(&t, every_second, NULL, NULL, 0x4000, 0x2C, -2))) threadStart(&t);
    if (R_SUCCEEDED(nwindowGetDimensions(w, &x, &y))) { width = x; height = y; }
    Block *b = block;
    if (b && b->magic == MAGIC && last && now != last) {
        b->ticks[frames % 10] = now - last;
        for (int i = 0; i < 10; i++) if (!b->ticks[i]) b->ticks[i] = now - last;
        b->active = 1;   // an overlay clears it and looks again 100 ms later
        b->frame = frames;
        b->render[0] = b->viewport[0] = (Calls){ width, height, fps ? fps : 1 };
    }
    last = now;
}
