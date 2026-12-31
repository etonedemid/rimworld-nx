// The game's Vulkan: Mesa NVK, linked into the NRO. The engine runs with its offscreen window backend and asks for a headless
// surface; it gets the console's screen instead. guest/vulkan-stub.c is the other side.
#define VK_USE_PLATFORM_VI_NN
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "lx.h"
#include "lx_thread.h"

static PFN_vkVoidFunction gipa(VkInstance inst, const char *name);
// with @nogpu no GPU writes the results: the time, 50 ms later for each query
static VkResult no_query_results(VkDevice dev, VkQueryPool pool, uint32_t first, uint32_t n, size_t size, void *data, VkDeviceSize stride, VkQueryResultFlags flags) {
    (void)dev; (void)pool; (void)size;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t t = armTicksToNs(armGetSystemTick()) + (first + i) * 50000000ull, avail = 1;
        char *p = (char *)data + i * stride;
        size_t w = flags & VK_QUERY_RESULT_64_BIT ? 8 : 4;
        memcpy(p, &t, w);
        if (flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) memcpy(p + w, &avail, w);
    }
    return VK_SUCCESS;
}
static PFN_vkVoidFunction gdpa(VkDevice dev, const char *name) {
    if (lx_emulator == 2 && !strcmp(name, "vkGetQueryPoolResults")) return (PFN_vkVoidFunction)no_query_results;
    return vkGetDeviceProcAddr(dev, name);
}

static VkResult enumerate_extensions(const char *layer, uint32_t *n, VkExtensionProperties *p) {
    VkResult r = vkEnumerateInstanceExtensionProperties(layer, n, p);
    for (uint32_t i = 0; p && i < *n; i++) if (!strcmp(p[i].extensionName, VK_NN_VI_SURFACE_EXTENSION_NAME)) strcpy(p[i].extensionName, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME);
    return r;
}
static VkResult enumerate_layers(uint32_t *n, VkLayerProperties *p) { (void)p; *n = 0; return VK_SUCCESS; }

static VkResult create_instance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a, VkInstance *out) {
    VkInstanceCreateInfo c = *ci;
    const char *ext[64];
    if (c.enabledExtensionCount > 64) return VK_ERROR_EXTENSION_NOT_PRESENT;
    for (uint32_t i = 0; i < c.enabledExtensionCount; i++) ext[i] = strcmp(ci->ppEnabledExtensionNames[i], VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME) ? ci->ppEnabledExtensionNames[i] : VK_NN_VI_SURFACE_EXTENSION_NAME;
    c.ppEnabledExtensionNames = ext;
    c.enabledLayerCount = 0;
    if (lx_emulator == 2) setenv("NVK_SWITCH_MAPPED_COMPLETION", "false", 1);   // counters that only a GPU would write
    VkResult r = vkCreateInstance(&c, a, out);
    lx_logf("vulkan: vkCreateInstance = %d\n", r);
    return r;
}
static VkResult create_surface(VkInstance inst, const void *ci, const VkAllocationCallbacks *a, VkSurfaceKHR *out) {
    (void)ci;
    VkViSurfaceCreateInfoNN c = { .sType = VK_STRUCTURE_TYPE_VI_SURFACE_CREATE_INFO_NN, .window = nwindowGetDefault() };
    VkResult r = vkCreateViSurfaceNN(inst, &c, a, out);
    lx_logf("vulkan: surface on the console's window = %d\n", r);
    return r;
}

// NVK takes 75 % of the whole process's memory for its heap and knows no budget. All its memory comes from this side's malloc.
static size_t heap_size(size_t *used) {
    extern char *fake_heap_start, *fake_heap_end;
    struct mallinfo mi = mallinfo();
    *used = mi.uordblks;
    return fake_heap_end - fake_heap_start;
}
static void memory_properties(VkPhysicalDevice pd, VkPhysicalDeviceMemoryProperties *p) {
    size_t used;
    vkGetPhysicalDeviceMemoryProperties(pd, p);
    for (uint32_t i = 0; i < p->memoryHeapCount; i++) p->memoryHeaps[i].size = heap_size(&used);
}
static void memory_properties2(VkPhysicalDevice pd, VkPhysicalDeviceMemoryProperties2 *p) {
    size_t used, size = heap_size(&used);
    vkGetPhysicalDeviceMemoryProperties2(pd, p);
    for (uint32_t i = 0; i < p->memoryProperties.memoryHeapCount; i++) p->memoryProperties.memoryHeaps[i].size = size;
    for (VkBaseOutStructure *s = p->pNext; s; s = s->pNext) {
        if (s->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT) continue;
        VkPhysicalDeviceMemoryBudgetPropertiesEXT *b = (void *)s;
        for (uint32_t i = 0; i < p->memoryProperties.memoryHeapCount; i++) { b->heapBudget[i] = size; b->heapUsage[i] = used; }
    }
}

static PFN_vkVoidFunction gipa(VkInstance inst, const char *name) {
    static const struct { const char *name; void *fn; } own[] = {
        { "vkGetInstanceProcAddr", gipa }, { "vkGetDeviceProcAddr", gdpa }, { "vkCreateInstance", create_instance },
        { "vkEnumerateInstanceExtensionProperties", enumerate_extensions }, { "vkEnumerateInstanceLayerProperties", enumerate_layers },
        { "vkCreateHeadlessSurfaceEXT", create_surface }, { "vkGetPhysicalDeviceMemoryProperties", memory_properties },
        { "vkGetPhysicalDeviceMemoryProperties2", memory_properties2 }, { "vkGetPhysicalDeviceMemoryProperties2KHR", memory_properties2 },
    };
    for (size_t i = 0; i < sizeof own / sizeof *own; i++) if (!strcmp(name, own[i].name)) return (PFN_vkVoidFunction)own[i].fn;
    return vkGetInstanceProcAddr(inst, name);
}

void *lx_vk_symbol(const char *name) {   // for the names that guest libraries import
    static const struct { const char *name; void *fn; } direct[] = {
        { "vkEnumerateInstanceVersion", vkEnumerateInstanceVersion }, { "vkDestroyBuffer", vkDestroyBuffer }, { "vkDestroyBufferView", vkDestroyBufferView },
        { "vkDestroyImage", vkDestroyImage }, { "vkDestroyImageView", vkDestroyImageView },
    };
    for (size_t i = 0; i < sizeof direct / sizeof *direct; i++) if (!strcmp(name, direct[i].name)) return direct[i].fn;
    void *p = gipa(NULL, name);
    if (!p) lx_logf("vulkan: no function %s\n", name);
    return p;
}
