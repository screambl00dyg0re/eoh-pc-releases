// SPDX-License-Identifier: GPL-2.0-or-later
// Eyes of Heaven's button pictures while the player uses the keyboard: draws that read one of the
// game's button sheets get the sheet spartanport_button_pictures.h drew instead. The game's
// own images are never changed, so the controller's pictures are back at once. The texture cache
// recognizes the sheets by their content (Identify); any other picture is left alone.
#pragma once

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

#include "common/types.h"
#include "spartanport_button_pictures.h"
#include "video_core/texture_cache/image.h"

namespace VideoCore {
class TextureCache;
}

namespace Vulkan {

class Instance;
class Runtime;
class Scheduler;

class ButtonPictureImages {
public:
    ButtonPictureImages(const Instance& instance, Scheduler& scheduler,
                        VideoCore::TextureCache& texture_cache, Runtime& runtime)
        : instance{instance}, scheduler{scheduler}, texture_cache{texture_cache}, runtime{runtime} {}

    /// Has a button sheet's size and format.
    static bool Candidate(const VideoCore::ImageInfo& info);
    /// For a candidate: 1 + ButtonPictures::Sheet when the guest's texture is a button sheet, else 0.
    static u8 Identify(const VideoCore::ImageInfo& info);

    /// While textures are bound (any thread): the view to read instead of `image`, in the shader
    /// read layout. Null: the game's own, and the sheet is made before the next draw.
    vk::ImageView View(VideoCore::ImageId id, const VideoCore::Image& image,
                       const VideoCore::ImageViewInfo& info);

    /// While vertices are bound: `count` points of BandStride bytes at `address` are the coloured band around a HUD
    /// button, or its frame. The copy to draw instead (valid until the next call), empty: draw the game's. For a frame
    /// `places` is where its points are in the sheet, two halfs each, in place of the game's; else it is empty.
    std::span<const u8> Band(VAddr address, u32 count, std::span<const u8>& places);

    /// While vertices are bound: a fight's strip begins with this mesh, or it is the strip's "L1 + R1", which becomes one
    /// key (as Band: the copy, and the points' places in the sheet).
    std::span<const u8> Strip(VAddr address, u32 count, std::span<const u8>& places);
    /// After both, on the thread that records draws: what the strip reads in place of View's picture of the Buttons
    /// sheet. Null outside the strip.
    vk::ImageView StripView();

    /// Every draw, before its textures are bound: makes what View missed.
    void OnDraw() {
        if (strip_draws) --strip_draws;
        if (wanted.load(std::memory_order_acquire)) Make();
    }

private:
    struct Slot {
        VideoCore::UniqueImage image;
        vk::UniqueImageView view;
        vk::Format format{};
        std::shared_ptr<const ButtonPictures::Set> drawn; ///< what it shows
        VideoCore::ImageId source{};                      ///< View's wish: the game's image
        u64 source_uid = 0;
        vk::Format source_format{};
        bool failed = false;
    };
    void Make();
    bool Make(Slot& slot, ButtonPictures::Sheet sheet, std::shared_ptr<const ButtonPictures::Set> set);

    const Instance& instance;
    Scheduler& scheduler;
    VideoCore::TextureCache& texture_cache;
    Runtime& runtime;
    std::array<Slot, ButtonPictures::SheetCount> slots;
    std::mutex mutex;
    // Band's, on the thread that records draws: where the points go, for the keys in `band_set`.
    std::shared_ptr<const ButtonPictures::Set> band_set;
    std::array<std::vector<std::array<float, 4>>, 8> band_points;
    std::array<std::vector<u32>, 8> band_places;
    std::vector<u8> band_copy;
    int strip_draws = 0; ///< of the strip still to come
    std::array<u32, ButtonPictures::DualHeat> dual_places{};
    std::atomic<bool> wanted{false};
};

} // namespace Vulkan
