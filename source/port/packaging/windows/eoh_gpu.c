/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Graphics card detection for the launcher. Vulkan is loaded at run time, so the launcher still
 * opens (and can explain the problem) on a PC without a Vulkan driver. */
#define WIN32_LEAN_AND_MEAN
#define VK_NO_PROTOTYPES
#include "eoh_gpu.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>

static unsigned long long local_memory(const VkPhysicalDeviceMemoryProperties *m) {
    unsigned long long largest = 0;
    for (uint32_t i = 0; i < m->memoryHeapCount; ++i)
        if ((m->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && m->memoryHeaps[i].size > largest)
            largest = m->memoryHeaps[i].size;
    return largest;
}
/* vk_instance.cpp's order: 1 when a should be picked before b. */
static int before(const EohGpu *a, const EohGpu *b) {
    const int a13 = eoh_gpu_usable(a), b13 = eoh_gpu_usable(b);
    if (a13 != b13) return a13;
    if (a->discrete != b->discrete) return a->discrete;
    if (a->cpu != b->cpu) return !a->cpu;
    return a->memory > b->memory;
}
static void driver_text(const VkPhysicalDeviceProperties *p, wchar_t *out, size_t size) {
    const uint32_t v = p->driverVersion;
    if (p->vendorID == 0x10de)  /* NVIDIA: 10.8.8.6 bits */
        swprintf(out, size, L"%u.%02u", (v >> 22) & 0x3ff, (v >> 14) & 0xff);
    else if (p->vendorID == 0x8086)  /* Intel on Windows: 18.14 bits */
        swprintf(out, size, L"%u.%u", v >> 14, v & 0x3fff);
    else
        swprintf(out, size, L"%u.%u.%u", VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v));
}

int eoh_gpus(EohGpu *gpus, int max, int *chosen) {
    *chosen = -1;
    HMODULE vulkan = LoadLibraryW(L"vulkan-1.dll");
    if (!vulkan) return -1;
    int count = -1;
    PFN_vkGetInstanceProcAddr get = (PFN_vkGetInstanceProcAddr)(void (*)(void))GetProcAddress(vulkan, "vkGetInstanceProcAddr");
    PFN_vkCreateInstance create = get ? (PFN_vkCreateInstance)get(NULL, "vkCreateInstance") : NULL;
    VkInstance instance = VK_NULL_HANDLE;
    const VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "Eyes of Heaven launcher", 1, NULL, 0,
                                   VK_API_VERSION_1_1};
    const VkInstanceCreateInfo info = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL};
    if (create && create(&info, NULL, &instance) == VK_SUCCESS) {
        PFN_vkEnumeratePhysicalDevices list = (PFN_vkEnumeratePhysicalDevices)get(instance, "vkEnumeratePhysicalDevices");
        PFN_vkGetPhysicalDeviceProperties props = (PFN_vkGetPhysicalDeviceProperties)get(instance, "vkGetPhysicalDeviceProperties");
        PFN_vkGetPhysicalDeviceMemoryProperties memory =
            (PFN_vkGetPhysicalDeviceMemoryProperties)get(instance, "vkGetPhysicalDeviceMemoryProperties");
        PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)get(instance, "vkDestroyInstance");
        VkPhysicalDevice devices[EOH_GPU_MAX];
        uint32_t n = EOH_GPU_MAX;
        if (list && props && memory) {
            const VkResult r = list(instance, &n, devices);
            if (r == VK_SUCCESS || r == VK_INCOMPLETE) {
                count = 0;
                for (uint32_t i = 0; i < n && count < max; ++i) {
                    VkPhysicalDeviceProperties p;
                    VkPhysicalDeviceMemoryProperties m;
                    props(devices[i], &p);
                    memory(devices[i], &m);
                    EohGpu *g = &gpus[count++];
                    memset(g, 0, sizeof *g);
                    MultiByteToWideChar(CP_UTF8, 0, p.deviceName, -1, g->name, 256);
                    driver_text(&p, g->driver, 64);
                    g->vendor = p.vendorID;
                    g->device = p.deviceID;
                    g->api = p.apiVersion;
                    g->discrete = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
                    g->cpu = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
                    g->memory = local_memory(&m);
                    if (*chosen < 0 || before(g, &gpus[*chosen])) *chosen = count - 1;
                }
            }
        }
        if (destroy) destroy(instance, NULL);
    }
    FreeLibrary(vulkan);
    return count;
}

int eoh_gpu_usable(const EohGpu *gpu) { return gpu->api >= VK_API_VERSION_1_3; }
int eoh_gpu_has_dlss(const EohGpu *gpu) { return gpu->vendor == 0x10de && wcsstr(gpu->name, L"RTX") != NULL; }
int eoh_gpu_is_rdna4(const EohGpu *gpu) { return gpu->vendor == 0x1002 && wcsstr(gpu->name, L"RX 90") != NULL; }
const wchar_t *eoh_gpu_vendor(const EohGpu *gpu) {
    switch (gpu->vendor) {
    case 0x10de: return L"NVIDIA";
    case 0x1002: return L"AMD";
    case 0x8086: return L"Intel";
    default: return L"other";
    }
}
