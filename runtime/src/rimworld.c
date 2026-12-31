// What this runtime does for RimWorld alone.
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "lx.h"
#include "lx_thread.h"

// CoreCLR maps compiled code twice, and asks for a new writable view for every piece it writes. Here one permanent view exists
// at a constant distance, so the function that makes a view returns pRX + distance and the one that takes it away does nothing.
static void patch_coreclr(int fd, uint8_t *img, uintptr_t va, int64_t off, size_t len) {
    static const char *const fn[2] = { "_ZN19ExecutableAllocator5MapRWEPvmNS_16CacheableMappingE", "_ZN19ExecutableAllocator7UnmapRWEPv" };
    struct { uint32_t code[4]; uint64_t distance; } map = { { 0x58000090, 0x8b100020, 0xd65f03c0, 0xd503201f }, lx_code_rw() };   // ldr x16, .+16; add x0, x1, x16; ret; nop
    int64_t at[2];
    if (lx_elf_sym(fd, fn, at, 2) != 2 || at[0] < off || at[1] < off || at[0] + sizeof map > off + len || at[1] + 4 > off + len) lx_fatal("this libcoreclr.so is not the one of RimWorld 1.7\n");
    memcpy(img + (at[0] - off), &map, sizeof map);
    *(uint32_t *)(img + (at[1] - off)) = 0xd65f03c0;   // ret
    lx_logf("rimworld: CoreCLR's double mapping replaced at %#lx and %#lx\n", va + (at[0] - off), va + (at[1] - off));
}

// The JIT's instruction table: "mrs x0, cntvct_el0" and "mrs x0, cntvctss_el0", which Horizon forbids, become cntpct_el0
static void patch_jit(uint8_t *img, size_t len) {
    static const uint32_t from[2] = { 0xd53be040, 0xd53be0c0 }, to[2] = { 0xd53be020, 0xd53be020 };
    uint8_t *p = memmem(img, len, from, sizeof from);
    if (!p) lx_fatal("this libclrjit.so is not the one of RimWorld 1.7\n");
    memcpy(p, to, sizeof to);
}

// The program has nothing of the game in it: that is the player's own copy, in the folder "game".
void lx_app_init(void) {
    static const char *const need[] = { "RimWorld.dll", "RimWorld.runtimeconfig.json", "Assembly-CSharp.dll", "libcoreclr.so", "Data/Core" };
    char p[256], q[256], b[4096];
    for (int i = 0; i < 5; i++) {
        snprintf(p, sizeof p, LX_ROOT "/game/%s", need[i]);
        if (access(p, F_OK)) lx_fatal("The files of RimWorld are missing: there is no %s.\n\n"
            "Copy the Linux ARM64 build of RimWorld 1.7, from your own copy of the game, into this folder of the SD card:\n\n/switch/rimworld-nx/game\n\n"
            "How to get it from Steam: github.com/etonedemid/rimworld-nx\n", need[i]);
    }
    FILE *f = fopen(LX_ROOT "/game/libcoreclr.so", "rb");
    if (!f || fread(b, 1, 20, f) < 20 || b[18] != (char)183) lx_fatal("The files in /switch/rimworld-nx/game are from RimWorld for PC. The Switch needs the Linux ARM64 build.\n\n"
        "How to get it from Steam: github.com/etonedemid/rimworld-nx\n");
    fclose(f);
    static const char *const folders[] = { "home/.config", "saves", "saves/Config", "game/Mods" }, *const settings[] = { "Prefs.xml", "NxControls.txt" };
    for (int i = 0; i < 4; i++) { snprintf(p, sizeof p, LX_ROOT "/%s", folders[i]); mkdir(p, 0777); }
    for (int i = 0; i < 2; i++) {   // the first settings
        snprintf(p, sizeof p, "romfs:/nx/%s", settings[i]); snprintf(q, sizeof q, LX_ROOT "/saves/Config/%s", settings[i]);
        FILE *in = access(q, F_OK) ? fopen(p, "rb") : NULL, *out = in ? fopen(q, "wb") : NULL;
        if (out) { fwrite(b, 1, fread(b, 1, sizeof b, in), out); fclose(out); }
        if (in) fclose(in);
    }
}

void lx_app_image(const char *name, int fd, uint8_t *img, uintptr_t va, int64_t off, size_t len, int exec) {
    if (exec && !strcmp(name, "libcoreclr.so")) patch_coreclr(fd, img, va, off, len);
    if (!off && !strcmp(name, "libclrjit.so")) patch_jit(img, len);
}

int nx_pad(void *state);   // src/nx_pad.c, called by guest/NxInput.cs
int nx_keyboard(const char *initial, char *out, size_t size);
void *lx_host_symbol(const char *name) {
    if (!strcmp(name, "nx_pad")) return nx_pad;
    if (!strcmp(name, "nx_keyboard")) return nx_keyboard;
    void *audio = lx_audio_symbol(name);
    if (audio) return audio;
    return lx_vk_symbol ? lx_vk_symbol(name) : NULL;
}
