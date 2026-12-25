// SPDX-License-Identifier: GPL-2.0-or-later
// Which device the player uses, and the keyboard's button pictures for the keys set now.
#include "spartanport_button_pictures.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <mutex>
#include <string_view>
#include <thread>

#include <SDL3/SDL.h>

#include "spartanport_settings.h"

extern "C" const unsigned char spartanport_font_ttf[]; // spartanport_overlay.cpp
extern "C" const unsigned char spartanport_font_ttf_end[];
extern "C" const unsigned char spartanport_title_ttf[];
extern "C" const unsigned char spartanport_title_ttf_end[];

namespace ButtonPictures {
namespace {
/// SPARTAN_GLYPHS: 1 keyboard always, 0 never (any controller's style), -1 the device last used.
int Forced() {
    static const int forced = [] {
        const char* style = std::getenv("SPARTAN_GLYPHS");
        return !style || !*style ? -1 : std::string_view(style) == "keyboard" ? 1 : 0;
    }();
    return forced;
}

std::atomic<bool> keyboard{true}; // until a controller shows up
// Window thread only.
bool key_used = false;
bool mouse_mapped = false;
bool labels_old = true;
Labels labels;
Labels strip; // the fight's strip; `labels` when the skills have no keys of their own
bool strip_own = false;

struct Drawing { // never freed: a drawing thread may outlive main()
    std::mutex mutex;
    std::shared_ptr<const Set> current;
    std::atomic<bool> busy{false};
};
Drawing& State() {
    static auto* state = new Drawing;
    return *state;
}

bool GameKey(const SDL_KeyboardEvent& key) {
    if (key.repeat || key.mod & (SDL_KMOD_ALT | SDL_KMOD_GUI)) return false;
    return !(key.scancode >= SDL_SCANCODE_F1 && key.scancode <= SDL_SCANCODE_F12) && key.scancode != SDL_SCANCODE_PRINTSCREEN;
}
} // namespace

void OnEvent(const void* sdl_event) {
    const auto& event = *static_cast<const SDL_Event*>(sdl_event);
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
        if (!GameKey(event.key)) return;
        key_used = true;
        keyboard = true;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: // with a layout that plays with the mouse, not a click into the window
        if (mouse_mapped) keyboard = true;
        break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: keyboard = false; break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        if (std::abs(int(event.gaxis.value)) > 16000) keyboard = false;
        break;
    case SDL_EVENT_GAMEPAD_ADDED:
        if (!key_used) keyboard = false;
        break;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (!SDL_HasGamepad()) keyboard = true;
        break;
    case SDL_EVENT_KEYMAP_CHANGED: labels_old = true; break;
    default: break;
    }
}

void Update() {
    static unsigned version = 0;
    static const char* layout = nullptr;
    if (const auto now = SpartanSettings::ButtonMapsVersion(); labels_old || now != version || layout != SpartanSettings::KeyLayoutMap()) {
        labels_old = false;
        version = now;
        layout = SpartanSettings::KeyLayoutMap();
        const std::string map = SpartanSettings::WholeKeyMap();
        labels = FromMap(map);
        strip_own = StripLabels(map, strip);
        if (!strip_own) strip = labels;
        mouse_mapped = std::ranges::any_of(labels, [](const Label& label) { return label.kind == Label::Mouse; });
    }
    auto& state = State();
    if (!Active() || state.busy.load(std::memory_order_acquire)) return;
    static Labels drawn, drawn_strip;
    static bool any = false;
    if (any && drawn == labels && drawn_strip == strip) return;
    any = true;
    drawn = labels;
    drawn_strip = strip;
    state.busy = true;
    std::thread([&state, wanted = labels, strip = strip, own = strip_own] { // a tenth of a second: not on the thread that reads the input
        const Fonts fonts{{spartanport_title_ttf, spartanport_title_ttf_end}, {spartanport_font_ttf, spartanport_font_ttf_end}};
        auto set = std::make_shared<Set>();
        for (int sheet = 0; sheet < SheetCount; ++sheet) set->sheets[sheet] = Draw(Sheet(sheet), sheet == Strip || sheet == Frames ? strip : wanted, 1, fonts);
        set->frames = FrameShapes(strip); // only the strip has frames
        set->strip = own;
        {
            std::scoped_lock lock{state.mutex};
            state.current = std::move(set);
        }
        state.busy.store(false, std::memory_order_release);
    }).detach();
}

bool Active() {
    return Forced() < 0 ? keyboard.load(std::memory_order_relaxed) : Forced() == 1;
}

std::shared_ptr<const Set> Current() {
    auto& state = State();
    std::scoped_lock lock{state.mutex};
    return state.current;
}

} // namespace ButtonPictures
