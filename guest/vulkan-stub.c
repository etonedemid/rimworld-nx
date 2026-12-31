// libvulkan.so.1 for the guest. The driver is in the NRO (Mesa NVK); system call 0x4c58 turns a name into the address of a
// function there, and calls go straight to it. Only what the game and libVulkanEx.so import by name is here, everything else
// goes through vkGetInstanceProcAddr and vkGetDeviceProcAddr.
// build: aarch64-linux-gnu-gcc -O2 -shared -fPIC -Wl,-soname,libvulkan.so.1 -o libvulkan.so.1 vulkan-stub.c
#include <unistd.h>
#define EACH(X) X(0, vkGetInstanceProcAddr) X(1, vkCreateInstance) X(2, vkEnumerateInstanceExtensionProperties) X(3, vkEnumerateInstanceLayerProperties) \
    X(4, vkEnumerateInstanceVersion) X(5, vkDestroyBuffer) X(6, vkDestroyBufferView) X(7, vkDestroyImage) X(8, vkDestroyImageView)
__attribute__((visibility("hidden"))) void *lx_host[9];
#define STUB(i, name) __asm__(".text\n.global " #name "\n.type " #name ", %function\n" #name ":\n adrp x16, lx_host + 8*" #i "\n ldr x16, [x16, #:lo12:(lx_host + 8*" #i ")]\n br x16\n");
EACH(STUB)
__attribute__((constructor)) static void init(void) {
#define GET(i, name) lx_host[i] = (void *)syscall(0x4c58, #name);
    EACH(GET)
}
