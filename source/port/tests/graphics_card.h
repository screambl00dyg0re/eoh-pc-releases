// SPDX-License-Identifier: GPL-2.0-or-later
// Include after vk_instance.h.
#pragma once

// Whether Vulkan finds a graphics card. Build servers have none: only the fake driver is tested there.
static bool HasGraphicsCard() {
    vk::detail::DynamicLoader loader;
    if (!loader.success()) return false;
    const auto get_proc = loader.getProcAddress<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr");
    if (!get_proc) return false;
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(get_proc(nullptr, "vkCreateInstance"));
    const VkInstanceCreateInfo info{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    VkInstance instance{};
    if (!create || create(&info, nullptr, &instance) != VK_SUCCESS) return false;
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        get_proc(instance, "vkEnumeratePhysicalDevices"));
    const auto destroy =
        reinterpret_cast<PFN_vkDestroyInstance>(get_proc(instance, "vkDestroyInstance"));
    u32 count = 0;
    const bool found = enumerate(instance, &count, nullptr) == VK_SUCCESS && count > 0;
    destroy(instance, nullptr);
    return found;
}
