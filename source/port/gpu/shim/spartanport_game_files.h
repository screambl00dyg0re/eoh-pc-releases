// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: single files read from Eyes of Heaven's own .cpk archives (the player's copy) while the port runs.
#pragma once

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace SpartanGameFiles {

using Bytes = std::vector<unsigned char>;

// Big-endian reads that throw past the end: a damaged file must not crash the game.
struct Reader {
    const Bytes& b;
    void Need(size_t at, size_t n) const {
        if (at > b.size() || n > b.size() - at) throw std::runtime_error("the file ends too early");
    }
    uint64_t Get(size_t at, int n) const {
        Need(at, size_t(n));
        uint64_t v = 0;
        for (int i = 0; i < n; ++i) v = v << 8 | b[at + size_t(i)];
        return v;
    }
    unsigned U8(size_t at) const { return unsigned(Get(at, 1)); }
    unsigned U16(size_t at) const { return unsigned(Get(at, 2)); }
    int S16(size_t at) const { return int16_t(Get(at, 2)); }
    uint32_t U32(size_t at) const { return uint32_t(Get(at, 4)); }
    std::string_view Text(size_t at) const {
        Need(at, 1);
        const void* end = std::memchr(&b[at], 0, b.size() - at);
        if (!end) throw std::runtime_error("a name does not end");
        return {reinterpret_cast<const char*>(&b[at]), size_t(static_cast<const unsigned char*>(end) - &b[at])};
    }
};

/// A little-endian number; throws past the end.
uint32_t Little32(const Bytes& b, size_t at);

/// The file called `name` (without its folder) from the first of the folder's archives that has it, unpacked;
/// empty when none has. Throws std::runtime_error when an archive is not as expected.
Bytes Read(const std::string& folder, std::initializer_list<const char*> archives, std::string_view name);

} // namespace SpartanGameFiles
