// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: PNG pictures for the overlay (save list icons), decoded by FFmpeg to RGBA8.

#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace SpartanPng {

struct Image {
    int width = 0, height = 0;
    std::vector<unsigned char> rgba; // width * height * 4, rows top to bottom
};

/// False (and `out` empty) when the data is not a PNG FFmpeg can decode.
bool DecodeRgba(const unsigned char* data, size_t size, Image& out);
/// Reads the file and decodes it; false when it is missing or bad.
bool LoadRgba(const char* path, Image& out);

/// The picture at half the size, every pixel the average of the (up to) four it covers, see-through
/// ones counting less for the colour. The overlay's textures have one size only, so a picture shown
/// much smaller than it is skips pixels and looks jagged: it is drawn from a halved copy instead.
inline Image Half(const Image& in) {
    Image out;
    if (in.width < 2 || in.height < 2 || in.rgba.size() != size_t(in.width) * size_t(in.height) * 4) return out;
    out.width = in.width / 2;
    out.height = in.height / 2;
    out.rgba.resize(size_t(out.width) * size_t(out.height) * 4);
    for (int y = 0; y < out.height; ++y) {
        for (int x = 0; x < out.width; ++x) {
            unsigned sum[3] = {}, alpha = 0;
            for (int n = 0; n < 4; ++n) {
                const size_t at = (size_t(y * 2 + n / 2) * size_t(in.width) + size_t(x * 2 + n % 2)) * 4;
                const unsigned a = in.rgba[at + 3];
                for (size_t c = 0; c < 3; ++c) sum[c] += in.rgba[at + c] * a;
                alpha += a;
            }
            unsigned char* to = &out.rgba[(size_t(y) * size_t(out.width) + size_t(x)) * 4];
            for (size_t c = 0; c < 3; ++c) to[c] = alpha ? static_cast<unsigned char>((sum[c] + alpha / 2) / alpha) : 0;
            to[3] = static_cast<unsigned char>((alpha + 2) / 4);
        }
    }
    return out;
}

/// Which copy to draw `shown` pixels wide: 0 the picture itself, 1 its half, ... below `count`. The
/// smallest one that is still at least that wide, so it is never enlarged and shrinks less than 2x.
inline int HalvingFor(int width, float shown, int count) {
    int level = 0;
    while (level + 1 < count && float(width >> (level + 1)) >= std::max(shown, 1.0f)) ++level;
    return level;
}

} // namespace SpartanPng
