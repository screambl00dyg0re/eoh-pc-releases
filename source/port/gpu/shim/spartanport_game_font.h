// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: Eyes of Heaven's own menu letters, read from the player's game files while the port runs.
// Nothing of the font is in the port: without the game's archive Load fails and the menu uses its own font.
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace SpartanGameFont {

/// One letter, in the font's units: its place on the sheet, and where it sits from the pen (bearing) and
/// above the baseline (top).
struct Glyph {
    int x = 0, y = 0, width = 0, height = 0;
    float bearing = 0.0f, top = 0.0f, advance = 0.0f;
};

/// A line is Em units high, its baseline Baseline units below its top.
inline constexpr float Em = 24.5f, Baseline = 22.0f;
/// The sheet is kept enlarged this many times, with its soft edges sharpened: the game's letters are small.
inline constexpr int Zoom = 6;

struct Font {
    int width = 0, height = 0;       ///< the enlarged sheet
    std::vector<unsigned char> ink;  ///< its coverage, one byte per pixel
    std::unordered_map<unsigned, Glyph> glyphs;
};

/// Finds the menu font in the .cpk archives of the folder (the game's data/sim) and reads it. False, with
/// the reason in `problem`, when it is not there or not as expected.
bool Load(const std::string& folder, Font& out, std::string& problem);

/// The coverage (0 to 255) of the sheet's rectangle, averaged; the edges may be fractions of a pixel.
float Coverage(const Font& font, float x0, float y0, float x1, float y1);

} // namespace SpartanGameFont
