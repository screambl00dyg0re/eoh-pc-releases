// SPDX-License-Identifier: GPL-2.0-or-later
#include "video_core/renderer_vulkan/vk_eoh_ui.h"

#include <array>
#include <cstdio>
#include <cstdlib>

#include "spartanport_graphics.h"
#include "spartanport_settings.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/texture_cache.h"

namespace Vulkan {
namespace {
// Eyes of Heaven's shaders (vk_dlss.cpp): the full-screen copy, the HUD's vertex shader, and a pass
// of the game's own between two copies of the finished frame.
constexpr u64 kCopyVs = 0x60713c68, kCopyPs = 0x4140e404;
constexpr u64 kHudVs = 0xf8772126;
constexpr u64 kBetweenCopiesVs = 0x8b54e938;

constexpr vk::ImageSubresourceRange kColor{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};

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

EohUi::EohUi(const Instance& instance_, Scheduler& scheduler_, VideoCore::TextureCache& texture_cache_,
             Runtime& runtime_, SceneTargets& targets_, Dlss::Pass& dlss_)
    : instance{instance_}, scheduler{scheduler_}, texture_cache{texture_cache_}, runtime{runtime_},
      targets{targets_}, dlss{dlss_} {
    const char* env = std::getenv("SPARTAN_EOH_FULL_UI");
    allowed = !(env && env[0] == '0');
}

bool EohUi::Enabled() const noexcept {
    const int width = SpartanSettings::Get().eoh_render_width_applied;
    return allowed && width > 0 && width < 1920;
}

void EohUi::OnDraw(u64 vs_hash, u64 ps_hash, VideoCore::ImageId color) {
    if (!color) return;
    const bool copy = vs_hash == kCopyVs && ps_hash == kCopyPs;
    const auto& target = texture_cache.GetImage(color);
    const auto format = target.info.pixel_format;
    if (copy && (format == vk::Format::eR8G8B8A8Srgb || format == vk::Format::eB8G8R8A8Srgb)) {
        // The display pass: the image drawn last is the finished frame, in every screen.
        if (last_color && last_color != final_image) {
            final_image = last_color;
            background = nullptr;
        }
        const auto* image = final_image ? texture_cache.TryGetImage(final_image, 0) : nullptr;
        final_uid = image ? image->image_uid : 0;
        if (!image) final_image = {};
        if (!targets.color_source) {
            targets.color_source = [this](VideoCore::Image& original) { return Fill(original); };
        }
        Show(target.info.guest_address);
        if (image && allowed) {
            const SceneResolution::Size render{image->info.size.width, image->info.size.height};
            const auto& settings = SpartanSettings::Get();
            const auto large = SceneResolution::EnlargedFor(render, settings.window_width,
                                                            settings.window_height);
            if (targets.Enlarge(render, large)) {
                background = nullptr;
                std::printf("Eyes of Heaven: 3D scene %ux%u, menus and HUD %ux%u\n", render.width,
                            render.height, large.width, large.height);
            }
        }
        last_scene_copied = scene_copied;
        phase = scene_copied = false;
        last_color = {};
        return;
    }
    last_color = color;
    if (color != final_image || !targets.Enlarged()) return;
    if (copy) {
        // The 3D scene's finished frame arrives (again): whatever comes after it is the HUD.
        phase = false;
        scene_copied = true;
        return;
    }
    // In a 3D scene the HUD's shader is also used before the scene is finished: started there, the
    // rest of the scene would be drawn at the large size. Screens without a scene have no copy.
    if (!phase) {
        phase = scene_copied ? vs_hash != kBetweenCopiesVs : vs_hash == kHudVs && !last_scene_copied;
    }
}

SceneTargets::Source EohUi::Fill(VideoCore::Image& image) {
    if (image.image_uid != final_uid) return {}; // the HUD's second target
    background = nullptr;
    if (!scene_copied) return {}; // a menu is about to be drawn over it
    ++fills;
    const SceneResolution::Size render{image.info.size.width, image.info.size.height};
    const auto large = targets.Size();
    scheduler.EndRendering();
    if (Dlss::Pass::Display up{}; dlss.TakeUpscaled(image, up)) {
        // DLSS or FSR already made the scene at its output size, normally this one.
        Barrier(scheduler.CommandBuffer(), up.image, vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral);
        if (up.width == large.width && up.height == large.height) background = up.view;
        return {up.image, vk::ImageLayout::eGeneral, {up.width, up.height}};
    }
    if (!fsr_ready) {
        fsr.Create(instance.GetDevice(), instance.GetAllocator(), 1);
        fsr_ready = true;
    }
    VideoCore::ImageViewInfo info{};
    info.format = image.info.pixel_format;
    const vk::ImageView view = *image.FindView(info).image_view;
    runtime.Transit(&image, vk::ImageLayout::eShaderReadOnlyOptimal,
                    vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderRead);
    runtime.FlushBarriers();
    const auto cmdbuf = scheduler.CommandBuffer();
    // The pass's images were last read by the copy and the smoothing of the frame before.
    const vk::MemoryBarrier2 done{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eMemoryRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .dstAccessMask = vk::AccessFlagBits2::eMemoryWrite,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &done});
    const auto& settings = SpartanSettings::Get();
    background = fsr.Render(cmdbuf, view, {render.width, render.height}, {large.width, large.height},
                            {.enable = true,
                             .use_rcas = settings.rcas,
                             .rcas_attenuation = SpartanGraphics::RcasAttenuation(settings.rcas_strength)},
                            false);
    Barrier(cmdbuf, fsr.Output(), vk::ImageLayout::eShaderReadOnlyOptimal, vk::ImageLayout::eGeneral);
    return {fsr.Output(), vk::ImageLayout::eGeneral, large};
}

void EohUi::Show(VAddr address) {
    std::scoped_lock lock{display_mutex};
    if (++frames % 256 == 0) targets.Prune();
    const auto* image = final_image ? texture_cache.TryGetImage(final_image, final_uid) : nullptr;
    const bool ready = targets.Enlarged() && image && targets.ProxyCurrent(*image);
    if (ready) ++shown;
    if (frames % 1800 == 0 && stat_lines < 20) {
        ++stat_lines;
        std::printf("Eyes of Heaven: menus and HUD at full size in %u of the last 1800 frames, %u "
                    "scenes enlarged\n", shown, fills);
        shown = fills = 0;
    }
    if (!ready) {
        // No HUD in this frame, or something else drew over it: the presenter enlarges it.
        if (const auto it = displays.find(address); it != displays.end()) it->second.valid = false;
        return;
    }
    dlss.FrameShown(); // its own HUD steps work on the small image
    auto& display = displays[address];
    const auto size = targets.Size();
    if (display.size != size) {
        scheduler.Finish();
        display.valid = false;
        display.size = {0, 0};
        const auto device = instance.GetDevice();
        const auto make = [&](VideoCore::UniqueImage& target, vk::UniqueImageView& view, vk::Format format,
                              vk::ImageCreateFlags flags, vk::ImageUsageFlags usage) {
            view.reset();
            target = VideoCore::UniqueImage(device, instance.GetAllocator());
            target.Create(vk::ImageCreateInfo{
                .flags = flags,
                .imageType = vk::ImageType::e2D,
                .format = format,
                .extent = {size.width, size.height, 1},
                .mipLevels = 1,
                .arrayLayers = 1,
                .samples = vk::SampleCountFlagBits::e1,
                .tiling = vk::ImageTiling::eOptimal,
                .usage = usage,
                .initialLayout = vk::ImageLayout::eUndefined,
            });
            auto [result, made] = device.createImageViewUnique({
                .image = vk::Image(target),
                .viewType = vk::ImageViewType::e2D,
                .format = format,
                .subresourceRange = kColor,
            });
            if (result != vk::Result::eSuccess) return false;
            view = std::move(made);
            return true;
        };
        // The presenter reads it through an RGBA sRGB view (dlss_compose.comp).
        if (!make(display.image, display.view, vk::Format::eR8G8B8A8Unorm,
                  vk::ImageCreateFlagBits::eMutableFormat | vk::ImageCreateFlagBits::eExtendedUsage,
                  vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                      vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst) ||
            !make(display.edges, display.edges_view, vk::Format::eR32Uint, {},
                  vk::ImageUsageFlagBits::eStorage)) {
            std::printf("Eyes of Heaven: could not make the large picture, menus stay small\n");
            allowed = false;
            targets.Enlarge(targets.Size(), targets.Size());
            return;
        }
        display.size = size;
    }
    scheduler.EndRendering();
    const vk::Image result = vk::Image(display.image);
    if (background && dlss.SmoothsHud()) {
        VideoCore::ImageViewInfo info{};
        info.format = image->info.pixel_format;
        const auto picture = targets.SampleProxy(*image, info);
        const auto cmdbuf = scheduler.CommandBuffer();
        Barrier(cmdbuf, result, vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral);
        Barrier(cmdbuf, vk::Image(display.edges), vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral);
        display.valid = dlss.SmoothHud(cmdbuf, {.scene = picture->view,
                                                .scene_layout = picture->layout,
                                                .background = background,
                                                .edges = vk::Image(display.edges),
                                                .edges_view = *display.edges_view,
                                                .result = *display.view,
                                                .width = size.width,
                                                .height = size.height});
        Barrier(cmdbuf, result, vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral);
        if (display.valid) return;
    }
    const vk::Image source = targets.CopySource(*image);
    const auto cmdbuf = scheduler.CommandBuffer();
    Barrier(cmdbuf, result, vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal);
    const std::array corners{vk::Offset3D{}, vk::Offset3D{s32(size.width), s32(size.height), 1}};
    const vk::ImageBlit region{
        .srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .srcOffsets = corners,
        .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .dstOffsets = corners,
    };
    cmdbuf.blitImage(source, vk::ImageLayout::eTransferSrcOptimal, result,
                     vk::ImageLayout::eTransferDstOptimal, region, vk::Filter::eNearest);
    Barrier(cmdbuf, result, vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eGeneral);
    display.valid = true;
}

bool EohUi::DisplayOverride(VAddr address, Dlss::Pass::Display& out) {
    std::scoped_lock lock{display_mutex};
    const auto it = displays.find(address);
    if (it == displays.end() || !it->second.valid) return false;
    out = {vk::Image(it->second.image), vk::Format::eR8G8B8A8Srgb, it->second.size.width,
           it->second.size.height};
    return true;
}

} // namespace Vulkan
