// SPDX-License-Identifier: GPL-2.0-or-later
#include "video_core/renderer_vulkan/vk_button_pictures.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#include <xxhash.h>

#include "core/memory.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/texture_cache.h"

namespace Vulkan {
namespace {
constexpr vk::ImageSubresourceRange kColor{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
constexpr vk::ImageSubresourceLayers kLayer{vk::ImageAspectFlagBits::eColor, 0, 0, 1};

/// XXH3 of the first level as the game stores it: the sheets of ui/cmn/PS4/cmn_button00 (the HUD's
/// gauge archive holds the first one again), the lock-on marker, and the Xbox buttons this port offers.
constexpr std::pair<u64, ButtonPictures::Sheet> kSheets[] = {
    {0x67b6ec440e8fc119, ButtonPictures::Buttons}, {0x1488619a24837917, ButtonPictures::Sticks},
    {0x65ff9159281b1f39, ButtonPictures::Pads},    {0xacf147cb13a8b929, ButtonPictures::Marker},
    {0x8e0df8fbe9ca9fc5, ButtonPictures::Buttons}, {0x698525b5357f0464, ButtonPictures::Buttons}, // Xbox: colour, dark
    {0x71a9b3ebcdb2103d, ButtonPictures::Sticks},  {0x0105af0329c73975, ButtonPictures::Pads},
    {0xd35dc0ce2d4d4368, ButtonPictures::Frames},
};

/// The 16-bit float of 0, or of 0.001 to 1.9.
u32 Half(float v) {
    if (v == 0) return 0;
    const u32 bits = std::bit_cast<u32>(v) + (1 << 12);
    return ((bits >> 13) - ((127 - 15) << 10)) & 0x7fff;
}

void Barrier(vk::CommandBuffer cmdbuf, vk::Image image, vk::ImageLayout from, vk::ImageLayout to) {
    const vk::ImageMemoryBarrier2 barrier{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
        .oldLayout = from,
        .newLayout = to,
        .image = image,
        .subresourceRange = kColor,
    };
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
}
} // namespace

bool ButtonPictureImages::Candidate(const VideoCore::ImageInfo& info) {
    if (info.pixel_format != vk::Format::eBc3UnormBlock && info.pixel_format != vk::Format::eBc3SrgbBlock) return false;
    if (info.resources.layers != 1 || info.resources.levels != 1) return false;
    for (const auto& [w, h] : ButtonPictures::SheetSizes) {
        if (info.size.width == u32(w) && info.size.height == u32(h)) return true;
    }
    return false;
}

u8 ButtonPictureImages::Identify(const VideoCore::ImageInfo& info) {
    const auto& level = info.mips_layout[0];
    const VAddr address = info.guest_address + level.offset;
    if (Core::Memory::Instance()->ClampRangeSize(address, level.size) != level.size) return 0;
    // The frames are 200 wide in rows of 224: only the first six 8x8-block tiles are free of leftover bytes.
    const auto bytes = info.size.width == 200 ? std::min<std::size_t>(level.size, 6 * 1024) : std::size_t(level.size);
    const u64 hash = XXH3_64bits(reinterpret_cast<const void*>(address), bytes);
    // SPARTAN_LOG_BUTTON_SHEETS=<folder>: the candidates' hashes, and their bytes as files.
    static const char* log = std::getenv("SPARTAN_LOG_BUTTON_SHEETS");
    if (log) {
        std::printf("Button sheet? %ux%u format=%s size=%u hash=0x%016llx\n", info.size.width, info.size.height, vk::to_string(info.pixel_format).c_str(), level.size, (unsigned long long)hash);
        char path[600];
        std::snprintf(path, sizeof(path), "%s/%ux%u-%016llx.bin", log, info.size.width, info.size.height, (unsigned long long)hash);
        if (std::FILE* file = std::fopen(path, "wb")) {
            std::fwrite(reinterpret_cast<const void*>(address), 1, level.size, file);
            std::fclose(file);
        }
    }
    for (const auto& [known, sheet] : kSheets) {
        if (hash == known) return u8(1 + sheet);
    }
    return 0;
}

vk::ImageView ButtonPictureImages::View(VideoCore::ImageId id, const VideoCore::Image& image,
                                        const VideoCore::ImageViewInfo& info) {
    if (!ButtonPictures::Active()) return {};
    const auto set = ButtonPictures::Current();
    if (!set) return {};
    std::scoped_lock lock{mutex};
    // ponytail: one image per sheet; the game reads each sheet in one format.
    const auto ready = [&](Slot& slot) {
        if (slot.failed || (slot.view && slot.drawn == set)) return true;
        slot.source = id;
        slot.source_uid = image.image_uid;
        slot.source_format = info.format;
        wanted.store(true, std::memory_order_release);
        return false;
    };
    auto& slot = slots[image.button_sheet - 1];
    if (set->strip && image.button_sheet == 1 + ButtonPictures::Buttons) ready(slots[ButtonPictures::Strip]);
    if (slot.failed) return {};
    if (ready(slot)) return *slot.view;
    // New keys: the old ones for this one draw rather than a flash of the controller's.
    return slot.view ? *slot.view : vk::ImageView{};
}

std::span<const u8> ButtonPictureImages::Band(VAddr address, u32 count, std::span<const u8>& places) {
    places = {};
    if (!ButtonPictures::Active()) return {};
    const std::size_t size = count * ButtonPictures::BandStride;
    if (Core::Memory::Instance()->ClampRangeSize(address, size) != size) return {};
    const int band = ButtonPictures::BandOf(reinterpret_cast<const u8*>(address), count);
    if (band < 0) return {};
    auto set = ButtonPictures::Current();
    if (!set) return {};
    if (set != band_set) {
        band_set = std::move(set);
        for (auto& points : band_points) points.clear();
        for (auto& halfs : band_places) halfs.clear();
    }
    band_copy.resize(size);
    std::memcpy(band_copy.data(), reinterpret_cast<const void*>(address), size);
    auto& points = band_points[band];
    if (points.size() != count) {
        if (band < 6) {
            points.clear();
            for (const auto& [x, y] : ButtonPictures::KeyBand(band_copy.data(), count, band, band_set->frames)) points.push_back({x, y, 0, 0});
        } else {
            points = ButtonPictures::KeyFrame(band_copy.data(), count, band, band_set->frames);
            for (const auto& p : points) band_places[band].push_back(Half(p[2]) | Half(p[3]) << 16);
        }
    }
    if (band >= 6) places = {reinterpret_cast<const u8*>(band_places[band].data()), count * 4};
    for (u32 i = 0; i < count; ++i) std::memcpy(band_copy.data() + i * ButtonPictures::BandStride, points[i].data(), 8);
    return band_copy;
}

vk::ImageView ButtonPictureImages::StripView() {
    if (!strip_draws) return {};
    const auto set = ButtonPictures::Current();
    if (!set || !set->strip) return {};
    std::scoped_lock lock{mutex};
    const auto& slot = slots[ButtonPictures::Strip];
    return slot.view && slot.drawn && slot.drawn->strip ? *slot.view : vk::ImageView{};
}

std::span<const u8> ButtonPictureImages::Strip(VAddr address, u32 count, std::span<const u8>& places) {
    if (count == ButtonPictures::DualHeat && !strip_draws) return {};
    if (!ButtonPictures::Active()) return {};
    const std::size_t size = count * ButtonPictures::BandStride;
    if (Core::Memory::Instance()->ClampRangeSize(address, size) != size) return {};
    const auto* points = reinterpret_cast<const u8*>(address);
    if (count == ButtonPictures::StripStart) {
        if (ButtonPictures::IsStripStart(points)) strip_draws = ButtonPictures::StripDraws;
        return {};
    }
    if (!ButtonPictures::IsDualHeat(points) || !StripView()) return {};
    band_copy.resize(size);
    std::memcpy(band_copy.data(), points, size);
    const auto key = ButtonPictures::DualHeatKey();
    for (u32 i = 0; i < count; ++i) {
        std::memcpy(band_copy.data() + i * ButtonPictures::BandStride, key[i].data(), 8);
        dual_places[i] = Half(key[i][2]) | Half(key[i][3]) << 16;
    }
    places = {reinterpret_cast<const u8*>(dual_places.data()), sizeof(dual_places)};
    return band_copy;
}

void ButtonPictureImages::Make() {
    std::scoped_lock lock{mutex};
    wanted.store(false, std::memory_order_release);
    const auto set = ButtonPictures::Current();
    if (!set) return;
    for (std::size_t i = 0; i < slots.size(); ++i) {
        auto& slot = slots[i];
        if (!slot.source || slot.failed) continue;
        if (!Make(slot, ButtonPictures::Sheet(i), set)) {
            slot.failed = true;
            slot.view.reset();
            std::printf("Button pictures: could not make sheet %zu, the game's own stay\n", i);
        }
        slot.source = {};
    }
}

bool ButtonPictureImages::Make(Slot& slot, ButtonPictures::Sheet sheet, std::shared_ptr<const ButtonPictures::Set> set) {
    const auto [w, h] = ButtonPictures::SheetSizes[sheet];
    const auto& pixels = set->sheets[sheet];
    const auto areas = ButtonPictures::Areas(sheet);
    const bool whole = areas.size() == 1 && areas[0] == std::array<int, 4>{0, 0, w, h};
    auto* source = texture_cache.TryGetImage(slot.source, slot.source_uid);
    if (!whole && !source) return true; // gone: the next draw that reads it asks again
    const bool srgb = slot.source_format == vk::Format::eBc3SrgbBlock;
    const auto device = instance.GetDevice();
    const bool fresh = !slot.view;
    if (fresh) {
        slot.format = srgb ? vk::Format::eR8G8B8A8Srgb : vk::Format::eR8G8B8A8Unorm;
        if (!whole) {
            const auto have = instance.GetPhysicalDevice().getFormatProperties(slot.source_format).optimalTilingFeatures;
            if (!(have & vk::FormatFeatureFlagBits::eBlitSrc)) return false;
        }
        slot.image = VideoCore::UniqueImage(device, instance.GetAllocator());
        slot.image.Create(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = slot.format,
            .extent = {u32(w), u32(h), 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        auto [result, view] = device.createImageViewUnique({
            .image = vk::Image(slot.image),
            .viewType = vk::ImageViewType::e2D,
            .format = slot.format,
            .subresourceRange = kColor,
        });
        if (result != vk::Result::eSuccess) return false;
        slot.view = std::move(view);
    }
    const auto staging = runtime.GetStagingPool().Request(pixels.size(), VideoCore::MemoryType::HostUncached, 16);
    std::memcpy(staging.mapped, pixels.data(), pixels.size());
    staging.Flush();

    scheduler.EndRendering();
    if (!whole) {
        runtime.Transit(source, vk::ImageLayout::eTransferSrcOptimal, vk::PipelineStageFlagBits2::eTransfer,
                        vk::AccessFlagBits2::eTransferRead);
    }
    runtime.FlushBarriers();
    const auto cmdbuf = scheduler.CommandBuffer();
    const vk::Image target = vk::Image(slot.image);
    Barrier(cmdbuf, target, fresh ? vk::ImageLayout::eUndefined : vk::ImageLayout::eShaderReadOnlyOptimal,
            vk::ImageLayout::eTransferDstOptimal);
    if (!whole) { // the pictures of this sheet that are not buttons stay the game's
        const std::array corners{vk::Offset3D{}, vk::Offset3D{w, h, 1}};
        cmdbuf.blitImage(source->GetImage(), vk::ImageLayout::eTransferSrcOptimal, target,
                         vk::ImageLayout::eTransferDstOptimal,
                         vk::ImageBlit{.srcSubresource = kLayer, .srcOffsets = corners, .dstSubresource = kLayer, .dstOffsets = corners},
                         vk::Filter::eNearest);
        Barrier(cmdbuf, target, vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eTransferDstOptimal);
    }
    std::vector<vk::BufferImageCopy> copies;
    for (const auto& [x, y, width, height] : areas) {
        copies.push_back({
            .bufferOffset = staging.offset + (u64(y) * w + x) * 4,
            .bufferRowLength = u32(w),
            .bufferImageHeight = u32(h),
            .imageSubresource = kLayer,
            .imageOffset = {x, y, 0},
            .imageExtent = {u32(width), u32(height), 1},
        });
    }
    cmdbuf.copyBufferToImage(staging.buffer->Handle(), target, vk::ImageLayout::eTransferDstOptimal, copies);
    Barrier(cmdbuf, target, vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eShaderReadOnlyOptimal);
    slot.drawn = std::move(set);
    std::printf("Button pictures: keyboard sheet %d ready\n", int(sheet));
    return true;
}

} // namespace Vulkan
