// SPDX-License-Identifier: GPL-2.0-or-later
#include "spartanport_button_pictures.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <utility>

#include <SDL3/SDL.h>

#include "../../src/pad_defaults.h"

#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "../third_party/imgui/imstb_truetype.h"
#ifdef __clang__
#pragma clang diagnostic pop
#endif

namespace ButtonPictures {
namespace {

constexpr const char* kNames[ButtonCount] = {"circle", "cross", "triangle", "square", "l1", "r1", "l2", "r2", "options",
                                             "", "touchpad_right", "r3", "up", "right", "down", "left"};
constexpr std::pair<const char*, Label::Part> kMouse[] = {
    {"Mouse Left", Label::LeftButton}, {"Mouse Right", Label::RightButton}, {"Mouse Middle", Label::Middle},
    {"Mouse Back", Label::Back},       {"Mouse Forward", Label::Forward},   {"Wheel Up", Label::WheelUp},
    {"Wheel Down", Label::WheelDown}};
/// Short words for keys whose names are long; the rest is the letter the player's own keyboard has there.
constexpr std::pair<SDL_Scancode, const char*> kWords[] = {
    {SDL_SCANCODE_LSHIFT, "SHIFT"}, {SDL_SCANCODE_RSHIFT, "SHIFT"}, {SDL_SCANCODE_LCTRL, "CTRL"},
    {SDL_SCANCODE_RCTRL, "CTRL"},   {SDL_SCANCODE_LALT, "ALT"},     {SDL_SCANCODE_RALT, "ALT"},
    {SDL_SCANCODE_LGUI, "WIN"},     {SDL_SCANCODE_RGUI, "WIN"},     {SDL_SCANCODE_SPACE, "SPACE"},
    {SDL_SCANCODE_RETURN, "ENTER"}, {SDL_SCANCODE_KP_ENTER, "ENTER"}, {SDL_SCANCODE_ESCAPE, "ESC"},
    {SDL_SCANCODE_BACKSPACE, "BACK"}, {SDL_SCANCODE_TAB, "TAB"},    {SDL_SCANCODE_CAPSLOCK, "CAPS"},
    {SDL_SCANCODE_DELETE, "DEL"},   {SDL_SCANCODE_INSERT, "INS"},   {SDL_SCANCODE_PAGEUP, "PGUP"},
    {SDL_SCANCODE_PAGEDOWN, "PGDN"}, {SDL_SCANCODE_HOME, "HOME"},   {SDL_SCANCODE_END, "END"},
    {SDL_SCANCODE_PRINTSCREEN, "PRT"}, {SDL_SCANCODE_SCROLLLOCK, "SCR"}, {SDL_SCANCODE_PAUSE, "PAUSE"},
    {SDL_SCANCODE_NUMLOCKCLEAR, "NUM"}, {SDL_SCANCODE_APPLICATION, "MENU"}, {SDL_SCANCODE_KP_0, "N0"},
    {SDL_SCANCODE_KP_1, "N1"},      {SDL_SCANCODE_KP_2, "N2"},      {SDL_SCANCODE_KP_3, "N3"},
    {SDL_SCANCODE_KP_4, "N4"},      {SDL_SCANCODE_KP_5, "N5"},      {SDL_SCANCODE_KP_6, "N6"},
    {SDL_SCANCODE_KP_7, "N7"},      {SDL_SCANCODE_KP_8, "N8"},      {SDL_SCANCODE_KP_9, "N9"},
    {SDL_SCANCODE_KP_PLUS, "N+"},   {SDL_SCANCODE_KP_MINUS, "N-"},  {SDL_SCANCODE_KP_MULTIPLY, "N*"},
    {SDL_SCANCODE_KP_DIVIDE, "N/"}, {SDL_SCANCODE_KP_PERIOD, "N."}};

std::string_view Trim(std::string_view text) {
    while (!text.empty() && std::strchr(" \t\r\n", text.front())) text.remove_prefix(1);
    while (!text.empty() && std::strchr(" \t\r\n", text.back())) text.remove_suffix(1);
    return text;
}

// ---- Drawing. Units are the sheet's own pixels; a shape is its signed distance, positive inside.
struct Vec {
    float x, y;
};
struct Color {
    float r, g, b;
};
constexpr Color Hex(unsigned v) {
    return {float(v >> 16 & 255) / 255, float(v >> 8 & 255) / 255, float(v & 255) / 255};
}
constexpr Color Mix(Color a, Color b, float t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
}
constexpr Color kRim = Hex(0xfafafa), kLine = Hex(0x0a0a0a), kWhite = Hex(0xffffff);
constexpr Color kFaceTop = Hex(0x626267), kFaceBottom = Hex(0x47474b), kSide = Hex(0x222225); // a key: its face, its sides

using Shape = std::function<float(float, float)>;
using Paint = std::function<Color(float, float)>;
struct Box {
    float x0, y0, x1, y1;
};

class Canvas {
public:
    Canvas(int width, int height, int scale_)
        : w{width * scale_}, h{height * scale_}, scale{scale_}, px(std::size_t(w) * h) {}

    void Fill(const Box& box, const Shape& shape, float inset, const Paint& paint) {
        const int x0 = std::max(0, int(std::floor((box.x0 - 1) * scale))), x1 = std::min(w, int(std::ceil((box.x1 + 1) * scale)));
        const int y0 = std::max(0, int(std::floor((box.y0 - 1) * scale))), y1 = std::min(h, int(std::ceil((box.y1 + 1) * scale)));
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                const float ux = (x + .5f) / scale, uy = (y + .5f) / scale;
                const float cover = std::clamp((shape(ux, uy) - inset) * scale + .5f, 0.f, 1.f);
                if (cover > 0) Blend(x, y, paint(ux, uy), cover);
            }
        }
    }
    void Fill(const Box& box, const Shape& shape, float inset, Color color) {
        Fill(box, shape, inset, [color](float, float) { return color; });
    }
    void Blend(int x, int y, Color c, float a) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        Pixel& p = px[std::size_t(y) * w + x];
        p.r = c.r * a + p.r * (1 - a), p.g = c.g * a + p.g * (1 - a), p.b = c.b * a + p.b * (1 - a);
        p.a = a + p.a * (1 - a);
    }
    std::vector<std::uint8_t> Finish() const {
        std::vector<Color> rgb(px.size());
        std::vector<char> known(px.size());
        for (std::size_t i = 0; i < px.size(); ++i) {
            if (px[i].a <= 1.f / 512) continue;
            rgb[i] = {px[i].r / px[i].a, px[i].g / px[i].a, px[i].b / px[i].a};
            known[i] = 1;
        }
        for (int pass = 0; pass < 2 * scale + 1; ++pass) { // the edge's colour goes on outwards
            const auto before = known;
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    const std::size_t at = std::size_t(y) * w + x;
                    if (before[at]) continue;
                    Color sum{};
                    int n = 0;
                    for (int dy = -1; dy <= 1; ++dy) {
                        for (int dx = -1; dx <= 1; ++dx) {
                            if (x + dx < 0 || y + dy < 0 || x + dx >= w || y + dy >= h) continue;
                            const std::size_t k = std::size_t(y + dy) * w + x + dx;
                            if (before[k]) sum = {sum.r + rgb[k].r, sum.g + rgb[k].g, sum.b + rgb[k].b}, ++n;
                        }
                    }
                    if (n) rgb[at] = {sum.r / n, sum.g / n, sum.b / n}, known[at] = 1;
                }
            }
        }
        std::vector<std::uint8_t> out(px.size() * 4);
        const auto byte = [](float v) { return std::uint8_t(std::clamp(v * 255 + .5f, 0.f, 255.f)); };
        for (std::size_t i = 0; i < px.size(); ++i) {
            out[i * 4] = byte(rgb[i].r), out[i * 4 + 1] = byte(rgb[i].g), out[i * 4 + 2] = byte(rgb[i].b);
            out[i * 4 + 3] = byte(px[i].a);
        }
        return out;
    }

    const int w, h, scale;

private:
    struct Pixel {
        float r = 0, g = 0, b = 0, a = 0;
    };
    std::vector<Pixel> px;
};

Shape RoundBox(float cx, float cy, float hw, float hh, float r) {
    return [=](float x, float y) {
        const float qx = std::abs(x - cx) - hw + r, qy = std::abs(y - cy) - hh + r;
        return r - std::hypot(std::max(qx, 0.f), std::max(qy, 0.f)) - std::min(std::max(qx, qy), 0.f);
    };
}
Shape Plus(float cx, float cy, float reach, float arm, float r) {
    return [a = RoundBox(cx, cy, reach, arm, r), b = RoundBox(cx, cy, arm, reach, r)](float x, float y) {
        return std::max(a(x, y), b(x, y));
    };
}
Shape Polygon(std::vector<Vec> p) {
    return [p = std::move(p)](float x, float y) {
        float best = 1e9f;
        bool inside = false;
        for (std::size_t i = 0, j = p.size() - 1; i < p.size(); j = i++) {
            const float ex = p[j].x - p[i].x, ey = p[j].y - p[i].y, wx = x - p[i].x, wy = y - p[i].y;
            const float t = std::clamp((wx * ex + wy * ey) / std::max(ex * ex + ey * ey, 1e-9f), 0.f, 1.f);
            best = std::min(best, std::hypot(wx - ex * t, wy - ey * t));
            if ((p[i].y > y) != (p[j].y > y) && x < ex * (y - p[i].y) / ey + p[i].x) inside = !inside;
        }
        return inside ? best : -best;
    };
}
/// Light from above.
Paint Grade(float y0, float y1, Color top, Color bottom) {
    return [=](float, float y) { return Mix(top, bottom, std::clamp((y - y0) / (y1 - y0), 0.f, 1.f)); };
}

// ---- Words
std::vector<int> Codepoints(std::string_view text) {
    std::vector<int> out;
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char c = text[i];
        const int n = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
        int v = n == 1 ? c : c & (0xff >> (n + 1));
        for (int k = 1; k < n && i + k < text.size(); ++k) v = v << 6 | (text[i + k] & 63);
        out.push_back(v);
        i += n;
    }
    return out;
}

class Writer {
public:
    explicit Writer(const Fonts& fonts) {
        ready[0] = Open(font[0], fonts.title), ready[1] = Open(font[1], fonts.text);
    }
    /// Writes `text` as large as `max_height` (of a capital) and `fits` allow, its ink centred on the point.
    void Centre(Canvas& c, std::string_view text, float cx, float cy, float max_height,
                const std::function<float(float)>& fits, float line) const {
        const std::vector<int> points = Codepoints(text);
        const stbtt_fontinfo* f = nullptr;
        for (int k = 0; k < 2 && !f; ++k) {
            if (ready[k] && std::ranges::all_of(points, [&](int p) { return stbtt_FindGlyphIndex(&font[k], p) != 0; })) f = &font[k];
        }
        if (points.empty() || !f) return;
        int cap0, cap1, unused;
        if (!stbtt_GetCodepointBox(f, 'H', &unused, &cap0, &unused, &cap1)) return;
        const float unit = 1.f / float(cap1 - cap0); // font units to capital heights
        // The ink of the whole word, in capital heights.
        struct Glyph { int index; float x; };
        std::vector<Glyph> glyphs;
        float pen = 0, left = 1e9f, right = -1e9f, top = -1e9f, bottom = 1e9f;
        for (std::size_t i = 0; i < points.size(); ++i) {
            const int g = stbtt_FindGlyphIndex(f, points[i]);
            int x0, y0, x1, y1, advance, bearing;
            if (stbtt_GetGlyphBox(f, g, &x0, &y0, &x1, &y1)) {
                left = std::min(left, pen + x0 * unit), right = std::max(right, pen + x1 * unit);
                bottom = std::min(bottom, y0 * unit), top = std::max(top, y1 * unit);
            }
            glyphs.push_back({g, pen});
            stbtt_GetGlyphHMetrics(f, g, &advance, &bearing);
            pen += (advance + (i + 1 < points.size() ? stbtt_GetGlyphKernAdvance(f, g, stbtt_FindGlyphIndex(f, points[i + 1])) : 0)) * unit + .07f;
        }
        if (right <= left) return;
        // A small sign (comma, dash) keeps its size and place next to a capital.
        const float ink = std::max(top - bottom, .6f), height = std::min(max_height, fits((right - left) / ink) / ink);
        const float x = cx - (left + right) / 2 * height, base = cy + (top + bottom) / 2 * height;
        const float to_px = height * unit * c.scale;
        constexpr int pad = 14;
        for (int pass = 0; pass < 2; ++pass) { // every outline lies below every letter
            for (const Glyph& g : glyphs) {
                int gw, gh, ox, oy;
                unsigned char* sdf = stbtt_GetGlyphSDF(f, to_px, g.index, pad, 128, 128.f / pad, &gw, &gh, &ox, &oy);
                if (!sdf) continue;
                const float fx = (x + g.x * height) * c.scale, fy = base * c.scale;
                const int px = int(std::floor(fx)), py = int(std::floor(fy));
                const float sx = fx - px, sy = fy - py;
                const auto at = [&](int u, int v) { return u < 0 || v < 0 || u >= gw || v >= gh ? 0.f : float(sdf[v * gw + u]); };
                for (int v = 0; v <= gh; ++v) {
                    for (int u = 0; u <= gw; ++u) {
                        const float d = ((at(u, v) * (1 - sx) + at(u - 1, v) * sx) * (1 - sy) +
                                         (at(u, v - 1) * (1 - sx) + at(u - 1, v - 1) * sx) * sy - 128) * pad / 128;
                        const float a = std::clamp(d + (pass ? .5f : line * c.scale + .5f), 0.f, 1.f);
                        if (a > 0) c.Blend(px + ox + u, py + oy + v, pass ? kWhite : kLine, a);
                    }
                }
                stbtt_FreeSDF(sdf, nullptr);
            }
        }
    }

private:
    static bool Open(stbtt_fontinfo& info, std::span<const unsigned char> data) {
        return !data.empty() && stbtt_InitFont(&info, data.data(), stbtt_GetFontOffsetForIndex(data.data(), 0));
    }
    stbtt_fontinfo font[2]{};
    bool ready[2]{};
};

void DrawArrow(Canvas& c, float cx, float cy, float size, int way, float outline) {
    const float s = size / 2;
    std::vector<Vec> p{{0, -s}, {s * .92f, -s * .02f}, {s * .36f, -s * .02f}, {s * .36f, s}, {-s * .36f, s}, {-s * .36f, -s * .02f}, {-s * .92f, -s * .02f}};
    for (Vec& v : p) {
        for (int i = 0; i < way; ++i) v = {-v.y, v.x};
        v = {cx + v.x, cy + v.y};
    }
    const Shape shape = Polygon(std::move(p));
    const Box box{cx - s - 4, cy - s - 4, cx + s + 4, cy + s + 4};
    c.Fill(box, shape, -outline, kLine);
    c.Fill(box, shape, 0, kWhite);
}

/// A mouse seen from above, `height` tall, made like the keys; the part that is meant is red.
void DrawMouse(Canvas& c, float cx, float cy, float height, int part) {
    const float hh = height / 2, hw = hh * .68f, k = height / 84, rim = std::max(2.f, 3 * k), body = rim + std::max(1.2f, 1.8f * k);
    const float split = cy - hh * .10f, gap = std::max(1.3f, 2.2f * k);
    const Box box{cx - hw * 1.3f, cy - hh, cx + hw, cy + hh};
    const Shape shape = [low = RoundBox(cx, cy, hw, hh, hw)](float x, float y) { return low(x, y); };
    const Color lit_top = Hex(0xff5a50), lit_bottom = Hex(0xd8222a);
    const bool wheel = part == Label::Middle || part == Label::WheelUp || part == Label::WheelDown;
    if (part == Label::Back || part == Label::Forward) { // the thumb's buttons stand out at the side
        const Shape thumb = RoundBox(cx - hw, cy + (part == Label::Back ? hh * .30f : -hh * .08f), hw * .28f, hh * .21f, hw * .14f);
        c.Fill(box, thumb, 0, kRim);
        c.Fill(box, thumb, rim * .6f, kLine);
        c.Fill(box, thumb, rim, lit_top);
    }
    c.Fill(box, shape, 0, kRim);
    c.Fill(box, shape, rim, kLine);
    c.Fill(box, shape, body, Grade(cy - hh, cy + hh, kFaceTop, kSide));
    if (part == Label::LeftButton || part == Label::RightButton) {
        const float side = part == Label::LeftButton ? -1.f : 1.f;
        c.Fill(box, [=](float x, float y) { return std::min({shape(x, y) - body, split - y, side * (x - cx)}); }, 0,
               Grade(cy - hh, split, lit_top, lit_bottom));
    }
    // The gaps between the buttons, then the wheel over them.
    c.Fill(box, [=](float x, float y) { return std::min(shape(x, y) - rim, gap / 2 - std::abs(y - split)); }, 0, kRim);
    c.Fill(box, [=](float x, float y) { return std::min({shape(x, y) - rim, split - y, gap / 2 - std::abs(x - cx)}); }, 0, kRim);
    const float wy = cy - hh * .50f, ww = hw * (wheel ? .27f : .17f), wh = hh * (wheel ? .30f : .20f);
    const Shape roll = RoundBox(cx, wy, ww, wh, ww);
    c.Fill(box, roll, -gap * 1.1f, kLine);
    c.Fill(box, roll, 0, wheel ? lit_top : kRim);
    if (part == Label::WheelUp || part == Label::WheelDown) {
        const float way = part == Label::WheelUp ? -1.f : 1.f, s = hw * .50f, ay = cy + hh * .40f;
        c.Fill(box, Polygon({{cx, ay + way * s}, {cx + s, ay - way * s * .5f}, {cx - s, ay - way * s * .5f}}), 0, kWhite);
    }
}

/// A key as it looks on a keyboard: a cap with a white outline, dark sides that are longest at the front, and a lighter
/// face with the label on it. A mouse button is a mouse, without a key around it.
void Key(Canvas& c, const Writer& writer, const Label& label, float cx, float cy, float hw, float hh, bool lit = false) {
    if (label.kind == Label::Mouse) {
        DrawMouse(c, cx, cy, 2 * std::min(hh * .94f, hw * 1.2f), label.value);
        return;
    }
    const float k = std::clamp(hh / 42, .5f, 1.f), rim = std::max(2.f, 3 * k), line = rim + std::max(1.f, 1.8f * k);
    const Box box{cx - hw, cy - hh, cx + hw, cy + hh};
    const Shape cap = RoundBox(cx, cy, hw, hh, 11 * k);
    c.Fill(box, cap, 0, kRim);
    c.Fill(box, cap, rim, kLine);
    c.Fill(box, cap, line, lit ? Hex(0x7d1216) : kSide);
    const float side = line + 3.4f * k, top = line + 1.2f * k, front = line + 8 * k; // how far in the face starts
    const float fy = cy + (top - front) / 2, fw = hw - side, fh = hh - (top + front) / 2;
    const Shape face = RoundBox(cx, fy, fw, fh, 7 * k);
    c.Fill(box, face, 0, lit ? Hex(0xff7a70) : Hex(0x98989d)); // the edge that catches the light
    c.Fill(box, face, 1.2f * k, Grade(fy - fh, fy + fh, lit ? Hex(0xf04a45) : kFaceTop, lit ? Hex(0xc3262a) : kFaceBottom));
    const float outline = 2.2f * k, room = 2 * (fw - 3.5f * k - outline * .5f);
    if (label.kind == Label::Arrow) {
        DrawArrow(c, cx, fy, fh * 1.25f, label.value, outline);
    } else {
        writer.Centre(c, label.kind == Label::Text ? label.text : "-", cx, fy, fh * 1.15f, [room](float ratio) { return room / ratio; }, outline);
    }
}
/// Half the width of a key: longer words have longer keys, as on a keyboard.
float KeyWidth(const Label& label, float hh, float most) {
    const std::size_t n = label.kind == Label::Text ? Codepoints(label.text).size() : 1;
    return std::min(most, hh * (n < 2 ? 1.05f : n < 4 ? 1.4f : n < 5 ? 1.7f : 2.f));
}
/// L2 and R2 are as wide as each other: the HUD has one frame for both.
float TriggerWidth(const Labels& labels) {
    return std::max(KeyWidth(labels[L2], 32, 42), KeyWidth(labels[R2], 32, 42));
}

/// The four keys in place of the D-pad, laid out like the arrow keys. `lit`: the ones that are meant, bits 0 up,
/// 1 right, 2 down, 3 left.
void Cluster(Canvas& c, const Writer& w, const Labels& labels, float cx, float cy, float half, unsigned lit) {
    const float step = 2 * half + 1.5f;
    constexpr float column[] = {0, 1, 0, -1};
    for (int way = 0; way < 4; ++way) {
        Key(c, w, labels[Up + way], cx + column[way] * step, cy + (way ? step / 2 : -step / 2), half, half, lit >> way & 1);
    }
}

/// What a frame of the HUD shows of itself: the solid shape its colour is cut out with, and the lines around a key.
void Frame(Canvas& c, float solid_x, float solid_y, float cx, float cy, const FrameShape& size) {
    const bool gold = size.gold;
    const float hole_h = size.hole_h;
    const Box solid{solid_x - size.w + 1.5f, solid_y - size.h + 1.5f, solid_x + size.w - 1.5f, solid_y + size.h - 1.5f};
    const Box outer{cx - size.w, cy - size.h, cx + size.w, cy + size.h};
    const auto shape = [](const Box& b, float r) { return RoundBox((b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2, (b.x1 - b.x0) / 2, (b.y1 - b.y0) / 2, r); };
    c.Fill(solid, shape(solid, 8), 0, Hex(0));
    const Shape out = shape(outer, gold ? 7.f : 9.f), hole = RoundBox(cx, cy, size.hole_w, hole_h, 5);
    const auto lines = [=](float grow) { // a line inside the outer edge and one around the hole
        return [=](float x, float y) {
            const float o = out(x, y), h = hole(x, y), wide = gold ? 3.4f : 3.f, thin = gold ? 3.f : 2.f;
            float d = std::max(std::min(o, wide - o), std::min(-h, thin + h));
            if (gold) d = std::max(d, std::min({4.5f - std::abs(x - cx), y - outer.y0, cy - hole_h - y})); // where the gauge starts
            return d + grow;
        };
    };
    if (gold) {
        c.Fill(outer, lines(0), 0, Hex(0x2c2405));
        c.Fill(outer, lines(-.9f), 0, Grade(outer.y0, outer.y1, Hex(0xffe45a), Hex(0xd3ab10)));
    } else {
        c.Fill(outer, lines(0), 0, Hex(0));
    }
}

} // namespace

Label FromSource(std::string_view source) {
    source = Trim(source);
    if (source.empty() || (source.size() == 4 && !SDL_strncasecmp(source.data(), "None", 4))) return {};
    const std::string name(source);
    for (const auto& [mouse, part] : kMouse) {
        if (!SDL_strcasecmp(mouse, name.c_str())) return {Label::Mouse, part, {}};
    }
    SDL_Scancode code = !SDL_strcasecmp(name.c_str(), "Comma")    ? SDL_SCANCODE_COMMA
                        : !SDL_strcasecmp(name.c_str(), "Equals") ? SDL_SCANCODE_EQUALS
                                                                  : SDL_GetScancodeFromName(name.c_str());
    switch (code) {
    case SDL_SCANCODE_UNKNOWN: return {};
    case SDL_SCANCODE_UP: return {Label::Arrow, 0, {}};
    case SDL_SCANCODE_RIGHT: return {Label::Arrow, 1, {}};
    case SDL_SCANCODE_DOWN: return {Label::Arrow, 2, {}};
    case SDL_SCANCODE_LEFT: return {Label::Arrow, 3, {}};
    default: break;
    }
    for (const auto& [key, word] : kWords) {
        if (key == code) return {Label::Text, 0, word};
    }
    const char* here = SDL_GetKeyName(SDL_GetKeyFromScancode(code, SDL_KMOD_NONE, false));
    std::string text = here && *here ? here : SDL_GetScancodeName(code);
    for (char& ch : text) ch = char(SDL_toupper(static_cast<unsigned char>(ch)));
    return {Label::Text, 0, std::move(text)};
}

/// Takes the '+' of a second key off its name.
static bool Second(std::string& name) {
    if (!name.starts_with('+')) return false;
    name.erase(0, 1);
    return true;
}

Labels FromMap(std::string_view map) {
    std::array<std::string, ButtonCount> sources;
    for (const auto& entry : pad_defaults) {
        for (int b = 0; b < ButtonCount; ++b) {
            if (!std::strcmp(entry.button, kNames[b]) && entry.key) sources[b] = entry.key;
        }
    }
    std::string lock_on;
    while (!map.empty()) {
        const std::size_t comma = map.find(',');
        const std::string_view entry = map.substr(0, comma);
        map = comma == std::string_view::npos ? std::string_view{} : map.substr(comma + 1);
        const std::size_t equals = entry.find('=');
        if (equals == std::string_view::npos) continue;
        std::string button(Trim(entry.substr(0, equals)));
        const std::string_view source = Trim(entry.substr(equals + 1));
        if (source.empty()) continue;
        const bool second = Second(button); // shown when the button has no key of its own
        for (int b = 0; b < ButtonCount; ++b) {
            if (*kNames[b] && !SDL_strcasecmp(kNames[b], button.c_str()) && !(second && FromSource(sources[b]).kind != Label::None)) sources[b] = source;
        }
        if (!SDL_strcasecmp("lock_on", button.c_str()) && !(second && FromSource(lock_on).kind != Label::None)) lock_on = source;
    }
    Labels labels;
    for (int b = 0; b < ButtonCount; ++b) labels[b] = FromSource(sources[b]);
    if (labels[R3].kind == Label::None) labels[R3] = FromSource(lock_on); // the second key for the same
    labels[Share] = labels[Touchpad];
    return labels;
}

bool StripLabels(std::string_view map, Labels& labels) {
    static constexpr std::pair<const char*, Button> kOwn[] = {
        {"skill_1", Triangle}, {"skill_2", Square}, {"skill_3", Circle}, {"skill_4", Cross},
        {"ex_1", L2},          {"ex_2", R2},        {"dual_heat", Options}};
    labels = FromMap(map);
    for (const auto& [action, button] : kOwn) labels[button] = {};
    while (!map.empty()) {
        const std::size_t comma = map.find(',');
        const std::string_view entry = map.substr(0, comma);
        map = comma == std::string_view::npos ? std::string_view{} : map.substr(comma + 1);
        const std::size_t equals = entry.find('=');
        if (equals == std::string_view::npos) continue;
        std::string name(Trim(entry.substr(0, equals)));
        const std::string_view source = Trim(entry.substr(equals + 1));
        if (source.empty()) continue;
        const bool second = Second(name);
        for (const auto& [action, button] : kOwn) {
            if (!SDL_strcasecmp(action, name.c_str()) && !(second && labels[button].kind != Label::None)) labels[button] = FromSource(source);
        }
    }
    return std::ranges::none_of(kOwn, [&](const auto& own) { return labels[own.second].kind == Label::None; });
}

std::array<FrameShape, 3> FrameShapes(const Labels& labels) {
    const float trigger = TriggerWidth(labels), shoulder = KeyWidth(labels[R1], 25, 48) * .69f;
    return {{{40.2f, 40.2f, 28, 28, false}, {shoulder + 11, 27.7f, shoulder + .5f, 17.5f, true}, {trigger * .98f, 33.5f, trigger * .765f - 4, 22, false}}};
}

namespace {
struct Point {
    float x, y;
    bool inside; ///< of the ring's two edges
};
Point PointAt(const unsigned char* points, std::size_t i) {
    Point p{};
    std::memcpy(&p.x, points + i * BandStride, 4);
    std::memcpy(&p.y, points + i * BandStride + 4, 4);
    return p;
}
/// Which points are on the inner edge of their ring: those the ring goes on behind, seen from the middle. `behind`: by
/// how much at least.
std::vector<Point> Ring(const unsigned char* points, std::span<const std::size_t> which, float behind) {
    std::vector<Point> ring;
    for (const std::size_t i : which) ring.push_back(PointAt(points, i));
    for (Point& p : ring) {
        const float r = std::hypot(p.x, p.y);
        p.inside = std::ranges::any_of(ring, [&](const Point& q) {
            const float far = std::hypot(q.x, q.y);
            return far > r * behind && p.x * q.x + p.y * q.y > r * far * .993f;
        });
    }
    return ring;
}
/// Moves one edge of a ring onto a box, `w` by `h` from the middle to its sides: every point keeps its direction, but
/// one goes into each corner, or the corner would be cut off.
void ToBox(std::span<Point> ring, bool inside, float w, float h, float round) {
    const Shape box = RoundBox(0, 0, w, h, round);
    const auto edge = [&](float dx, float dy) {
        float near = 0, far = w + h;
        for (int i = 0; i < 20; ++i) {
            const float at = (near + far) / 2;
            (box(dx * at, dy * at) > 0 ? near : far) = at;
        }
        return Vec{dx * near, dy * near};
    };
    const float reach = std::hypot(w, h);
    std::array<Point*, 4> corner{};
    std::array<float, 4> best;
    best.fill(-2);
    for (Point& p : ring) {
        const float length = std::hypot(p.x, p.y);
        if (p.inside != inside || length < 1e-3f) continue;
        const int k = (p.x > 0) + 2 * (p.y > 0);
        const float towards = (std::abs(p.x) * w + std::abs(p.y) * h) / (length * reach);
        if (towards > best[k]) best[k] = towards, corner[k] = &p;
        const Vec at = edge(p.x / length, p.y / length);
        p.x = at.x, p.y = at.y;
    }
    for (int k = 0; k < 4; ++k) {
        if (!corner[k]) continue;
        const Vec at = edge((k & 1 ? w : -w) / reach, (k & 2 ? h : -h) / reach);
        // The game has pairs of points in one place where its strips begin and end: they stay together.
        const Point was = *corner[k];
        for (Point& p : ring) {
            if (p.inside == inside && std::hypot(p.x - was.x, p.y - was.y) < 1e-3f) p.x = at.x, p.y = at.y;
        }
    }
}
std::vector<std::size_t> Range(std::size_t from, std::size_t to) {
    std::vector<std::size_t> out;
    for (; from < to; ++from) out.push_back(from);
    return out;
}
/// The sheet's pixels in one of the game's units.
constexpr float kUnit = 2;
/// The middle of a frame's lines in the Frames sheet.
constexpr Vec kFrameAt[] = {{144.2f, 46.8f}, {147, 214.6f}, {146.9f, 132.8f}};
} // namespace

int BandOf(const unsigned char* points, std::size_t count) {
    // The first two points of each mesh in btl_stand.xfbin. One is not enough: the filled one of 44 begins in the middle.
    struct Known { std::size_t count; Vec first, second; };
    static constexpr Known known[] = {
        {44, {2.10f, 14.10f}, {2.80f, 18.88f}},       {76, {18.13f, 11.83f}, {0, 11.83f}},
        {104, {4.76f, 15.52f}, {0, 15.86f}},          {44, {0, .01f}, {-1.93f, 12.87f}},
        {76, {14.60f, 6.62f}, {.41f, 6.62f}},         {104, {2.84f, 9.78f}, {-.52f, 10.00f}},
        {142, {-13.16f, -13.32f}, {-15.98f, -9.51f}}, {200, {-17.02f, 3.70f}, {-24.80f, 5.73f}}};
    const auto is = [&](std::size_t i, Vec at) {
        const Point p = PointAt(points, i);
        return std::abs(p.x - at.x) < .02f && std::abs(p.y - at.y) < .02f;
    };
    for (int i = 0; i < int(std::size(known)); ++i) {
        if (known[i].count == count && is(0, known[i].first) && is(1, known[i].second)) return i;
    }
    return -1;
}

std::vector<std::array<float, 2>> KeyBand(const unsigned char* points, std::size_t count, int band, const std::array<FrameShape, 3>& shapes) {
    const FrameShape& shape = shapes[band % 3];
    constexpr float unit = kUnit;
    const float line = shape.gold ? 1.6f : 1.2f; // the band ends in the middle of the lines
    auto ring = Ring(points, Range(0, count), 1.13f);
    if (band >= 3) { // filled: the inner points all lie together, a little off the middle
        Vec middle{};
        float n = 0;
        for (Point& p : ring) {
            p.inside = std::hypot(p.x, p.y) < 2;
            if (p.inside) middle = {middle.x + p.x, middle.y + p.y}, ++n;
        }
        n = std::max(n, 1.f);
        for (Point& p : ring) p.x -= middle.x / n, p.y -= middle.y / n;
        ToBox(ring, false, (shape.hole_w + line) / unit, (shape.hole_h + line) / unit, 5 / unit);
        static constexpr Vec off[] = {{0, 0}, {.37f, -1.68f}, {-.47f, .49f}}; // the game puts these back elsewhere
        for (Point& p : ring) {
            if (p.inside) p.x = p.y = 0;
            p.x += off[band - 3].x, p.y += off[band - 3].y;
        }
    } else {
        ToBox(ring, false, (shape.w - line) / unit, (shape.h - line) / unit, 7 / unit);
        ToBox(ring, true, (shape.hole_w + line) / unit, (shape.hole_h + line) / unit, 5 / unit);
    }
    const float up = shape.gold ? .75f : 0.f; // the band of R1 lies this much below its frame
    std::vector<std::array<float, 2>> out;
    for (const Point& p : ring) out.push_back({p.x, p.y + up});
    return out;
}

std::vector<std::array<float, 4>> KeyFrame(const unsigned char* points, std::size_t count, int band, const std::array<FrameShape, 3>& shapes) {
    const int which = band == 6 ? 0 : 2;
    const FrameShape& shape = shapes[which];
    constexpr float unit = kUnit;
    const float width = float(SheetSizes[Frames][0]), height = float(SheetSizes[Frames][1]);
    // The first 96 points are the strips, 48 for the outer line and 48 for the inner; the rest is the ring behind.
    const std::size_t from = band == 6 ? 32 : 48;
    std::vector<std::size_t> outer = Range(0, from), inner = Range(from, from + 48), back = Range(96, count);
    for (std::size_t i = from + 48; i < 96; ++i) outer.push_back(i);
    std::vector<std::array<float, 4>> out(count);
    const float between_w = (shape.w + shape.hole_w) / 2 / unit, between_h = (shape.h + shape.hole_h) / 2 / unit;
    const auto put = [&](std::span<const std::size_t> where, std::span<const Point> ring, bool lines) {
        for (std::size_t i = 0; i < where.size(); ++i) {
            const Point& p = ring[i];
            // The lines show what lies there in the sheet; the ring behind is black all over, like the solid shape.
            const Vec at = lines ? Vec{kFrameAt[which].x + p.x * unit, kFrameAt[which].y - p.y * unit} : Vec{51, 45};
            out[where[i]] = {p.x, p.y, at.x / width, at.y / height};
        }
    };
    auto ring = Ring(points, outer, 1.13f);
    ToBox(ring, true, between_w, between_h, 6 / unit);
    ToBox(ring, false, (shape.w + 2) / unit, (shape.h + 2) / unit, 2 / unit);
    put(outer, ring, true);
    ring = Ring(points, inner, 1.1f);
    ToBox(ring, false, between_w, between_h, 6 / unit);
    ToBox(ring, true, (shape.hole_w - 2) / unit, (shape.hole_h - 2) / unit, 3 / unit);
    put(inner, ring, true);
    ring = Ring(points, back, 1.13f);
    ToBox(ring, false, (shape.w - 1.2f) / unit, (shape.h - 1.2f) / unit, 7 / unit);
    ToBox(ring, true, (shape.hole_w + 1.2f) / unit, (shape.hole_h + 1.2f) / unit, 5 / unit);
    put(back, ring, false);
    return out;
}

bool IsStripStart(const unsigned char* points) {
    const Point p = PointAt(points, 0), q = PointAt(points, 2);
    return std::abs(p.x - 32.95f) < .02f && std::abs(p.y + 22.5f) < .02f && std::abs(q.x - 32.24f) < .02f && std::abs(q.y + 43.2f) < .02f;
}
bool IsDualHeat(const unsigned char* points) {
    const Point p = PointAt(points, 0), q = PointAt(points, 2);
    return std::abs(p.x + 70.75f) < .02f && std::abs(p.y + 12.82f) < .02f && std::abs(q.x + 35.32f) < .02f && std::abs(q.y - 11.68f) < .02f;
}
std::array<std::array<float, 4>, DualHeat> DualHeatKey() {
    // Its middle is the Dual Combo's below it, and its scale the one R1 had here; the other two pictures shrink to nothing.
    constexpr float cx = -85.87f, cy = -.57f, scale = .39f;
    constexpr float x0 = 0, y0 = 188, x1 = 97, y1 = 256; // Options in the sheet, the plus is at 204
    std::array<std::array<float, 4>, DualHeat> out;
    out.fill({cx, cy, x0 / 512, y0 / 256});
    // The game's order in this mesh: its y grows upwards, the sheet's downwards.
    constexpr float mx = 48.5f, my = 224;
    const std::array<std::array<float, 2>, 4> corners{{{x0, y1}, {x1, y1}, {x1, y0}, {x0, y0}}};
    for (std::size_t i = 0; i < 4; ++i) {
        const auto [x, y] = corners[i];
        out[i] = {cx + (x - mx) * scale, cy + (my - y) * scale, x / 512, y / 256};
    }
    return out;
}

std::span<const std::array<int, 4>> Areas(Sheet sheet) {
    static constexpr std::array<int, 4> buttons[] = {{0, 0, 512, 256}}, pads[] = {{0, 0, 512, 128}},
                                        sticks[] = {{0, 8, 114, 84}, {152, 390, 44, 28}}, marker[] = {{84, 64, 88, 84}}, frames[] = {{0, 0, 200, 248}};
    return sheet == Buttons || sheet == Strip ? std::span<const std::array<int, 4>>(buttons)
           : sheet == Pads  ? std::span<const std::array<int, 4>>(pads)
           : sheet == Sticks ? std::span<const std::array<int, 4>>(sticks)
           : sheet == Marker ? std::span<const std::array<int, 4>>(marker)
                             : std::span<const std::array<int, 4>>(frames);
}

std::vector<std::uint8_t> Draw(Sheet sheet, const Labels& labels, int scale, const Fonts& fonts) {
    Canvas c(SheetSizes[sheet][0], SheetSizes[sheet][1], scale);
    const Writer w(fonts);
    const auto shoulder = [&](Button b) { return KeyWidth(labels[b], 25, 48); };
    if (sheet == Buttons || sheet == Strip) {
        for (const auto& [button, cx] : {std::pair{Circle, 45.5f}, std::pair{Cross, 137.5f}, std::pair{Triangle, 228.5f}, std::pair{Square, 320.5f}}) {
            Key(c, w, labels[button], cx, 47, 42, 42);
        }
        Key(c, w, labels[L1], 51, 139, shoulder(L1), 25);
        Key(c, w, labels[R1], 151, 139, shoulder(R1), 25);
        Key(c, w, labels[L2], 250, 140, TriggerWidth(labels), 32);
        Key(c, w, labels[R2], 350, 140, TriggerWidth(labels), 32);
        Cluster(c, w, labels, 463, 49.5f, 15, 0b0101);
        Cluster(c, w, labels, 463, 148.5f, 15, 0b1010);
        Key(c, w, labels[Options], 48.5f, 224, sheet == Strip ? KeyWidth(labels[Options], 26, 46) : 28, 26);
        Key(c, w, labels[Share], 148.5f, 224, 28, 26);
        const Box plus{204, 208, 249, 253};
        const Shape sign = Plus(226, 230.5f, 20.5f, 6, .5f);
        c.Fill(plus, sign, 0, kLine);
        c.Fill(plus, sign, 1.4f, kWhite);
        Key(c, w, labels[Touchpad], 346.5f, 221, KeyWidth(labels[Touchpad], 31, 51), 31);
    } else if (sheet == Pads) {
        constexpr float x[] = {52, 153.5f, 257.5f, 357.5f, 458.5f};
        constexpr unsigned lit[] = {0, 1, 2, 4, 8};
        for (int i = 0; i < 5; ++i) Cluster(c, w, labels, x[i], 63, 14, lit[i]);
    } else if (sheet == Frames) {
        // The game draws these around the face buttons (0.89 of a frame's size to 0.65 of a button's), around L2 and R2
        // (0.85 to 0.65), both over the button's edge, and around R1 (1.29 to 0.885), under the button.
        const auto shapes = FrameShapes(labels);
        Frame(c, 51, 45, kFrameAt[0].x, kFrameAt[0].y, shapes[0]);
        Frame(c, 51.5f, 129.5f, kFrameAt[2].x, kFrameAt[2].y, shapes[2]);
        Frame(c, 50.5f, 216.5f, kFrameAt[1].x, kFrameAt[1].y, shapes[1]);
    } else {
        // The stick with "R3" below it marks the fighter to lock on to: the lock-on key takes its place.
        Key(c, w, labels[R3], sheet == Sticks ? 59 : 128, sheet == Sticks ? 50 : 107, KeyWidth(labels[R3], 36, 42), 36);
    }
    return c.Finish();
}

} // namespace ButtonPictures
