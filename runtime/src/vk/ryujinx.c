// What NVK needs to run in Ryujinx, with @emulator in args.txt. Linked in with -Wl,--wrap (Makefile).
//
// - It gives a fixed reservation of GPU address space the wrong address (the start of the free range it lies in), and the
//   mappings inside it then fail. So everything is reserved once and single reservations do nothing.
// - Its GPU misreads some of NVK's commands: copies land in the wrong memory. With @nogpu nothing is given to the GPU and every
//   fence counts as passed: the screen stays black, everything else runs.
#include <switch.h>
extern int lx_emulator;
Result __real_nvAddressSpaceCreate(NvAddressSpace *a, u32 page_size);
Result __real_nvAddressSpaceAllocFixed(NvAddressSpace *a, bool sparse, u64 size, iova_t iova);
Result __real_nvAddressSpaceFree(NvAddressSpace *a, iova_t iova, u64 size);

Result __wrap_nvAddressSpaceCreate(NvAddressSpace *a, u32 page_size) {
    Result rc = __real_nvAddressSpaceCreate(a, page_size);
    u64 at;
    if (lx_emulator && R_SUCCEEDED(rc)) rc = nvioctlNvhostAsGpu_AllocSpace(a->fd, 0x200000, 0x10000, NvAllocSpaceFlags_FixedOffset, 0x10000, &at);
    return rc;
}
Result __wrap_nvAddressSpaceAllocFixed(NvAddressSpace *a, bool sparse, u64 size, iova_t iova) { return lx_emulator ? 0 : __real_nvAddressSpaceAllocFixed(a, sparse, size, iova); }
Result __wrap_nvAddressSpaceFree(NvAddressSpace *a, iova_t iova, u64 size) { return lx_emulator ? 0 : __real_nvAddressSpaceFree(a, iova, size); }

Result __real_nvioctlChannel_SubmitGpfifo(u32 fd, nvioctl_gpfifo_entry *in, u32 n, u32 flags, nvioctl_fence *fence);
Result __real_nvioctlChannel_KickoffPb(u32 fd, nvioctl_gpfifo_entry *in, u32 n, u32 flags, nvioctl_fence *fence);
Result __real_nvFenceWait(NvFence *f, s32 timeout_us);
Result __real_nwindowQueueBuffer(NWindow *w, s32 slot, const NvMultiFence *fence);

static Result skip(nvioctl_fence *fence) {
    static u32 value;
    fence->value = __atomic_add_fetch(&value, fence->value, __ATOMIC_SEQ_CST);
    return 0;
}
Result __wrap_nvioctlChannel_SubmitGpfifo(u32 fd, nvioctl_gpfifo_entry *in, u32 n, u32 flags, nvioctl_fence *fence) {
    return lx_emulator == 2 ? skip(fence) : __real_nvioctlChannel_SubmitGpfifo(fd, in, n, flags, fence);
}
Result __wrap_nvioctlChannel_KickoffPb(u32 fd, nvioctl_gpfifo_entry *in, u32 n, u32 flags, nvioctl_fence *fence) {
    return lx_emulator == 2 ? skip(fence) : __real_nvioctlChannel_KickoffPb(fd, in, n, flags, fence);
}
Result __wrap_nvFenceWait(NvFence *f, s32 timeout_us) { return lx_emulator == 2 ? 0 : __real_nvFenceWait(f, timeout_us); }
void lx_fps_frame(NWindow *w);
Result __wrap_nwindowQueueBuffer(NWindow *w, s32 slot, const NvMultiFence *fence) {
    static const NvMultiFence none;
    lx_fps_frame(w);
    return __real_nwindowQueueBuffer(w, slot, lx_emulator == 2 ? &none : fence);
}
