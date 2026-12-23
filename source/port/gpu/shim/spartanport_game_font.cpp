// SPDX-License-Identifier: GPL-2.0-or-later
#include "spartanport_game_font.h"
#include "spartanport_game_files.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace SpartanGameFont {
namespace {

using SpartanGameFiles::Bytes, SpartanGameFiles::Reader;

// The coverage of a DXT5 picture: its alpha.
Bytes DecodeAlpha(const Bytes& d, size_t at, int width, int height) {
    if (at > d.size() || size_t(width) * size_t(height) > d.size() - at) throw std::runtime_error("the letters' picture ends too early");
    Bytes out(size_t(width) * size_t(height));
    for (int by = 0; by < height / 4; ++by) {
        for (int bx = 0; bx < width / 4; ++bx, at += 16) {
            const int a0 = d[at], a1 = d[at + 1];
            int level[8] = {a0, a1, 0, 0, 0, 0, 0, 255};
            if (a0 > a1) for (int k = 1; k < 7; ++k) level[k + 1] = (a0 * (7 - k) + a1 * k) / 7;
            else for (int k = 1; k < 5; ++k) level[k + 1] = (a0 * (5 - k) + a1 * k) / 5;
            uint64_t index = 0;
            for (int i = 0; i < 6; ++i) index |= uint64_t(d[at + 2 + size_t(i)]) << (8 * i);
            for (int k = 0; k < 16; ++k, index >>= 3) {
                out[size_t(by * 4 + k / 4) * size_t(width) + size_t(bx * 4 + k % 4)] = static_cast<unsigned char>(level[index & 7]);
            }
        }
    }
    return out;
}

// The sheet Zoom times larger (bicubic), its edges sharpened.
Bytes Enlarge(const Bytes& small, int width, int height) {
    float weight[Zoom][4];
    for (int i = 0; i < Zoom; ++i) {
        const float t = (float(i) + 0.5f) / float(Zoom) - 0.5f; // from the pixel's centre
        const float f = t < 0.0f ? t + 1.0f : t;
        for (int k = 0; k < 4; ++k) {
            const float x = std::abs(float(k - 1) - f);
            weight[i][k] = x < 1.0f ? (1.5f * x - 2.5f) * x * x + 1.0f : ((-0.5f * x + 2.5f) * x - 4.0f) * x + 2.0f;
        }
    }
    const auto first = [](int i) { return i < Zoom / 2 ? -2 : -1; }; // the first of the four pixels used
    std::vector<float> wide(size_t(width) * Zoom * size_t(height));
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width * Zoom; ++x) {
            float v = 0.0f;
            for (int k = 0; k < 4; ++k)
                v += weight[x % Zoom][k] * float(small[size_t(y * width + std::clamp(x / Zoom + first(x % Zoom) + k, 0, width - 1))]);
            wide[size_t(y) * size_t(width * Zoom) + size_t(x)] = v;
        }
    Bytes out(wide.size() * Zoom);
    for (int y = 0; y < height * Zoom; ++y)
        for (int x = 0; x < width * Zoom; ++x) {
            float v = 0.0f;
            for (int k = 0; k < 4; ++k)
                v += weight[y % Zoom][k] * wide[size_t(std::clamp(y / Zoom + first(y % Zoom) + k, 0, height - 1)) * size_t(width * Zoom) + size_t(x)];
            const int sharp = std::clamp(int((v - 128.0f) * 3.2f + 128.0f), 0, 255);
            out[size_t(y) * size_t(width * Zoom) + size_t(x)] = static_cast<unsigned char>(sharp < 8 ? 0 : sharp);
        }
    return out;
}

Font Parse(const Bytes& d) {
    static constexpr unsigned char kPicture[] = {'N', 'T', 'P', '3'}, kRecord[] = {0x11, 0x11, 0x00, 0x02};
    const auto find = [&](const unsigned char (&what)[4]) {
        const auto at = std::search(d.begin(), d.end(), what, what + 4);
        if (at == d.end()) throw std::runtime_error("not the expected font file");
        return size_t(at - d.begin());
    };
    const Reader r{d};
    const size_t picture = find(kPicture) + 0x10;
    const int width = int(r.U16(picture + 0x14)), height = int(r.U16(picture + 0x16));
    if (r.U16(picture + 0x12) != 2 || width <= 0 || height <= 0 || width > 4096 || height > 4096 || width % 4 || height % 4) {
        throw std::runtime_error("the letters' picture has an unknown format");
    }
    Font font;
    int used = 0; // the rows of the sheet that hold letters
    for (size_t at = find(kRecord); at + 32 <= d.size() && !std::memcmp(&d[at], kRecord, 4); at += 32) {
        Glyph g{int(r.U16(at + 4)), int(r.U16(at + 6)), int(r.U8(at + 20)), int(r.U8(at + 21)),
                float(r.S16(at + 8)) / 64.0f, float(r.S16(at + 10)) / 64.0f, float(r.S16(at + 12)) / 64.0f};
        const unsigned code = r.U16(at + 22);
        if (code < 32 || g.x + g.width > width || g.y + g.height > height) continue;
        used = std::max(used, g.y + g.height);
        font.glyphs[code] = g;
    }
    if (font.glyphs.size() < 90) throw std::runtime_error("too few letters");
    for (const auto& [code, like] : {std::pair<unsigned, unsigned>{'%', 0xFF05}, {0x2019, '\''}, {0xA0, ' '}}) {
        if (const auto found = font.glyphs.find(like); found != font.glyphs.end() && !font.glyphs.contains(code)) {
            const Glyph copy = found->second; // the font has only the wide percent sign
            font.glyphs[code] = copy;
        }
    }
    const int kept = std::min(height, used + 2);
    Bytes small = DecodeAlpha(d, picture + r.U16(picture + 12), width, height);
    small.resize(size_t(width) * size_t(kept));
    font.width = width * Zoom;
    font.height = kept * Zoom;
    font.ink = Enlarge(small, width, kept);
    return font;
}

} // namespace

bool Load(const std::string& folder, Font& out, std::string& problem) {
    problem = "no archive of the game has it";
    try {
        const Bytes file = SpartanGameFiles::Read(folder, {"dataRegion0.cpk", "data0.cpk", "dataRegion1.cpk", "data1.cpk"},
                                                  "xfgame_cmn.fnt.xfbin");
        if (!file.empty()) {
            out = Parse(file);
            problem.clear();
            return true;
        }
    } catch (const std::exception& error) {
        problem = error.what();
    }
    return false;
}

float Coverage(const Font& font, float x0, float y0, float x1, float y1) {
    x0 = std::max(x0, 0.0f), y0 = std::max(y0, 0.0f);
    x1 = std::min(x1, float(font.width)), y1 = std::min(y1, float(font.height));
    float sum = 0.0f;
    for (int y = int(y0); float(y) < y1; ++y) {
        const float wy = std::min(y1, float(y + 1)) - std::max(y0, float(y));
        for (int x = int(x0); float(x) < x1; ++x) {
            sum += wy * (std::min(x1, float(x + 1)) - std::max(x0, float(x))) * float(font.ink[size_t(y) * size_t(font.width) + size_t(x)]);
        }
    }
    return sum;
}

} // namespace SpartanGameFont
