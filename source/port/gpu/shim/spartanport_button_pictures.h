// SPDX-License-Identifier: GPL-2.0-or-later
// Keyboard and mouse pictures in place of the game's controller buttons. Eyes of Heaven draws every button of its
// menus and HUD from a few texture sheets; while the player uses the keyboard, the renderer reads sheets drawn here
// instead (vk_button_pictures.h). Everything is drawn from shapes and the fonts the port ships: nothing of the game
// is in here. Keys look like keys and mouse buttons like a mouse, so the round frames the HUD draws around the
// controller's buttons are drawn again too, around a key.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ButtonPictures {

/// The three sheets of the menus and HUD, the marker over the fighter to lock on to, and the frames the HUD's
/// cooldowns have around a button. Strip is no sheet of the game: Buttons again, with the skills' own keys, for the strip
/// at the left of a fight only (StripLabels).
enum Sheet { Buttons, Sticks, Pads, Marker, Frames, Strip, SheetCount };
inline constexpr std::array<std::array<int, 2>, SheetCount> SheetSizes{
    {{512, 256}, {512, 512}, {512, 128}, {256, 256}, {200, 248}, {512, 256}}};

enum Button { Circle, Cross, Triangle, Square, L1, R1, L2, R2, Options, Share, Touchpad, R3, Up, Right, Down, Left,
              ButtonCount };

/// What stands on a button: a word, an arrow (0 up, 1 right, 2 down, 3 left) or a mouse with one part lit.
struct Label {
    enum Kind : std::uint8_t { None, Text, Arrow, Mouse } kind = None;
    enum Part : std::uint8_t { LeftButton, RightButton, Middle, Back, Forward, WheelUp, WheelDown };
    int value = 0;
    std::string text; ///< UTF-8
    bool operator==(const Label&) const = default;
};
using Labels = std::array<Label, ButtonCount>;

/// The label of a key map source ("Left Shift", "Mouse Left"; "" or "None": none).
Label FromSource(std::string_view source);
/// The keys of the map in use: the defaults, then `map` (SPARTAN_KEY_MAP text; the last entry of a button counts).
Labels FromMap(std::string_view map);
/// The same for the fight's strip, which shows L1 and the button of each skill: the skill's own key in place of that
/// button (skill_1 on Triangle, the top one ...), and the Dual Heat Attack's on Options. False when one of them has no key: then the
/// strip shows the two-button way, like the menus.
bool StripLabels(std::string_view map, Labels& labels);

struct Fonts {
    std::span<const unsigned char> title; ///< the bold one
    std::span<const unsigned char> text;  ///< for letters the first one lacks
};
/// RGBA, straight alpha, SheetSizes[sheet] times `scale`. Outside the pictures the colour goes on past the edge with
/// alpha 0, so filtering never mixes in black. Pictures of the game that have no counterpart are left empty: false in
/// `Replaces`.
std::vector<std::uint8_t> Draw(Sheet sheet, const Labels& labels, int scale, const Fonts& fonts);

/// The HUD's frames around a key, in the Frames sheet's pixels: half of the outside and of the hole. 0 the face
/// buttons, 1 R1, 2 L2 and R2.
struct FrameShape {
    float w, h, hole_w, hole_h;
    bool gold;
};
std::array<FrameShape, 3> FrameShapes(const Labels& labels);

/// The coloured band of a cooldown is not in a sheet: the game draws it as a flat ring of points in the button's
/// shape. Which one (0 to 2 as above, 3 to 5 the filled shape that flashes in it) these points are, -1: none of them.
/// 6 and 7 are the frames of the face buttons and of L2 and R2: two strips the shape of the lines they show, and a dark
/// ring behind the band.
inline constexpr std::size_t BandStride = 12; ///< x, y, z
constexpr bool BandCount(std::size_t points) {
    return points == 44 || points == 76 || points == 104 || points == 142 || points == 200;
}
int BandOf(const unsigned char* points, std::size_t count);
/// Where its points go for a key, x and y of each. How far the cooldown is hangs on the points' texture coordinates
/// (in a buffer of their own), which stay: every point keeps its direction from the middle.
std::vector<std::array<float, 2>> KeyBand(const unsigned char* points, std::size_t count, int band,
                                          const std::array<FrameShape, 3>& shapes);
/// The same for a frame (6, 7), whose points also get new places in the Frames sheet: x, y, u, v.
std::vector<std::array<float, 4>> KeyFrame(const unsigned char* points, std::size_t count, int band,
                                           const std::array<FrameShape, 3>& shapes);

/// The strip's first piece in every frame of a fight, and its last button at most StripDraws draws later. Buttons of the
/// menus over a fight come later still (measured 2026-12-24, D:/EoH recomp/kbm-plan-2026-12-23.md section 12).
inline constexpr std::size_t StripStart = 124, DualHeat = 12;
inline constexpr int StripDraws = 24;
bool IsStripStart(const unsigned char* points);
/// "L1 + R1" beside the words Dual Heat Attack: three pictures in one mesh.
bool IsDualHeat(const unsigned char* points);
/// One key in its place, in the middle: x, y, u, v of each point, in the Strip sheet.
std::array<std::array<float, 4>, DualHeat> DualHeatKey();

/// The parts of a sheet Draw fills, in its 1x pixels: x, y, width, height. The rest stays the game's.
std::span<const std::array<int, 4>> Areas(Sheet sheet);

// The live side (not in the unit test).
void OnEvent(const void* sdl_event); ///< window thread: notes the device in use
void Update();                       ///< window thread, every frame: draws again after a change of keys
bool Active();                       ///< the keyboard's pictures are wanted now
struct Set { ///< at the game's own size: a sampler set up for one level would make larger ones flicker
    std::array<std::vector<std::uint8_t>, SheetCount> sheets;
    std::array<FrameShape, 3> frames;
    bool strip = false; ///< the strip has pictures of its own
};
/// The newest drawn sheets, null until there are any.
std::shared_ptr<const Set> Current();

} // namespace ButtonPictures
