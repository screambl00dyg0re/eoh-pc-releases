// SPDX-License-Identifier: GPL-2.0-or-later
// The overlay preview drawn as in the game: ImGui's Vulkan backend, into a picture of its own, read back afterwards.
// The SDL software renderer has no limit on pictures, so it could not show what happened on 2026-12-25: more pictures
// than the backend had places for, and the menu drew whatever was drawn last in their place. No window, no game.
#pragma once
#include "imgui_impl_vulkan.h"

struct VulkanTarget {
    PFN_vkGetInstanceProcAddr get = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    void* pixels = nullptr;
    uint32_t family = 0, width = 0, height = 0;
    static inline int errors = 0;

    template <typename F>
    F Fn(const char* name) const { return reinterpret_cast<F>(get(instance, name)); }
#define VK_FN(name) const auto name = Fn<PFN_##name>(#name)

    bool Memory(VkMemoryRequirements need, VkMemoryPropertyFlags flags, VkDeviceMemory& memory) const {
        VK_FN(vkGetPhysicalDeviceMemoryProperties);
        VK_FN(vkAllocateMemory);
        VkPhysicalDeviceMemoryProperties have;
        vkGetPhysicalDeviceMemoryProperties(physical, &have);
        for (uint32_t i = 0; i < have.memoryTypeCount; ++i) {
            if (!(need.memoryTypeBits >> i & 1) || (have.memoryTypes[i].propertyFlags & flags) != flags) continue;
            const VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, need.size, i};
            return vkAllocateMemory(device, &info, nullptr, &memory) == VK_SUCCESS;
        }
        return false;
    }

    // False: this PC has no Vulkan 1.3 card (a build server).
    bool Open(uint32_t w, uint32_t h) {
        width = w, height = h;
#ifdef _WIN32
        SDL_SharedObject* library = SDL_LoadObject("vulkan-1.dll");
#else
        SDL_SharedObject* library = SDL_LoadObject("libvulkan.so.1");
#endif
        get = library ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_LoadFunction(library, "vkGetInstanceProcAddr")) : nullptr;
        if (!get) return false;
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion = VK_API_VERSION_1_3;
        VkInstanceCreateInfo made{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        made.pApplicationInfo = &app;
        const char* const surfaces[] = {VK_KHR_SURFACE_EXTENSION_NAME}; // ImGui's backend looks its functions up, unused
        made.enabledExtensionCount = 1, made.ppEnabledExtensionNames = surfaces;
        if (Fn<PFN_vkCreateInstance>("vkCreateInstance")(&made, nullptr, &instance) != VK_SUCCESS) return false;
        VK_FN(vkEnumeratePhysicalDevices);
        VK_FN(vkGetPhysicalDeviceProperties);
        VK_FN(vkGetPhysicalDeviceQueueFamilyProperties);
        VkPhysicalDevice cards[8];
        uint32_t count = 8;
        if (vkEnumeratePhysicalDevices(instance, &count, cards) < 0) return false;
        for (uint32_t c = 0; c < count; ++c) { // the first separate card, else any
            VkPhysicalDeviceProperties about;
            vkGetPhysicalDeviceProperties(cards[c], &about);
            if (about.apiVersion < VK_API_VERSION_1_3) continue;
            if (!physical || about.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
                physical = cards[c];
                std::snprintf(card, sizeof(card), "%s", about.deviceName);
                if (about.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) break;
            }
        }
        if (!physical) return false;
        VkQueueFamilyProperties families[16];
        count = 16;
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
        while (family < count && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) ++family;
        if (family == count) return false;
        const float first = 1.0f;
        VkDeviceQueueCreateInfo queues{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queues.queueFamilyIndex = family, queues.queueCount = 1, queues.pQueuePriorities = &first;
        VkPhysicalDeviceVulkan13Features features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        features.dynamicRendering = VK_TRUE;
        VkDeviceCreateInfo wants{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &features};
        wants.queueCreateInfoCount = 1, wants.pQueueCreateInfos = &queues;
        if (Fn<PFN_vkCreateDevice>("vkCreateDevice")(physical, &wants, nullptr, &device) != VK_SUCCESS) return false;
        Fn<PFN_vkGetDeviceQueue>("vkGetDeviceQueue")(device, family, 0, &queue);

        const VkCommandPoolCreateInfo pools{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family};
        const VkFenceCreateInfo fences{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        if (Fn<PFN_vkCreateCommandPool>("vkCreateCommandPool")(device, &pools, nullptr, &pool) != VK_SUCCESS ||
            Fn<PFN_vkCreateFence>("vkCreateFence")(device, &fences, nullptr, &fence) != VK_SUCCESS) return false;
        const VkCommandBufferAllocateInfo one{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        if (Fn<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(device, &one, &cmd) != VK_SUCCESS) return false;

        VkImageCreateInfo picture{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        picture.imageType = VK_IMAGE_TYPE_2D, picture.format = kFormat, picture.extent = {w, h, 1};
        picture.mipLevels = picture.arrayLayers = 1, picture.samples = VK_SAMPLE_COUNT_1_BIT;
        picture.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        VkMemoryRequirements need;
        VkDeviceMemory memory;
        if (Fn<PFN_vkCreateImage>("vkCreateImage")(device, &picture, nullptr, &image) != VK_SUCCESS) return false;
        Fn<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(device, image, &need);
        if (!Memory(need, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, memory)) return false;
        Fn<PFN_vkBindImageMemory>("vkBindImageMemory")(device, image, memory, 0);
        VkImageViewCreateInfo seen{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        seen.image = image, seen.viewType = VK_IMAGE_VIEW_TYPE_2D, seen.format = kFormat;
        seen.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (Fn<PFN_vkCreateImageView>("vkCreateImageView")(device, &seen, nullptr, &view) != VK_SUCCESS) return false;
        VkBufferCreateInfo bytes{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bytes.size = VkDeviceSize(w) * h * 4, bytes.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (Fn<PFN_vkCreateBuffer>("vkCreateBuffer")(device, &bytes, nullptr, &buffer) != VK_SUCCESS) return false;
        Fn<PFN_vkGetBufferMemoryRequirements>("vkGetBufferMemoryRequirements")(device, buffer, &need);
        if (!Memory(need, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, memory)) return false;
        Fn<PFN_vkBindBufferMemory>("vkBindBufferMemory")(device, buffer, memory, 0);
        return Fn<PFN_vkMapMemory>("vkMapMemory")(device, memory, 0, VK_WHOLE_SIZE, 0, &pixels) == VK_SUCCESS;
    }

    // `slots`: how many pictures the backend has places for, the game's own number unless a test asks for another.
    bool StartImGui(uint32_t slots) {
        const bool found = ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_3, [](const char* name, void* user) {
            const auto* self = static_cast<const VulkanTarget*>(user);
            return self->get(self->instance, name);
        }, this);
        if (!found) return false;
        ImGui_ImplVulkan_InitInfo info{};
        info.ApiVersion = VK_API_VERSION_1_3;
        info.Instance = instance, info.PhysicalDevice = physical, info.Device = device;
        info.QueueFamily = family, info.Queue = queue;
        info.DescriptorPoolSize = slots;
        info.MinImageCount = info.ImageCount = 2;
        info.UseDynamicRendering = true;
        static const VkFormat format = kFormat;
        info.PipelineInfoMain.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
        info.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
        info.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &format;
        info.CheckVkResultFn = [](VkResult err) { if (err != VK_SUCCESS) ++errors; };
        return ImGui_ImplVulkan_Init(&info);
    }

    void Draw(ImDrawData* data) {
        VK_FN(vkCmdPipelineBarrier);
        const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        Fn<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer")(cmd, &begin);
        VkImageMemoryBarrier turn{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        turn.srcAccessMask = 0, turn.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        turn.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, turn.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        turn.srcQueueFamilyIndex = turn.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        turn.image = image, turn.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &turn);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = view, color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color.clearValue.color = {{0.14f, 0.11f, 0.13f, 1.0f}};
        VkRenderingInfo area{VK_STRUCTURE_TYPE_RENDERING_INFO};
        area.renderArea = {{0, 0}, {width, height}}, area.layerCount = 1;
        area.colorAttachmentCount = 1, area.pColorAttachments = &color;
        Fn<PFN_vkCmdBeginRendering>("vkCmdBeginRendering")(cmd, &area);
        ImGui_ImplVulkan_RenderDrawData(data, cmd);
        Fn<PFN_vkCmdEndRendering>("vkCmdEndRendering")(cmd);
        turn.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, turn.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        turn.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, turn.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &turn);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, copy.imageExtent = {width, height, 1};
        Fn<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy);
        Fn<PFN_vkEndCommandBuffer>("vkEndCommandBuffer")(cmd);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1, submit.pCommandBuffers = &cmd;
        if (Fn<PFN_vkQueueSubmit>("vkQueueSubmit")(queue, 1, &submit, fence) != VK_SUCCESS) ++errors;
        if (Fn<PFN_vkWaitForFences>("vkWaitForFences")(device, 1, &fence, VK_TRUE, 5'000'000'000ull) != VK_SUCCESS) ++errors;
        Fn<PFN_vkResetFences>("vkResetFences")(device, 1, &fence);
    }

    void CopyTo(SDL_Surface* surface) const {
        for (uint32_t y = 0; y < height; ++y)
            std::memcpy(static_cast<char*>(surface->pixels) + size_t(y) * surface->pitch, static_cast<const char*>(pixels) + size_t(y) * width * 4, size_t(width) * 4);
    }

#undef VK_FN
    static constexpr VkFormat kFormat = VK_FORMAT_B8G8R8A8_UNORM; // the surface's own order
    char card[256] = "";
};
