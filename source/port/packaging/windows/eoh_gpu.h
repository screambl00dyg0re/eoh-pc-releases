/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef EOH_GPU_H
#define EOH_GPU_H
#include <wchar.h>

/* One Vulkan graphics card as the launcher sees it. */
typedef struct {
    wchar_t name[256];
    wchar_t driver[64];          /* driver version as the vendor writes it, e.g. 591.44 */
    unsigned vendor, device;     /* PCI ids: 0x10de NVIDIA, 0x1002 AMD, 0x8086 Intel */
    unsigned api;                /* Vulkan version the driver offers */
    int discrete, cpu;
    unsigned long long memory;   /* largest device-local heap, bytes */
} EohGpu;

enum { EOH_GPU_MAX = 8 };
/* Lists the Vulkan devices into gpus and returns how many, or -1 when Windows has no Vulkan
 * driver at all (no vulkan-1.dll or no instance). *chosen is the one the game will use (the same
 * ranking as vk_instance.cpp: Vulkan 1.3, then discrete, then not a CPU renderer, then memory). */
int eoh_gpus(EohGpu *gpus, int max, int *chosen);
/* 1 when the card can run the game (Vulkan 1.3). */
int eoh_gpu_usable(const EohGpu *gpu);
/* 1 for an NVIDIA RTX card (DLSS needs RTX tensor cores). */
int eoh_gpu_has_dlss(const EohGpu *gpu);
/* 1 for an AMD Radeon RX 9000 card (RDNA 4), where FSR 4 is AMD's own path. */
int eoh_gpu_is_rdna4(const EohGpu *gpu);
const wchar_t *eoh_gpu_vendor(const EohGpu *gpu);
#endif
