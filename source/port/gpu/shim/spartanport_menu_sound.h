// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: the options menu's sounds. They are Eyes of Heaven's own menu sounds, read and decoded from the
// player's game files while the port runs; nothing of them is in the port. Without them short sounds made here
// play instead. Played beside the game's audio, on a stream of their own.
#pragma once

#include <array>
#include <string>
#include <vector>

namespace SpartanMenuSound {

enum class Cue { Open, Move, Change, Tab, Confirm, Back, Refuse, Count };
inline constexpr size_t CueCount = size_t(Cue::Count);
inline constexpr const char* CueNames[CueCount] = {"Open", "Move", "Change", "Tab", "Confirm", "Back", "Refuse"};

/// One sound: mono samples at `rate`, and how loud the game plays it (1: as recorded).
struct Sound {
    std::vector<float> samples;
    int rate = 48000;
    float gain = 1.0f;
};
using Sounds = std::array<Sound, CueCount>;

/// The game's sounds from its data/sim folder; one it cannot read stays empty, with the reason in `problem`.
Sounds Load(const std::string& folder, std::string& problem);
/// The short sound made here for a cue.
Sound Make(Cue cue);

/// Once, any thread: loads the sounds and opens the sound device on a thread of its own.
void Start(const std::string& folder);
/// Any thread, returns at once: nothing plays until Start has finished. volume: percent, 100 as the game's own.
void Play(Cue cue, int volume);

} // namespace SpartanMenuSound
