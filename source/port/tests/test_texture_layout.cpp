// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: two rules of the texture cache that decide which part of a picture is used.
// - A texture never has more detail levels than its size allows (SpartanPort 655b3119).
// - A picture inside a layered one starts at the right layer, also when it has several layers
//   itself, and never reaches past the last one (SpartanPort 7a0ed6f8).
// Its own check instead of assert: a test that links the library must see the Vulkan headers with
// NDEBUG, as the library does (their dispatcher has more members without it).
#include <cstdio>
#include <cstdlib>
#include "video_core/amdgpu/resource.h"
#include "video_core/texture_cache/image_info.h"

#define CHECK(condition)                                                                           \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            std::fprintf(stderr, "FAIL: line %d: %s\n", __LINE__, #condition);                     \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)

namespace {

AmdGpu::Image Texture(u32 width, u32 height, u32 levels) {
    AmdGpu::Image image{};
    image.type = static_cast<u64>(AmdGpu::ImageType::Color2D);
    image.width = width - 1;
    image.height = height - 1;
    image.last_level = levels - 1;
    return image;
}

constexpr u32 SliceSize = 64 * 64 * 4;

VideoCore::ImageInfo Layered(VAddr address, u32 layers) {
    VideoCore::ImageInfo info{};
    info.type = AmdGpu::ImageType::Color2DArray;
    info.pixel_format = vk::Format::eR8G8B8A8Unorm;
    info.num_bits = 32;
    info.size = {64, 64, 1};
    info.pitch = 64;
    info.resources.levels = 1;
    info.resources.layers = layers;
    info.guest_address = address;
    info.guest_size = SliceSize * layers;
    info.mips_layout[0] = {info.guest_size, 64, 64, 0};
    return info;
}

} // namespace

int main() {
    CHECK(Texture(1024, 512, 11).NumLevels() == 11);
    CHECK(Texture(1024, 512, 4).NumLevels() == 4);
    CHECK(Texture(1024, 512, 14).NumLevels() == 11); // 1024 ... 1, no more
    CHECK(Texture(512, 1024, 14).NumLevels() == 11);
    CHECK(Texture(1, 1, 5).NumLevels() == 1);
    CHECK(Texture(100, 60, 16).NumLevels() == 7);

    constexpr VAddr base = 0x10000000;
    const auto parent = Layered(base, 6);
    for (u32 layer = 0; layer < 6; ++layer) {
        CHECK(Layered(base + layer * SliceSize, 1).SliceOf(parent, 0) == s32(layer));
    }
    // Two layers starting at layer 4: used to be taken for layer 2.
    CHECK(Layered(base + 4 * SliceSize, 2).SliceOf(parent, 0) == 4);
    CHECK(Layered(base + 2 * SliceSize, 2).SliceOf(parent, 0) == 2);
    CHECK(Layered(base, 6).SliceOf(parent, 0) == 0);
    // Four layers starting at layer 4 would end past the last one.
    CHECK(Layered(base + 4 * SliceSize, 4).SliceOf(parent, 0) == -1);

    std::puts("PASS: texture detail levels and layers");
}
