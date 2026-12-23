// SPDX-License-Identifier: GPL-2.0-or-later
// Eyes of Heaven drawn below 1920x1080 (Picture size 720p or 900p): its menus, HUD and button
// pictures are drawn at the window's size, only the 3D scene stays small. Before this the whole
// picture was small and enlarged at the end, which left text smudged and buttons jagged
// (owner's look, 2026-12-22).
//
// The game draws its HUD into the same image as the finished 3D frame (vk_dlss.h). From the first
// HUD draw on, a larger stand-in takes that image's place (SceneTargets::Enlarge): it starts as the
// 3D frame enlarged by FSR 1 (or DLSS's or FSR's own enlarged frame), the HUD is drawn on it with
// scaled viewports, and the presenter shows it. Whatever else touches the game's image gets the
// stand-in's content shrunk back first, so a screen this does not know looks as it did before.
// SPARTAN_EOH_FULL_UI=0 turns it off.
#pragma once

#include <mutex>
#include <unordered_map>

#include "common/types.h"
#include "video_core/renderer_vulkan/host_passes/fsr_pass.h"
#include "video_core/renderer_vulkan/vk_dlss.h"
#include "video_core/renderer_vulkan/vk_scene_resolution.h"

namespace Vulkan {

class EohUi {
public:
    EohUi(const Instance& instance, Scheduler& scheduler, VideoCore::TextureCache& texture_cache,
          Runtime& runtime, SceneTargets& targets, Dlss::Pass& dlss);

    /// The game draws below 1920x1080 this session.
    [[nodiscard]] bool Enabled() const noexcept;

    /// Every draw, before Dlss::Pass::OnDraw and before its textures are bound.
    void OnDraw(u64 vs_hash, u64 ps_hash, VideoCore::ImageId color);

    /// The current draw into `color` belongs to the menus and HUD.
    [[nodiscard]] bool Draws(VideoCore::ImageId color) const noexcept {
        return phase && color && color == final_image;
    }

    /// Presenter: the finished large frame standing in for the display buffer at `address`.
    bool DisplayOverride(VAddr address, Dlss::Pass::Display& display);

private:
    SceneTargets::Source Fill(VideoCore::Image& image);
    void Show(VAddr address);

    const Instance& instance;
    Scheduler& scheduler;
    VideoCore::TextureCache& texture_cache;
    Runtime& runtime;
    SceneTargets& targets;
    Dlss::Pass& dlss;
    bool allowed = true;

    VideoCore::ImageId final_image{}; ///< the image the last display pass showed
    u64 final_uid = 0;
    VideoCore::ImageId last_color{};  ///< the last draw's color target
    bool phase = false;               ///< the menus and HUD are being drawn
    bool scene_copied = false;        ///< this frame's 3D scene is finished (its last copy came)
    bool last_scene_copied = false;   ///< the same for the frame before

    HostPasses::FsrPass fsr;
    bool fsr_ready = false;
    /// The enlarged 3D frame below the HUD, in the general layout (none: a screen without one).
    vk::ImageView background{};

    struct DisplayImage {
        VideoCore::UniqueImage image, edges;
        vk::UniqueImageView view, edges_view;
        SceneResolution::Size size{0, 0};
        bool valid = false;
    };
    std::unordered_map<VAddr, DisplayImage> displays;
    std::mutex display_mutex;
    u32 frames = 0, shown = 0, fills = 0, stat_lines = 0;
};

} // namespace Vulkan
