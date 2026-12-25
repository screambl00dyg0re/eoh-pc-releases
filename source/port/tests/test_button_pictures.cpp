// The keyboard's button pictures (gpu/shim/spartanport_button_pictures.cpp): the right key on the right button, and
// every picture inside its own field of the sheet. button-pictures-test DIR also writes the sheets as raw RGBA.
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <chrono>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>
#include <SDL3/SDL.h>
#include "spartanport_button_pictures.h"
#include "spartanport_settings.h"
#include "../src/pad_defaults.h"
using namespace ButtonPictures;

static std::vector<unsigned char> File(const char* path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

// What the live side (spartanport_button_pictures_live.cpp) reads: the settings, and the fonts the overlay embeds.
asm(".data\n"
    ".globl spartanport_font_ttf\nspartanport_font_ttf:\n.incbin \"" SPARTAN_FONT_PATH "\"\n"
    ".globl spartanport_font_ttf_end\nspartanport_font_ttf_end:\n.byte 0\n"
    ".globl spartanport_title_ttf\nspartanport_title_ttf:\n.incbin \"" SPARTAN_TITLE_FONT_PATH "\"\n"
    ".globl spartanport_title_ttf_end\nspartanport_title_ttf_end:\n.byte 0\n"
    ".text\n");
static int layout = KEY_LAYOUT_CLASSIC;
static unsigned version = 1;
namespace SpartanSettings {
const char* KeyLayoutMap() { return key_layouts[layout]; }
unsigned ButtonMapsVersion() { return version; }
std::string WholeKeyMap() { return key_layouts[layout]; }
} // namespace SpartanSettings

static void Key(SDL_Scancode code, SDL_Keymod mod = SDL_KMOD_NONE) {
    SDL_Event event{};
    event.type = SDL_EVENT_KEY_DOWN;
    event.key.scancode = code;
    event.key.mod = mod;
    OnEvent(&event);
}
static void Plain(Uint32 type) {
    SDL_Event event{};
    event.type = type;
    OnEvent(&event);
}
static void Stick(Sint16 value) {
    SDL_Event event{};
    event.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
    event.gaxis.value = value;
    OnEvent(&event);
}
static std::shared_ptr<const Set> Drawn(const Set* before) {
    for (int i = 0; i < 500; ++i) {
        Update();
        if (auto now = Current(); now && now.get() != before) return now;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return {};
}
static void Live() {
    Update();
    assert(Active());                    // no controller yet
    Plain(SDL_EVENT_GAMEPAD_ADDED);
    assert(!Active());                   // one is there, no key pressed so far
    Key(SDL_SCANCODE_F1);
    Key(SDL_SCANCODE_TAB, SDL_KMOD_LALT);
    assert(!Active());                   // the menu's key and Alt+Tab are not playing
    Plain(SDL_EVENT_MOUSE_BUTTON_DOWN);
    assert(!Active());                   // the classic layout has no mouse: a click into the window
    Key(SDL_SCANCODE_W);
    assert(Active());
    Plain(SDL_EVENT_GAMEPAD_ADDED);
    Stick(3000);
    assert(Active());                    // a stick at rest
    Stick(-30000);
    assert(!Active());
    layout = KEY_LAYOUT_MOUSE;
    Update();
    Plain(SDL_EVENT_MOUSE_BUTTON_DOWN);
    assert(Active());
    const auto first = Drawn(nullptr);
    assert(first && first->sheets[Buttons].size() == 512 * 256 * 4 && first->sheets[Marker].size() == 256 * 256 * 4);
    layout = KEY_LAYOUT_KEYBOARD;        // other keys: drawn again
    const auto second = Drawn(first.get());
    assert(second && second->sheets[Buttons] != first->sheets[Buttons]);
    Plain(SDL_EVENT_GAMEPAD_BUTTON_DOWN);
    assert(!Active());
    Plain(SDL_EVENT_GAMEPAD_REMOVED);    // the last one
    assert(Active());
}

int main(int argc, char** argv) {
#ifdef _WIN32
    _set_error_mode(_OUT_TO_STDERR); // a failed assert ends the test; it must not wait behind a message box
#endif
    const Label none, space{Label::Text, 0, "SPACE"};
    assert(FromSource("Space") == space && FromSource(" space ") == space);
    assert(FromSource("") == none && FromSource("None") == none && FromSource("No such key") == none);
    assert((FromSource("Mouse Middle") == Label{Label::Mouse, Label::Middle, {}}));
    assert((FromSource("Left") == Label{Label::Arrow, 3, {}}));
    assert(FromSource("Left Shift").text == "SHIFT" && FromSource("Comma").text == "," && FromSource("Equals").text == "=");
    assert(FromSource("a").text == "A" && FromSource("F5").text == "F5");

    const Labels classic = FromMap("");
    assert(classic[Cross] == space && classic[Square].text == "E" && classic[L1].text == "1" && classic[R3].text == "C");
    const Labels mouse = FromMap(key_layouts[KEY_LAYOUT_MOUSE]);
    assert((mouse[Square] == Label{Label::Mouse, Label::LeftButton, {}}) && mouse[L1].text == "Q" && mouse[L2].text == "SHIFT");
    assert((mouse[Up] == Label{Label::Arrow, 0, {}}) && mouse[Touchpad].text == "B" && mouse[Options].text == "ESC");
    const Labels own = FromMap(std::string(key_layouts[KEY_LAYOUT_KEYBOARD]) + ",square=Comma, cross = P ,bad,circle=,r3=None");
    assert(own[Square].text == "," && own[Cross].text == "P" && own[Circle].text == "L");
    assert(own[R3].kind == Label::None); // no lock_on in this layout either

    { // the fight's strip: the skills' own keys in the places of their buttons, everything else as before
        Labels strip;
        assert(StripLabels(key_layouts[KEY_LAYOUT_MOUSE], strip));
        assert(strip[Triangle].text == "1" && strip[Square].text == "2" && strip[Circle].text == "3" && strip[Cross].text == "4");
        assert(strip[L2].text == "C" && strip[R2].text == "V" && strip[Options].text == "T" && strip[L1].text == "Q");
        assert(StripLabels(key_layouts[KEY_LAYOUT_KEYBOARD], strip) && strip[Triangle].text == "U" && strip[L2].text == "N");
        assert(StripLabels(std::string(key_layouts[KEY_LAYOUT_MOUSE]) + ",skill_1=H", strip) && strip[Triangle].text == "H");
        assert(!StripLabels("", strip)); // classic has no such keys
        assert(!StripLabels(std::string(key_layouts[KEY_LAYOUT_MOUSE]) + ",ex_2=None", strip));
        // An extra mouse button shows only where the action has no key of its own.
        assert(StripLabels(std::string(key_layouts[KEY_LAYOUT_MOUSE]) + ",ex_2=None,+ex_2=6,+ex_1=5,+ex_2=9", strip) && strip[R2].text == "6" && strip[L2].text == "C");
        assert(FromMap("r1=None,+r1=7,+l1=8")[R1].text == "7" && FromMap("+l1=8")[L1].text == "1");
        std::vector<unsigned char> mesh(StripStart * BandStride);
        const auto put = [&](std::size_t at, float x, float y) {
            std::memcpy(&mesh[at * BandStride], &x, 4), std::memcpy(&mesh[at * BandStride + 4], &y, 4);
        };
        assert(!IsStripStart(mesh.data()) && !IsDualHeat(mesh.data()));
        put(0, 32.95f, -22.5f), put(2, 32.24f, -43.2f);
        assert(IsStripStart(mesh.data()) && !IsDualHeat(mesh.data()));
        put(0, -70.75f, -12.82f), put(2, -35.32f, 11.68f);
        assert(IsDualHeat(mesh.data()) && !IsStripStart(mesh.data()));
        for (const auto& [x, y, u, v] : DualHeatKey()) assert(x > -110 && x < -60 && std::abs(y) < 20 && u >= 0 && u < .2f && v > .7f && v <= 1);
    }

    const auto title = File(SPARTAN_TITLE_FONT_PATH), text = File(SPARTAN_FONT_PATH);
    const Fonts fonts{title, text};
    // The fields of the game's sheet, with a pixel to spare: x0, y0, x1, y1.
    constexpr int fields[][4] = {{0, 0, 91, 92}, {92, 0, 183, 92}, {183, 0, 274, 92}, {275, 0, 366, 92}, {0, 112, 101, 166},
                                 {101, 112, 202, 166}, {205, 104, 295, 176}, {305, 104, 395, 176}, {415, 1, 511, 98},
                                 {415, 100, 511, 197}, {19, 195, 78, 253}, {119, 195, 178, 253}, {203, 207, 249, 254},
                                 {293, 188, 400, 254}};
    // Keys, not the controller's buttons with other words: every corner of a key is there, where a round button has
    // none, and a mouse has no key around it. The HUD's frames follow: square for the face buttons, as wide as R1's key.
    const auto alpha = [](const std::vector<unsigned char>& image, int width, int x, int y) { return image[(std::size_t(y) * width + x) * 4 + 3]; };
    {
        const auto keys = Draw(Buttons, own, 1, fonts), mice = Draw(Buttons, mouse, 1, fonts);
        for (int x : {8, 82}) {
            for (int y : {10, 84}) assert(alpha(keys, 512, x, y) == 255);
        }
        assert(alpha(keys, 512, 209, 109) == 0 && alpha(keys, 512, 216, 114) == 255); // L2
        assert(alpha(mice, 512, 283, 10) == 0 && alpha(mice, 512, 320, 47) == 255);   // Square: the left mouse button
        const auto frames = Draw(Frames, own, 1, fonts), wider = Draw(Frames, FromMap("r1=Space"), 1, fonts);
        assert(alpha(frames, 200, 17, 11) == 255 && alpha(frames, 200, 51, 45) == 255); // the solid shape
        assert(alpha(frames, 200, 144, 47) == 0 && alpha(frames, 200, 112, 12) == 0);   // see-through between the lines
        assert(alpha(frames, 200, 20, 215) == 0 && alpha(wider, 200, 20, 215) == 255);
    }
    { // the band of a cooldown: a ring of 22 pairs of points becomes the outline of a key, its directions kept
        std::vector<unsigned char> ring(44 * BandStride);
        const auto put = [&](std::size_t i, float x, float y) {
            std::memcpy(&ring[i * BandStride], &x, 4), std::memcpy(&ring[i * BandStride + 4], &y, 4);
        };
        for (int i = 0; i < 44; ++i) {
            const float a = 1.4226f - float(i / 2) * 6.2831853f / 22, r = i % 2 ? 19.1f : 14.26f;
            put(i, r * std::cos(a), r * std::sin(a));
        }
        put(1, 2.80f, 18.88f);
        assert(BandOf(ring.data(), 44) == 0 && BandOf(ring.data(), 76) == -1);
        const auto shapes = FrameShapes(own);
        const auto key = KeyBand(ring.data(), 44, 0, shapes);
        float far = 0, near = 100;
        for (int i = 0; i < 44; ++i) {
            const auto [x, y] = key[i];
            const float side = std::max(std::abs(x), std::abs(y)) * 2.f;
            assert(std::abs(side - (i % 2 ? 39.f : 29.2f)) < 2.2f); // on a square's sides, not on a circle
            far = std::max(far, std::hypot(x, y)), near = std::min(near, std::hypot(x, y));
        }
        assert(far * 2.f > 50 && near * 2.f > 28);
        // The frame around it: 48 points show the outer line (from a circle out to a box), 48 the inner one, the rest
        // is a black ring. All of the key's lines must be in what the strips show, and the sheet where it was drawn.
        std::vector<unsigned char> frame(142 * BandStride);
        const auto at = [&](std::size_t i, float x, float y) {
            std::memcpy(&frame[i * BandStride], &x, 4), std::memcpy(&frame[i * BandStride + 4], &y, 4);
        };
        for (int i = 0; i < 48; ++i) {
            const float a = -2.35f + float(i / 2) * 6.2831853f / 24, x = std::cos(a), y = std::sin(a), box = 24 / std::max(std::abs(x), std::abs(y));
            const float r = i % 2 ? box : 18.1f;
            at(i < 32 ? i : i + 48, r * x, r * y);
            at(32 + i, (i % 2 ? 15.f : 13.f) * x, (i % 2 ? 15.f : 13.f) * y);
            if (i < 46) at(96 + i, (i % 2 ? 19.1f : 14.f) * x, (i % 2 ? 19.1f : 14.f) * y);
        }
        at(0, -13.16f, -13.32f), at(1, -15.98f, -9.51f);
        assert(BandOf(frame.data(), 142) == 6);
        const auto moved = KeyFrame(frame.data(), 142, 6, shapes);
        float in = 100, out = 0;
        for (int i = 0; i < 142; ++i) {
            const auto [x, y, u, v] = moved[i];
            const float side = std::max(std::abs(x), std::abs(y)) * 2;
            if (i < 96) {
                assert(std::abs(u * 200 - (144.2f + 2 * x)) < .01f && std::abs(v * 248 - (46.8f - 2 * y)) < .01f);
                in = std::min(in, side), out = std::max(out, side);
            } else {
                assert(side > 27.5f && side < 40.2f); // 27.7: in a round corner
            }
        }
        assert(in > 25 && in < 26.1f && std::abs(out - 42.2f) < .1f);
        put(0, 5, 5);
        assert(BandOf(ring.data(), 44) == -1);
        // The flash's filled shape begins in the middle, as other shapes do: the second point tells.
        put(0, 0, .01f);
        assert(BandOf(ring.data(), 44) == -1);
        put(1, -1.93f, 12.87f);
        assert(BandOf(ring.data(), 44) == 3);
        for (int i = 0; i < 44; ++i) put(i, 14, float(i)); // no point near the middle: still numbers
        for (const auto& [x, y] : KeyBand(ring.data(), 44, 4, shapes)) assert(std::isfinite(x) && std::isfinite(y));
        assert(FrameShapes(FromMap("r1=Space"))[1].w > shapes[1].w);
    }
    Labels wide;
    for (Label& label : wide) label = {Label::Text, 0, "PAUSE"};
    int number = 0;
    for (const Labels& labels : {mouse, own, classic, wide}) {
        for (int scale : {1, 2}) {
            for (int sheet = 0; sheet < SheetCount; ++sheet) {
                const auto image = Draw(Sheet(sheet), labels, scale, fonts);
                const int w = SheetSizes[sheet][0] * scale, h = SheetSizes[sheet][1] * scale;
                assert(image.size() == std::size_t(w) * h * 4);
                for (int y = 0; y < h; ++y) {
                    for (int x = 0; x < w; ++x) {
                        if (!image[(std::size_t(y) * w + x) * 4 + 3]) continue;
                        const int ux = x / scale, uy = y / scale;
                        bool in = false;
                        if (sheet == Buttons) {
                            for (const auto& f : fields) in |= ux >= f[0] && uy >= f[1] && ux < f[2] && uy < f[3];
                        } else {
                            for (const auto& a : Areas(Sheet(sheet))) in |= ux >= a[0] && uy >= a[1] && ux < a[0] + a[2] && uy < a[1] + a[3];
                        }
                        if (!in) std::printf("sheet %d labels %d scale %d: a pixel outside at %d,%d\n", sheet, number, scale, ux, uy);
                        assert(in);
                    }
                }
                if (argc > 1) {
                    std::ofstream(std::string(argv[1]) + "/s" + std::to_string(sheet) + "-l" + std::to_string(number) + "-" +
                                  std::to_string(scale) + ".rgba", std::ios::binary).write(reinterpret_cast<const char*>(image.data()), image.size());
                }
            }
        }
        ++number;
    }
    Live();
    std::puts("PASS: button pictures");
}
