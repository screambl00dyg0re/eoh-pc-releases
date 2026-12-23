// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>

namespace Vulkan::SceneResolution {
struct Size {
    uint32_t width = 1920, height = 1080;
    bool operator==(const Size&) const = default;
};
inline Size ForPreset(int preset, Size output = {}) {
    // Even dimensions for half-resolution effects; match the preset labels exactly.
    constexpr std::array<double, 5> scales{1.0, 1.5, 1.7, 2.0, 3.0};
    const double scale = scales[std::clamp(preset, 0, 4)];
    return {uint32_t(std::max(1l, std::lround(output.width / scale / 2)) * 2),
            uint32_t(std::max(1l, std::lround(output.height / scale / 2)) * 2)};
}
// Eyes of Heaven drawn below 1920x1080: the size its menus and HUD are drawn at (vk_eoh_ui.h):
// the window, keeping the picture's shape, at most 1440 lines (a 4K screen would cost a slow
// graphics card more than the small picture saves). `render` itself when nothing is gained.
inline Size EnlargedFor(Size render, int window_width, int window_height) {
    if (!render.width || !render.height || window_width <= 0 || window_height <= 0) return render;
    const double scale = std::min({double(window_width) / render.width,
                                   double(window_height) / render.height, 1440.0 / render.height});
    if (scale <= 1.0) return render;
    return {uint32_t(std::lround(render.width * scale / 2)) * 2,
            uint32_t(std::lround(render.height * scale / 2)) * 2};
}
constexpr uint32_t Pack(Size size) { return size.width | (size.height << 16); }
constexpr Size Unpack(uint32_t packed) {
    return packed ? Size{packed & 65535u, packed >> 16} : Size{};
}
// A proxy and the guest-size image hold the same logical surface. Native shader reads
// need a resolve after proxy writes; native writes invalidate the cached proxy.
struct Coherence {
    bool valid = false, dirty = false;
    void ProxyWrite() { valid = dirty = true; }
    void CopiedToProxy() { valid = true; dirty = false; }
    void Resolved() { dirty = false; }
    void NativeWrite() { valid = dirty = false; }
};
} // namespace Vulkan::SceneResolution
