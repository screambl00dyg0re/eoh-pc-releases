// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: the player's list of extra mouse buttons (Controls > Mouse buttons, spartanport.ini mouse_buttons):
// up to twelve, each with one action. A side button that sends a key ("5", as the plate of a Razer Naga does) is as
// good as one Windows knows ("Mouse Back"). They are second keys: the action keeps its key on the keyboard.
//
// The text: "button>action,button>action,...", its place in the list is its place in the text; either may be empty.
// The names are those of SPARTAN_KEY_MAP (src/runtime_pad.c).
#pragma once

#include <array>
#include <string>
#include <string_view>

namespace MouseButtons {

struct Slot {
    std::string source, action;
    bool operator==(const Slot&) const = default;
};
using Slots = std::array<Slot, 12>;

inline Slots Parse(std::string_view text) {
    Slots slots;
    for (std::size_t i = 0; i < slots.size() && !text.empty(); ++i) {
        const std::size_t comma = text.find(',');
        const std::string_view entry = text.substr(0, comma);
        text = comma == std::string_view::npos ? std::string_view{} : text.substr(comma + 1);
        const std::size_t to = entry.rfind('>'); // "Keypad >" is a key, too
        if (to == std::string_view::npos) continue;
        slots[i] = {std::string(entry.substr(0, to)), std::string(entry.substr(to + 1))};
    }
    return slots;
}

/// Never empty: an empty setting means the layout's own list.
inline std::string Write(const Slots& slots) {
    std::string text;
    for (const Slot& slot : slots) text += (&slot == &slots[0] ? "" : ",") + slot.source + ">" + slot.action;
    return text;
}

/// As SPARTAN_KEY_MAP entries for second keys: "+ex_1=Mouse Back,...".
inline std::string KeyMap(const Slots& slots) {
    std::string map;
    for (const Slot& slot : slots) {
        if (slot.source.empty() || slot.action.empty()) continue;
        map += (map.empty() ? "+" : ",+") + slot.action + "=" + slot.source;
    }
    return map;
}

} // namespace MouseButtons
