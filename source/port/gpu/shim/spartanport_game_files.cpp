// SPDX-License-Identifier: GPL-2.0-or-later
#include "spartanport_game_files.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace SpartanGameFiles {

uint32_t Little32(const Bytes& b, size_t at) {
    if (at + 4 > b.size()) throw std::runtime_error("the file ends too early");
    return uint32_t(b[at]) | uint32_t(b[at + 1]) << 8 | uint32_t(b[at + 2]) << 16 | uint32_t(b[at + 3]) << 24;
}

namespace {

Bytes ReadAt(std::ifstream& file, uint64_t at, uint64_t size) {
    if (size > (64u << 20)) throw std::runtime_error("a table is too large");
    Bytes data(static_cast<size_t>(size));
    file.clear();
    file.seekg(std::streamoff(at));
    if (!file.read(reinterpret_cast<char*>(data.data()), std::streamsize(size))) throw std::runtime_error("cannot read the archive");
    return data;
}

// CRI's @UTF table: `row(index, value)` for each row, where value(name) is a number column's value (0 when the
// table lacks it) and text(name) a text column's.
struct Table {
    struct Column {
        std::string_view name;
        unsigned storage, type;
        size_t constant; // where a constant column's value is
    };
    Bytes data;
    std::vector<Column> columns;
    size_t rows_at = 0, strings_at = 0, row_size = 0, rows = 0;

    static int Width(unsigned type) {
        static constexpr int widths[] = {1, 1, 2, 2, 4, 4, 8, 8, 4, 0, 4, 8};
        if (type >= std::size(widths) || !widths[type]) throw std::runtime_error("an unknown column type");
        return widths[type];
    }
    explicit Table(Bytes bytes) : data(std::move(bytes)) {
        if (data.size() >= 4 && std::memcmp(data.data(), "@UTF", 4)) { // scrambled
            uint32_t m = 0x655f;
            for (unsigned char& c : data) {
                c ^= static_cast<unsigned char>(m);
                m *= 0x4115;
            }
        }
        const Reader r{data};
        if (r.U32(0) != 0x40555446) throw std::runtime_error("not a @UTF table");
        rows_at = 8 + size_t(r.U32(8));
        strings_at = 8 + size_t(r.U32(12));
        const unsigned count = r.U16(24);
        row_size = r.U16(26);
        rows = r.U32(28);
        size_t at = 32;
        for (unsigned i = 0; i < count; ++i) {
            const unsigned flags = r.U8(at);
            Column column{r.Text(strings_at + r.U32(at + 1)), flags & 0xf0, flags & 0x0f, at + 5};
            at += 5;
            if (column.storage == 0x30) at += size_t(Width(column.type));
            columns.push_back(column);
        }
    }
    // Where the row's value of a column is, or 0.
    size_t Find(size_t row, std::string_view name, unsigned& type) const {
        size_t at = rows_at + row * row_size;
        for (const Column& column : columns) {
            type = column.type;
            if (column.name == name) return column.storage == 0x50 ? at : column.storage == 0x30 ? column.constant : 0;
            if (column.storage == 0x50) at += size_t(Width(column.type));
        }
        return 0;
    }
    uint64_t Number(size_t row, std::string_view name) const {
        unsigned type = 0;
        const size_t at = Find(row, name, type);
        return at && type < 8 ? Reader{data}.Get(at, Width(type)) : 0;
    }
    std::string_view Text(size_t row, std::string_view name) const {
        unsigned type = 0;
        const size_t at = Find(row, name, type);
        return at && type == 0xA ? Reader{data}.Text(strings_at + Reader{data}.U32(at)) : std::string_view{};
    }
};

// CRI's CRILAYLA compression: a bit stream read backwards; the first 0x100 bytes are stored plain at the end.
Bytes Unpack(const Bytes& packed) {
    if (packed.size() < 16 || std::memcmp(packed.data(), "CRILAYLA", 8)) return packed;
    const size_t size = Little32(packed, 8), stream = Little32(packed, 12);
    if (size > (64u << 20) || 16 + stream + 0x100 > packed.size()) throw std::runtime_error("bad compressed data");
    Bytes out(size + 0x100);
    std::copy_n(packed.begin() + std::ptrdiff_t(16 + stream), 0x100, out.begin());
    size_t in = 16 + stream, to = out.size(); // both one past the next byte
    unsigned pool = 0;
    int left = 0;
    const auto bits = [&](int n) {
        unsigned value = 0;
        while (n) {
            if (!left) {
                if (in <= 16) throw std::runtime_error("bad compressed data");
                pool = packed[--in];
                left = 8;
            }
            const int take = std::min(left, n);
            value = value << take | (pool >> (left - take) & ((1u << take) - 1));
            left -= take;
            n -= take;
        }
        return value;
    };
    while (to > 0x100) {
        if (!bits(1)) {
            out[--to] = static_cast<unsigned char>(bits(8));
            continue;
        }
        const size_t back = bits(13) + 3;
        size_t length = 3;
        bool more = true;
        for (const int n : {2, 3, 5}) {
            const unsigned v = bits(n);
            length += v;
            if (v != (1u << n) - 1) {
                more = false;
                break;
            }
        }
        while (more) {
            const unsigned v = bits(8);
            length += v;
            more = v == 255;
        }
        for (; length && to > 0x100; --length) {
            if (to - 1 + back >= out.size()) throw std::runtime_error("bad compressed data");
            --to;
            out[to] = out[to + back];
        }
    }
    return out;
}

// The file in one archive; empty when it has none.
Bytes FromArchive(const std::filesystem::path& path, std::string_view name) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return {};
    const Bytes head = ReadAt(file, 0, 16);
    if (std::memcmp(head.data(), "CPK ", 4)) return {};
    const Table header(ReadAt(file, 16, Little32(head, 8)));
    if (!header.rows) return {};
    const uint64_t toc = header.Number(0, "TocOffset"), content = header.Number(0, "ContentOffset");
    if (!toc) return {};
    const Table files(ReadAt(file, toc + 16, Little32(ReadAt(file, toc, 16), 8)));
    for (size_t row = 0; row < files.rows; ++row) {
        if (files.Text(row, "FileName") != name) continue;
        const uint64_t base = content ? std::min(toc, content) : toc;
        return Unpack(ReadAt(file, base + files.Number(row, "FileOffset"), files.Number(row, "FileSize")));
    }
    return {};
}

} // namespace

Bytes Read(const std::string& folder, std::initializer_list<const char*> archives, std::string_view name) {
    const std::filesystem::path base(std::u8string(folder.begin(), folder.end()));
    for (const char* archive : archives)
        if (Bytes file = FromArchive(base / archive, name); !file.empty()) return file;
    return {};
}

} // namespace SpartanGameFiles
