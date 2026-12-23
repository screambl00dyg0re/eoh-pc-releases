// SPDX-License-Identifier: GPL-2.0-or-later
// The launcher's window (eoh_ui.h). Everything is placed in the design's units, 1280 x 720, and scaled to the
// screen. The backgrounds and the brush lettering are pictures (launcher_art); the rest is drawn here.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "eoh_texts.h"
#include "eoh_ui.h"
#include "eoh_setup.h"

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

#include <d3d11.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <wincodec.h>

#include "backends/imgui_impl_dx11.h"
#include "backends/imgui_impl_win32.h"
#include "imgui.h"
#include "imgui_internal.h" // ImGui::PushItemFlag

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

namespace {
constexpr float kWidth = 1280, kHeight = 720;
constexpr ImU32 Rgb(unsigned hex, float alpha = 1.0f) {
    return IM_COL32(hex >> 16 & 255, hex >> 8 & 255, hex & 255, int(alpha * 255.0f + 0.5f));
}
constexpr ImU32 kNight = Rgb(0x0b0716), kInk = Rgb(0x111111), kPaper = Rgb(0xd7d5c8), kEdge = Rgb(0x4c5552),
                kYellow = Rgb(0xfff200), kStrip = Rgb(0xfff588), kPurple = Rgb(0x3c237a), kDim = Rgb(0x4a4340),
                kWhite = Rgb(0xffffff), kGreen = Rgb(0x377a05), kRed = Rgb(0xa3160d), kLine = Rgb(0x4c5552, .32f),
                kCard = Rgb(0xefeee6), kAmber = Rgb(0x9a5b00), kGrey = Rgb(0x8d8590);

HWND g_window;
ID3D11Device* g_device;
ID3D11DeviceContext* g_context;
IDXGISwapChain* g_swap;
ID3D11RenderTargetView* g_target;
float g_scale = 1.0f;
UINT g_resize_w, g_resize_h;
EohView* g_view;
EohAction g_act;
int g_misfits; // texts of ours that do not fit their place or touch something (eoh_ui_picture)

template <class T> void Release(T*& p) {
    if (p) p->Release();
    p = nullptr;
}

// ---- Pictures (RCDATA in eoh_launcher_art.rc) ----
// A menu word's flat twin, for its yellow plate, has the next number. A word in another language is 100 further on for
// each (eoh_texts.h's order); the ones without a picture there are the same as in English.
enum { ART_FIRST = 111, ART_BACK = ART_FIRST, ART_SCENE, ART_LOGO, ART_PLAY, ART_PLAY_ON, ART_ONLINE, ART_ONLINE_ON, ART_SETTINGS,
       ART_SETTINGS_ON, ART_MODS, ART_MODS_ON, ART_QUIT, ART_QUIT_ON, ART_DONE, ART_HEAD_FILES, ART_HEAD_FOUND, ART_HEAD_PICTURE,
       ART_HEAD_SETTINGS, ART_END };
// Each is shrunk to the very pixels it covers, by a filter that weighs every pixel of the original, and drawn one to
// one: ImGui's sampler reads only the full-size copy and skips the pixels between, which leaves jagged edges.
struct Picture {
    const void* data;
    UINT bytes;
    float w, h;
    ID3D11ShaderResourceView* view;
    int at_w, at_h; // view's size
};
Picture g_art[ART_END - ART_FIRST], g_trophy;
IWICImagingFactory* g_wic;

IWICBitmapFrameDecode* Decode(const Picture& p) {
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    if (SUCCEEDED(g_wic->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromMemory(static_cast<BYTE*>(const_cast<void*>(p.data)), p.bytes)) &&
        SUCCEEDED(g_wic->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder)))
        decoder->GetFrame(0, &frame);
    Release(decoder), Release(stream);
    return frame;
}
bool OpenPicture(Picture& p, const void* data, UINT bytes) {
    Release(p.view);
    p = {data, bytes, 0, 0, nullptr, 0, 0};
    IWICBitmapFrameDecode* frame = data ? Decode(p) : nullptr;
    UINT w = 0, h = 0;
    const bool ok = frame && SUCCEEDED(frame->GetSize(&w, &h));
    Release(frame);
    p.w = float(w), p.h = float(h);
    return ok;
}
bool FitPicture(Picture& p, int w, int h) {
    if (p.view && p.at_w == w && p.at_h == h) return true;
    Release(p.view);
    if (!p.data || w <= 0 || h <= 0) return false;
    // Premultiplied while it shrinks: the colour of see-through pixels must not leak into the edges.
    IWICBitmapFrameDecode* frame = Decode(p);
    IWICFormatConverter *before = nullptr, *after = nullptr;
    IWICBitmap* whole = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    std::vector<BYTE> pixels(size_t(w) * h * 4);
    const auto convert = [](IWICFormatConverter*& c, IWICBitmapSource* from, const GUID& format) {
        return SUCCEEDED(g_wic->CreateFormatConverter(&c)) &&
               SUCCEEDED(c->Initialize(from, format, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
    };
    const bool ok = frame && convert(before, frame, GUID_WICPixelFormat32bppPBGRA) &&
                    SUCCEEDED(g_wic->CreateBitmapFromSource(before, WICBitmapCacheOnLoad, &whole)) &&
                    SUCCEEDED(g_wic->CreateBitmapScaler(&scaler)) &&
                    SUCCEEDED(scaler->Initialize(whole, UINT(w), UINT(h), float(w) < p.w ? WICBitmapInterpolationModeFant : WICBitmapInterpolationModeCubic)) &&
                    convert(after, scaler, GUID_WICPixelFormat32bppRGBA) &&
                    SUCCEEDED(after->CopyPixels(nullptr, UINT(w) * 4, UINT(pixels.size()), pixels.data()));
    Release(after), Release(scaler), Release(whole), Release(before), Release(frame);
    if (!ok) return false;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = UINT(w), d.Height = UINT(h), d.MipLevels = d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM, d.SampleDesc.Count = 1, d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA start{pixels.data(), UINT(w) * 4, 0};
    ID3D11Texture2D* texture = nullptr;
    if (SUCCEEDED(g_device->CreateTexture2D(&d, &start, &texture))) g_device->CreateShaderResourceView(texture, nullptr, &p.view);
    Release(texture);
    p.at_w = w, p.at_h = h;
    return p.view != nullptr;
}
bool OpenPictures() {
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g_wic)))) return false;
    bool ok = true;
    for (int id = ART_FIRST; id < ART_END; ++id) {
        HRSRC found = FindResourceW(nullptr, MAKEINTRESOURCEW(id + 100 * eoh_texts_language()), MAKEINTRESOURCEW(10)); // RT_RCDATA
        if (!found) found = FindResourceW(nullptr, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));
        HGLOBAL loaded = found ? LoadResource(nullptr, found) : nullptr;
        ok = loaded && OpenPicture(g_art[id - ART_FIRST], LockResource(loaded), SizeofResource(nullptr, found)) && ok;
    }
    return ok;
}

// ---- Do the texts sit well? (eoh_ui_picture) ----
// Every text's ink, and every shape that holds text: a text is either well inside a shape or clear of it, and no
// two texts touch.
struct Ink { float x0, y0, x1, y1; int layer; std::string text; };
struct Holder { ImVec2 corner[4]; float room; int layer; const char* what; }; // clockwise from the top left
bool g_checking;
int g_layer; // 1: the message over the screen
std::vector<Ink> g_inks;
std::vector<Holder> g_holders;
void Holds(const char* what, float x, float y, float w, float h, float room) {
    if (g_checking) g_holders.push_back({{{x, y}, {x + w, y}, {x + w, y + h}, {x, y + h}}, room, g_layer, what});
}
void CheckInks() {
    for (size_t i = 0; i < g_inks.size(); ++i) {
        const Ink& a = g_inks[i];
        const auto wrong = [&](const char* how, const char* with) {
            ++g_misfits;
            std::printf("  \"%s\" %s %s\n", a.text.c_str(), how, with);
        };
        if (a.x0 < 8 || a.y0 < 4 || a.x1 > kWidth - 8 || a.y1 > kHeight - 8) wrong("leaves", "the window");
        for (size_t j = i + 1; j < g_inks.size(); ++j) {
            const Ink& b = g_inks[j];
            if (a.layer == b.layer && a.x0 + 1 < b.x1 && b.x0 + 1 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1) wrong("touches", b.text.c_str());
        }
        for (const Holder& h : g_holders) {
            if (h.layer != a.layer) continue;
            // The nearest way out of the shape, over its sides and the ink's corners; below 0 the corner is outside.
            float in = FLT_MAX, out = -FLT_MAX;
            for (int side = 0; side < 4; ++side) {
                const ImVec2 p = h.corner[side], q = h.corner[(side + 1) % 4];
                const float length = std::hypot(q.x - p.x, q.y - p.y);
                float nearest = FLT_MAX, farthest = -FLT_MAX;
                for (const ImVec2& c : {ImVec2(a.x0, a.y0), ImVec2(a.x1, a.y0), ImVec2(a.x1, a.y1), ImVec2(a.x0, a.y1)}) {
                    const float d = ((q.x - p.x) * (c.y - p.y) - (q.y - p.y) * (c.x - p.x)) / length;
                    nearest = std::min(nearest, d), farthest = std::max(farthest, d);
                }
                in = std::min(in, nearest);
                out = std::max(out, -farthest);
            }
            if (out < 1 && in < h.room - 0.01f) wrong("is too close to the edge of", h.what);
        }
    }
}

// ---- Text ----
// Fonts of the player's own Windows. ImGui's sizes are line heights, the design's are letter sizes: `line` turns
// one into the other.
struct Face { ImFont* font; float line; };
Face g_slab, g_slab_bold;
Face LoadFace(std::initializer_list<const char*> files, float line) {
    char windows[MAX_PATH] = "C:\\Windows";
    GetWindowsDirectoryA(windows, MAX_PATH);
    const auto add = [&](const char* file, bool merge) -> ImFont* {
        const std::string path = std::string(windows) + "\\Fonts\\" + file;
        if (GetFileAttributesA(path.c_str()) == INVALID_FILE_ATTRIBUTES) return nullptr;
        ImFontConfig c;
        c.MergeMode = merge;
        c.Flags |= ImFontFlags_NoLoadError;
        return ImGui::GetIO().Fonts->AddFontFromFileTTF(path.c_str(), 0.0f, &c);
    };
    for (const char* file : files)
        if (ImFont* font = add(file, false)) {
            // Folder names can hold Japanese, Chinese or Korean.
            for (const char* more : {"YuGothM.ttc", "msyh.ttc", "malgun.ttf"}) add(more, true);
            return {font, line};
        }
    return {ImGui::GetIO().Fonts->AddFontDefault(), 1.0f};
}
void LoadFonts() {
    g_slab = LoadFace({"cambria.ttc", "georgia.ttf", "segoeui.ttf"}, 1.25f);
    g_slab_bold = LoadFace({"cambriab.ttf", "georgiab.ttf", "segoeuib.ttf"}, 1.25f);
}

ImDrawList* Draw() { return ImGui::GetWindowDrawList(); }
ImVec2 P(float x, float y) { return {x * g_scale, y * g_scale}; }
float Wide(const Face& f, float size, const char* s, const char* end = nullptr) {
    return f.font->CalcTextSizeA(size * f.line * g_scale, FLT_MAX, 0.0f, s, end).x / g_scale;
}
// Where a capital starts and ends below the line's top, in pixels.
ImVec2 Capital(const Face& f, float size) {
    const float pixels = size * f.line * g_scale;
    ImFontBaked* baked = f.font->GetFontBaked(pixels);
    const ImFontGlyph* h = baked->FindGlyph('H');
    return {h->Y0 * pixels / baked->Size, h->Y1 * pixels / baked->Size};
}
// The ink of a text whose line starts at `at` (pixels), for CheckInks.
void Note(const Face& f, float size, ImVec2 at, const char* s, const char* end) {
    std::string text = end ? std::string(s, end) : std::string(s);
    if (text.find_first_not_of(' ') == text.npos) return;
    text.resize(text.find_last_not_of(' ') + 1);
    const float pixels = size * f.line * g_scale;
    ImFontBaked* baked = f.font->GetFontBaked(pixels);
    float top = FLT_MAX, bottom = -FLT_MAX;
    for (const char* c = text.c_str(); *c;) {
        unsigned code = 0;
        c += ImTextCharFromUtf8(&code, c, nullptr);
        const ImFontGlyph* g = baked->FindGlyph(ImWchar(code));
        if (g->Visible) top = std::min(top, g->Y0), bottom = std::max(bottom, g->Y1);
    }
    if (top > bottom) return;
    const float k = pixels / baked->Size;
    g_inks.push_back({at.x / g_scale, (at.y + top * k) / g_scale, at.x / g_scale + Wide(f, size, text.c_str()), (at.y + bottom * k) / g_scale, g_layer, text});
}
// One line, its capitals centred on y. shadow: a dark copy below. max: the width it must fit in (the launcher's own texts).
float Text(const Face& f, float size, float x, float y, ImU32 color, const char* s, float shadow = 0, float max = 0,
           const char* end = nullptr) {
    const float w = Wide(f, size, s, end), h = size * f.line;
    if (max > 0 && w > max + 0.5f) {
        ++g_misfits;
        if (g_checking) std::printf("  \"%s\" is %.0f wide, its place %.0f\n", s, w, max);
    }
    const ImVec2 capital = Capital(f, size);
    const ImVec2 at(std::round(x * g_scale), std::round(y * g_scale - (capital.x + capital.y) / 2));
    if (shadow > 0) Draw()->AddText(f.font, h * g_scale, ImVec2(at.x, at.y + shadow * g_scale), Rgb(0, .65f), s, end);
    Draw()->AddText(f.font, h * g_scale, at, color, s, end);
    if (g_checking) Note(f, size, at, s, end);
    return w;
}
void Centred(const Face& f, float size, float x, float y, ImU32 color, const char* s, float max) {
    Text(f, size, x - Wide(f, size, s) / 2, y, color, s, 0, max);
}
// A text with one name in it.
[[gnu::format(printf, 1, 2)]] std::string Filled(const char* format, ...) {
    char text[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(text, sizeof text, format, args);
    va_end(args);
    return text;
}
// Text from outside (names, paths): cut in the middle when it is too long.
std::string Cut(const Face& f, float size, const char* s, float max) {
    const std::string text = s;
    if (Wide(f, size, s) <= max) return text;
    std::vector<size_t> starts;
    for (size_t i = 0; i < text.size(); ++i)
        if ((text[i] & 0xc0) != 0x80) starts.push_back(i);
    for (size_t keep = starts.size() - 1; keep > 3; --keep) {
        const size_t head = keep / 3, tail = keep - head;
        const std::string cut = text.substr(0, starts[head]) + "\u2026" + text.substr(starts[starts.size() - tail]);
        if (Wide(f, size, cut.c_str()) <= max) return cut;
    }
    return "\u2026";
}
// Several lines from the top y; returns their height. **bold** changes the face.
float Paragraph(float size, float x, float y, float width, float pitch, ImU32 color, const char* s, bool draw = true) {
    const float top = y;
    bool heavy = false;
    float at = x;
    y += pitch / 2;
    while (*s) {
        const Face& face = heavy ? g_slab_bold : g_slab;
        if (*s == '\n') { y += pitch, at = x, ++s; continue; }
        if (s[0] == '*' && s[1] == '*') { heavy = !heavy, s += 2; continue; }
        if (*s == ' ') { at += at > x ? Wide(face, size, " ") : 0, ++s; continue; }
        const char* end = s;
        while (*end && *end != ' ' && *end != '\n' && !(end[0] == '*' && end[1] == '*')) ++end;
        const float w = Wide(face, size, s, end);
        // A mark right after a bold word stays on its line.
        const bool glued = end - s == 1 && std::strchr(",.;:!?)", *s);
        if (at > x && at + w > x + width && !glued) y += pitch, at = x;
        if (w > width + 0.5f) ++g_misfits;
        if (draw) Text(face, size, at, y, color, s, 0, 0, end);
        at += w;
        s = end;
    }
    return y + pitch / 2 - top;
}
void DrawPicture(Picture& p, float x, float y, float w, float h, ImU32 tint = kWhite) {
    const ImVec2 a(std::round(x * g_scale), std::round(y * g_scale)), size(std::round(w * g_scale), std::round(h * g_scale));
    if (FitPicture(p, int(size.x), int(size.y)))
        Draw()->AddImage(ImTextureID(reinterpret_cast<uintptr_t>(p.view)), a, {a.x + size.x, a.y + size.y}, {0, 0}, {1, 1}, tint);
}
void ImageTo(int id, float x, float y, float w, float h) { DrawPicture(g_art[id - ART_FIRST], x, y, w, h); }
ImVec2 Size(int id) { return {g_art[id - ART_FIRST].w / 2, g_art[id - ART_FIRST].h / 2}; } // drawn at twice the design's
// Brush lettering at its own size.
void Word(int id, const char* name, float x, float y, ImU32 tint = kWhite) {
    const ImVec2 size = Size(id);
    DrawPicture(g_art[id - ART_FIRST], x, y, size.x, size.y, tint);
    if (g_checking) g_inks.push_back({x, y, x + size.x, y + size.y, g_layer, name});
}
void Fill(int id) { ImageTo(id, 0, 0, kWidth, kHeight); }

// ---- Shapes ----
void Box(float x, float y, float w, float h, ImU32 c, float round = 0) {
    Draw()->AddRectFilled(P(x, y), P(x + w, y + h), c, round * g_scale);
}
void Outline(float x, float y, float w, float h, ImU32 c, float thick, float round) {
    const float i = thick / 2;
    ImDrawList* d = Draw();
    d->PathRect(P(x + i, y + i), P(x + w - i, y + h - i), std::max(0.0f, round - i) * g_scale);
    d->PathStroke(c, thick * g_scale, ImDrawFlags_Closed);
}
void Panel(float x, float y, float w, float h) {
    for (int i = 0; i < 8; ++i) Box(x - 9 - float(i), y - 3 - float(i), w + 18 + float(i) * 2, h + 20 + float(i) * 2, Rgb(0, .055f), 27 + float(i));
    Box(x - 9, y - 9, w + 18, h + 18, Rgb(0x1b464d), 27);
    Box(x - 5, y - 5, w + 10, h + 10, Rgb(0xf3e9a1), 23);
    Box(x - 3, y - 3, w + 6, h + 6, Rgb(0xb98e28), 21);
    Box(x, y, w, h, Rgb(0x5e1500), 18);
    Box(x + 3, y + 3, w - 6, h - 6, Rgb(0x232121), 15);
    Box(x + 11, y + 11, w - 22, h - 22, kEdge);
    Box(x + 15, y + 15, w - 30, h - 30, kPaper);
    Holds("the panel", x + 15, y + 15, w - 30, h - 30, 12);
}
void Bar(float x, float y, float w, const char* text) {
    ImDrawList* d = Draw();
    d->PushClipRect(P(x, y), P(x + w, y + 34), true);
    Box(x, y, w, 34, kPurple);
    for (float at = x; at < x + w; at += 26)
        d->AddQuadFilled(P(at + 13, y), P(at + 26, y + 17), P(at + 13, y + 34), P(at, y + 17), Rgb(0x2f1b60));
    d->PopClipRect();
    Text(g_slab_bold, 20, x + 14, y + 17, kYellow, text, 2, w - 28);
    Holds("the bar", x, y, w, 34, 4);
}
void Dot(float x, float y, int state) {
    const ImU32 c = state == EOH_DOT_OK ? Rgb(0x58b80a) : state == EOH_DOT_BAD ? Rgb(0xd0281c) : state == EOH_DOT_WARN ? Rgb(0xe08a00) : kGrey;
    Draw()->AddCircleFilled(P(x, y), 6.5f * g_scale, Rgb(0, .72f));
    Draw()->AddCircleFilled(P(x, y), 4.6f * g_scale, c);
}

// ---- Things to press ----
bool g_blocked; // a message is over the screen
struct Hit { bool pressed, hot, focus; };
Hit Area(const char* id, float x, float y, float w, float h, bool enabled = true) {
    ImGui::SetCursorScreenPos(P(x, y));
    ImGui::BeginDisabled(!enabled || g_blocked);
    Hit r{};
    r.pressed = ImGui::InvisibleButton(id, P(w, h), ImGuiButtonFlags_EnableNav);
    r.hot = ImGui::IsItemHovered();
    r.focus = ImGui::IsItemFocused() && ImGui::GetIO().NavVisible;
    ImGui::EndDisabled();
    if (r.hot) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return r;
}
void Ring(float x, float y, float w, float h, float round) {
    Outline(x - 5, y - 5, w + 10, h + 10, kNight, 5, round + 5);
    Outline(x - 4, y - 4, w + 8, h + 8, kWhite, 3, round + 4);
}
// The yellow plate of the marked word, cut a little askew like the game's own, with the word in its middle.
void Plate(int word, const char* name, float x, float y, float w, float h, ImU32 fill = kYellow) {
    const auto at = [&](float px, float py) { return ImVec2(x + px * w, y + py * h); };
    const ImVec2 ink[] = {at(.04f, .051f), at(.99f, 0), at(.955f, .949f), at(0, 1)};
    ImVec2 paper[4], pixels[4];
    // The ink is 5 wide on every side, whatever the plate's size.
    const float in[4][2] = {{4, 5}, {-6, 5}, {-4, -5}, {6, -5}};
    for (int i = 0; i < 4; ++i) paper[i] = {ink[i].x + in[i][0], ink[i].y + in[i][1]}, pixels[i] = P(ink[i].x, ink[i].y);
    Draw()->AddConvexPolyFilled(pixels, 4, kNight);
    for (int i = 0; i < 4; ++i) pixels[i] = P(paper[i].x, paper[i].y);
    Draw()->AddConvexPolyFilled(pixels, 4, fill);
    if (g_checking) g_holders.push_back({{paper[0], paper[1], paper[2], paper[3]}, 5.5f, g_layer, "the yellow plate"});
    if (!word) return;
    const ImVec2 size = Size(word);
    Word(word, name, x + (w - size.x) / 2, y + (h - size.y) / 2, kNight);
}
constexpr ImU32 kHot = Rgb(0xfff88a);
// The screen's main button.
bool PlateButton(const char* id, int word, float x, float y, float w, float h) {
    const Hit hit = Area(id, x, y, w, h);
    if (hit.focus) Ring(x, y, w, h, 4);
    Plate(word, id, x, y, w, h, hit.hot ? kHot : kYellow);
    return hit.pressed;
}
float ButtonWidth(const char* text) { return Wide(g_slab, 21.5f, text) + 52; }
bool Button(const char* text, float x, float y, float w, bool strong = true) {
    constexpr float h = 46;
    const Hit hit = Area(text, x, y, w, h);
    if (hit.focus) Ring(x, y, w, h + 4, h / 2);
    Box(x, y + 4, w, h, kNight, h / 2);
    Box(x, y, w, h, kNight, h / 2);
    Box(x + 3, y + 3, w - 6, h - 6, strong ? (hit.hot ? Rgb(0x5636a8) : kPurple) : hit.hot ? kWhite : kCard, h / 2 - 3);
    Centred(g_slab, 21.5f, x + w / 2, y + h / 2, strong ? kWhite : kPurple, text, w - 30);
    Holds("its button", x + 3, y + 3, w - 6, h - 6, 5.5f);
    return hit.pressed;
}
bool Link(const char* id, const char* text, float size, float x, float y, ImU32 color, ImU32 hot) {
    const float w = Wide(g_slab, size, text), h = size * 1.5f;
    const Hit hit = Area(id, x - 4, y - h / 2, w + 8, h);
    if (hit.focus) Ring(x - 4, y - h / 2, w + 8, h, 4);
    const ImU32 c = hit.hot ? hot : color;
    Text(g_slab, size, x, y, c, text);
    Box(x, y + size * .58f, w, 1.4f, c); // below the g
    return hit.pressed;
}
bool PaperLink(const char* id, const char* text, float size, float x, float y) {
    return Link(id, text, size, x, y, kPurple, Rgb(0xa01060));
}
bool FootLink(const char* text, float x) { return Link(text, text, 22, x, 652, kWhite, kYellow); }
void Tick(float x, float y, float size) { // a check mark, centred
    ImDrawList* d = Draw();
    d->PathLineTo(P(x - .5f * size, y + .04f * size));
    d->PathLineTo(P(x - .14f * size, y + .42f * size));
    d->PathLineTo(P(x + .5f * size, y - .4f * size));
    d->PathStroke(kWhite, size * .23f * g_scale);
}
// A round mark for a result: a tick, or an exclamation mark.
void Mark(float x, float y, float radius, int state) {
    Draw()->AddCircleFilled(P(x, y), radius * g_scale,
                            state == EOH_DOT_OK ? Rgb(0x2f7404) : state == EOH_DOT_WARN ? kAmber : state == EOH_DOT_BAD ? kRed : kGrey);
    if (state == EOH_DOT_OK) Tick(x, y, radius * .9f);
    else { // drawn, not written: a dot and a stroke
        Box(x - radius * .13f, y - radius * .56f, radius * .26f, radius * .68f, kWhite, radius * .13f);
        Box(x - radius * .15f, y + radius * .28f, radius * .3f, radius * .3f, kWhite, radius * .15f);
    }
}
// How far the first setup is: three lamps, bottom middle.
void Steps(int now) {
    for (int i = 0; i < 3; ++i) {
        const float x = 562 + float(i) * 56, y = 646;
        for (int g = 8; i == now && g > 0; --g) Box(x - float(g), y - float(g), 44 + float(g) * 2, 12 + float(g) * 2, Rgb(0x8bff2a, .075f), 6 + float(g));
        Box(x, y, 44, 12, i <= now ? Rgb(0xf4ffdf) : Rgb(0xa8842e), 6);
        Box(x + 2, y + 2, 40, 8, i == now ? Rgb(0x74dd12) : i < now ? Rgb(0x3f8a06) : Rgb(0x5e4420), 4);
    }
}
// The yellow arrow bottom right: what the marked word does.
void Strip(const char* text) {
    constexpr float x = 778, y = 652, w = 470;
    ImDrawList* d = Draw();
    const ImVec2 arrow[] = {P(x + 3, y + 8), P(x + w - 38, y + 8), P(x + w - 38, y + 2), P(x + w - 3, y + 28),
                            P(x + w - 38, y + 54), P(x + w - 38, y + 48), P(x + 3, y + 48)};
    d->AddConcavePolyFilled(arrow, 7, kStrip);
    const auto stripe = [&](float a, float b, float c, float e) {
        d->AddQuadFilled(P(x + a, y + 8), P(x + b, y + 8), P(x + c, y + 48), P(x + e, y + 48), kNight);
    };
    stripe(14, 24, 31, 21), stripe(33, 40, 37, 30), stripe(49, 56, 51, 44);
    for (const ImVec2& point : arrow) d->PathLineTo(point);
    d->PathStroke(kNight, 3.5f * g_scale, ImDrawFlags_Closed);
    Text(g_slab, 22, x + 74, y + 28, kInk, text, 0, w - 74 - 34);
    Holds("the arrow", x + 58, y + 8, w - 58 - 20, 40, 6);
}
// A small card of paper in an ink frame; what it shows is up to the caller.
void Card(float x, float y, float w, float h, ImU32 paper = kPaper) {
    for (int i = 4; i > 0; --i) Box(x - float(i), y + 1, w + float(i) * 2, h + float(i) + 1, Rgb(0, .09f), 10 + float(i));
    Box(x, y, w, h, kNight, 10);
    Box(x + 2, y + 2, w - 4, h - 4, Rgb(0xb98e28), 8);
    Box(x + 4, y + 4, w - 8, h - 8, paper, 6);
    Holds("its card", x + 4, y + 4, w - 8, h - 8, 6);
}
void Star(float x, float y, float radius, ImU32 c) {
    ImVec2 points[10];
    for (int i = 0; i < 10; ++i) {
        const float a = (float(i) * 36 - 90) * 3.14159265f / 180, r = i % 2 ? radius * .45f : radius;
        points[i] = P(x + r * std::cos(a), y + r * std::sin(a));
    }
    Draw()->AddConcavePolyFilled(points, 10, c);
}
void Clock(float x, float y, float radius) {
    ImDrawList* d = Draw();
    d->AddCircleFilled(P(x, y), radius * g_scale, kNight);
    d->AddCircleFilled(P(x, y), (radius - 3) * g_scale, kPurple);
    d->AddCircleFilled(P(x, y), (radius - 7) * g_scale, kWhite);
    const ImVec2 hands[] = {P(x, y - radius * .48f), P(x, y), P(x + radius * .34f, y + radius * .2f)};
    d->AddPolyline(hands, 3, kNight, ImDrawFlags_None, 3 * g_scale);
}
// The box a name is typed in. True on Enter.
bool NameBox(float x, float y, float w, bool focus) {
    Box(x, y, w, 48, kPurple, 8);
    Box(x + 3, y + 3, w - 6, 42, kWhite, 5);
    ImGui::SetCursorScreenPos(P(x + 6, y + 6));
    ImGui::BeginDisabled(g_blocked);
    ImGui::PushFont(g_slab.font, 22 * g_slab.line * g_scale);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, 0u);
    ImGui::PushStyleColor(ImGuiCol_Text, kInk);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, Rgb(0x6b6470));
    ImGui::PushStyleColor(ImGuiCol_InputTextCursor, kInk);
    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, Rgb(0xb9a8ec));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, P(8, 4));
    ImGui::SetNextItemWidth((w - 12) * g_scale);
    if (focus) ImGui::SetKeyboardFocusHere();
    const bool enter = ImGui::InputTextWithHint("##name", Tr("Your name"), g_view->edit, sizeof g_view->edit,
                                                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(5);
    ImGui::PopFont();
    ImGui::EndDisabled();
    return enter;
}

// ---- Screens ----
void Act(int action, int number = 0, const char* text = "") { g_act(g_view, action, number, text); }
bool Accept() {
    return ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) ||
           ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false);
}
// Enter, or A on a controller, while no button is marked: the screen's main button.
bool MainKey() { return !g_blocked && !ImGui::GetIO().NavVisible && !ImGui::GetIO().WantTextInput && Accept(); }
bool BackKey() {
    return !g_blocked && (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false));
}

// What the player did last, how far the trophies are, and what is new.
constexpr float kCardY = 548, kCardW = 268, kCardH = 90;
constexpr float CardX(int i) { return 412 + float(i) * (kCardW + 16); }
void InfoCards(bool news_marked) {
    EohView& v = *g_view;
    const float y = kCardY, text = 82;
    float x = CardX(0);
    Card(x, y, kCardW, kCardH);
    Clock(x + 43, y + kCardH / 2, 25);
    Text(g_slab, 16, x + text, y + 22, kDim, Tr("Last played"));
    float day = 21; // "28 de septiembre" is a long one
    while (day > 18 && Wide(g_slab_bold, day, v.played) > kCardW - text - 16) day -= .25f;
    Text(g_slab_bold, day, x + text, y + 45, kInk, v.played, 0, kCardW - text - 12);
    Text(g_slab, 16, x + text, y + 68, kDim, v.played_time, 0, kCardW - text - 12);

    x = CardX(1);
    Card(x, y, kCardW, kCardH);
    if (g_trophy.w > 0) {
        Box(x + 14, y + 16, 58, 58, kNight, 5);
        DrawPicture(g_trophy, x + 17, y + 19, 52, 52);
    } else {
        Star(x + 43, y + kCardH / 2 + 2, 28, kNight), Star(x + 43, y + kCardH / 2 + 2, 22, Rgb(0xd9a520));
    }
    char count[48];
    std::snprintf(count, sizeof count, Tr("%d of %d trophies"), v.trophies, v.trophy_total);
    Text(g_slab_bold, 17, x + text, y + 20, kInk, count, 0, kCardW - text - 12);
    const float bar = kCardW - text - 16, done = v.trophy_total ? bar * float(v.trophies) / float(v.trophy_total) : 0;
    Box(x + text, y + 32, bar, 8, kNight, 4);
    if (done > 4) Box(x + text + 1.5f, y + 33.5f, done - 3, 5, Rgb(0x74dd12), 2.5f);
    float small = 15, room = bar; // a long one gets smaller letters, then a little more room, and then loses its "Next:"
    const char* next = v.trophy_next;
    while (Paragraph(small, 0, 0, room, 18, kDim, next, false) > 37) {
        const char* const mark = std::strstr(next, ": ");
        if (small > 13) small -= .25f;
        else if (room == bar) room += 5, small = 15;
        else if (mark && next == v.trophy_next) next = mark + 2, small = 15;
        else break;
    }
    Paragraph(small, x + text, y + 42, room, 18, kDim, next);

    x = CardX(2);
    Card(x, y, kCardW, kCardH, news_marked ? kYellow : kPaper);
    Star(x + 43, y + kCardH / 2 + 2, 28, kNight);
    Star(x + 43, y + kCardH / 2 + 2, 22, v.update[0] ? Rgb(0xe0218a) : kPurple);
    const std::string title = v.update[0] ? Filled(Tr("%s is out"), v.update) : v.test_build ? Tr("New in this build") : Filled(Tr("New in %s"), v.version);
    std::string first = title;
    first[0] = char(std::toupper(static_cast<unsigned char>(first[0])));
    Text(g_slab_bold, 18, x + text, y + 22, kInk, first.c_str(), 0, kCardW - text - 12);
    Paragraph(16, x + text, y + 34, kCardW - text - 12, 21, kInk, v.update[0] ? Tr("One press and it installs itself.") : v.news);
}

// One word is always marked, Play at first: Enter or A starts the game right away.
void Home() {
    EohView& v = *g_view;
    static int marked;
    Fill(ART_SCENE);
    ImageTo(ART_LOGO, 26, 40, 344, 344.0f * 748 / 1424);
    const std::string online = v.name[0] ? Filled(Tr("Singles and Doubles, as %s"), v.name) : Tr("Singles and Doubles, up to 4 players");
    const struct { const char* id; int word, action; float y, h; const char* text; } items[] = {
        {"Play", ART_PLAY, EOH_ACT_PLAY, 244, 100,
         v.files_dot == EOH_DOT_BAD ? Tr("Choose your game folder first") : v.picture_dot == EOH_DOT_BAD ? Tr("Your graphics driver needs a look") : Tr("Story, Free Battle and more")},
        {"Online", ART_ONLINE, EOH_ACT_ONLINE, 350, 74, online.c_str()},
        {"Settings", ART_SETTINGS, EOH_ACT_SETTINGS, 422, 74, Tr("Picture, name, saves, Steam")},
        {"Mods", ART_MODS, EOH_ACT_MODS, 494, 74, v.mods},
        {"Quit", ART_QUIT, EOH_ACT_QUIT, 566, 74, Tr("Close this window")},
        {"News", 0, EOH_ACT_UPDATE, kCardY, kCardH, v.update[0] ? Tr("Gets the new version") : Tr("Read what changed, on the web")},
    };
    constexpr int kCount = 6, kNews = 5;
    const auto key = [](std::initializer_list<ImGuiKey> keys) {
        return !g_blocked && std::any_of(keys.begin(), keys.end(), [](ImGuiKey k) { return ImGui::IsKeyPressed(k, true); });
    };
    static int left_from; // the word that was marked before the news
    if (key({ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown})) ++marked;
    if (key({ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp})) --marked;
    if (key({ImGuiKey_Tab})) marked += ImGui::GetIO().KeyShift ? -1 : 1;
    marked = (marked + kCount) % kCount;
    if (marked != kNews) left_from = marked;
    if (key({ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight})) marked = kNews;
    if (key({ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft})) marked = left_from;

    int chosen = -1;
    const ImVec2 moved = ImGui::GetIO().MouseDelta;
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav | ImGuiItemFlags_NoTabStop, true); // the arrows move the mark, not ImGui's
    for (int i = 0; i < kCount; ++i) {
        const auto& item = items[i];
        const Hit hit = i == kNews ? Area(item.id, CardX(2), item.y, kCardW, item.h) : Area(item.id, 26, item.y, 318, item.h);
        if (hit.hot && (moved.x != 0 || moved.y != 0)) marked = i;
        if (hit.pressed) marked = chosen = i;
    }
    ImGui::PopItemFlag();
    for (int i = 0; i < kNews; ++i) {
        // The plate is as wide as its word needs, so the word sits in the middle and never moves when it gets marked.
        const auto& item = items[i];
        const ImVec2 flat = Size(item.word + 1);
        if (i == marked) Plate(item.word + 1, item.id, 26, item.y, flat.x + 88, item.h);
        else Word(item.word, item.id, 70 - (i ? 2.6f : 3.3f), item.y + (item.h - flat.y) / 2 - (i ? 2.6f : 3.3f));
    }
    InfoCards(marked == kNews);
    Dot(50, 684, v.server_dot);
    Text(g_slab, 18, 70, 684, Rgb(0xffffff, .85f), v.server, 0, 270);
    Text(g_slab, 18, 412, 684, Rgb(0xffffff, .85f), v.version);
    Strip(Cut(g_slab, 22, items[marked].text, 362).c_str());
    if (chosen < 0 && !g_blocked && Accept()) chosen = marked;
    if (chosen >= 0) Act(items[chosen].action);
    else if (BackKey()) Act(EOH_ACT_QUIT);
}

void Dashes(float x, float y, float w, float h, float round, ImU32 c) {
    ImDrawList* d = Draw();
    d->PathRect(P(x, y), P(x + w, y + h), round * g_scale);
    std::vector<ImVec2> way(d->_Path.Data, d->_Path.Data + d->_Path.Size);
    d->PathClear();
    way.push_back(way.front());
    const float on = 7 * g_scale, off = 5 * g_scale;
    float left = on;
    bool ink = true;
    for (size_t i = 0; i + 1 < way.size(); ++i) {
        ImVec2 a = way[i];
        const ImVec2 b = way[i + 1];
        for (float length; (length = std::hypot(b.x - a.x, b.y - a.y)) > 0.01f;) {
            const float step = std::min(left, length);
            const ImVec2 to(a.x + (b.x - a.x) * step / length, a.y + (b.y - a.y) * step / length);
            if (ink) d->AddLine(a, to, c, 3 * g_scale);
            a = to, left -= step;
            if (left <= 0.01f) ink = !ink, left = ink ? on : off;
        }
    }
}
void FolderSign(float x, float y) { // 92 x 74
    ImDrawList* d = Draw();
    const auto shape = [&](float in, ImU32 c) {
        Box(x + 2 + in, y + 2 + in, 36 - in * 2, 40, c, 8 - in);
        const ImVec2 slope[] = {P(x + 28, y + 2 + in), P(x + 34 - in * .4f, y + 2 + in), P(x + 46, y + 14 + in), P(x + 46, y + 30), P(x + 28, y + 30)};
        d->AddConvexPolyFilled(slope, 5, c);
        Box(x + 2 + in, y + 12 + in, 88 - in * 2, 60 - in * 2, c, 8 - in);
    };
    shape(0, kNight), shape(4, kPurple);
    d->AddLine(P(x + 46, y + 28), P(x + 46, y + 53), kYellow, 6 * g_scale);
    d->PathLineTo(P(x + 34, y + 42)), d->PathLineTo(P(x + 46, y + 55)), d->PathLineTo(P(x + 58, y + 42));
    d->PathStroke(kYellow, 6 * g_scale);
}

void Files() {
    EohView& v = *g_view;
    Fill(ART_BACK);
    Word(ART_HEAD_FILES, "YOUR GAME", 60, 75);
    if (v.first) Steps(0);
    Panel(190, 196, 900, 390);
    Box(234, 237, 812, 256, kCard, 12);
    Dashes(235.5f, 238.5f, 809, 253, 12, kPurple);
    if (v.checking) {
        FolderSign(594, 268);
        Centred(g_slab, 32, 640, 380, kInk, Tr("Checking your game\u2026"), 760);
        const std::string folder = Cut(g_slab, 19, v.folder, 740);
        Centred(g_slab, 19, 640, 420, kDim, folder.c_str(), 0);
    } else if (!v.fix_title[0]) {
        FolderSign(594, 259);
        Centred(g_slab, 32, 640, 360, kInk, Tr("Drop your game folder here"), 760);
        Centred(g_slab, 22, 640, 397, kDim, Tr("or any folder it is in. We will find it."), 760);
        if (Button(Tr("Choose folder"), 523, 428, 234)) Act(EOH_ACT_PICK);
    } else {
        Mark(280, 276, 17, v.fix_dot);
        Text(g_slab_bold, 23, 312, 276, kInk, v.fix_title, 0, 710);
        // The message sets the size: a long one gets smaller letters.
        float size = 20, pitch = 27, h = 0;
        for (;; size -= .5f, pitch -= .7f) {
            h = Paragraph(size, 312, 0, 700, pitch, kInk, v.fix, false);
            if (h <= 84 || size <= 16) break;
        }
        if (h > 84) ++g_misfits;
        Paragraph(size, 312, 297, 700, pitch, kInk, v.fix);
        if (v.folder[0]) Text(g_slab, 17, 312, 404, kDim, Cut(g_slab, 17, v.folder, 700).c_str());
        float x = 312;
        const auto button = [&](const char* text, bool strong, int action) {
            const float w = ButtonWidth(text);
            if (Button(text, x, 430, w, strong)) Act(action);
            if (x + w > 1020) ++g_misfits; // the dashed line is at 1044
            x += w + 14;
        };
        button(Tr("Choose another folder"), !v.can_next, EOH_ACT_PICK);
        button(Tr("Check again"), false, EOH_ACT_RECHECK);
        if (v.can_anyway) button(Tr("Use it anyway"), false, EOH_ACT_ANYWAY);
    }
    const char* const need = Tr("Your own European PS4 copy, version 1.00.");
    const float need_w = Wide(g_slab, 21.5f, need);
    float x = 640 - (need_w + 8 + Wide(g_slab, 21.5f, Tr("Help"))) / 2;
    Text(g_slab, 21.5f, x, 517, kInk, need);
    if (PaperLink("which", Tr("Help"), 21.5f, x + need_w + 8, 517)) Act(EOH_ACT_FILES_HELP);
    static const char* const names[] = {"eboot.bin", "data", "sce_sys", "sce_module"};
    const bool checked = v.item[0] || v.item[1] || v.item[2] || v.item[3];
    const float gap = checked ? 22.0f : 0.0f, space = checked ? 20.0f : Wide(g_slab, 21.5f, ", ");
    float w = Wide(g_slab, 21.5f, Tr("Inside it:  ")) + space * 3;
    for (const char* name : names) w += gap + Wide(g_slab, 21.5f, name);
    x = 640 - w / 2;
    x += Text(g_slab, 21.5f, x, 545, kInk, Tr("Inside it:  "));
    for (int i = 0; i < 4; ++i) {
        if (checked) Mark(x + 8, 545, 8, v.item[i]);
        x += gap;
        x += Text(g_slab, 21.5f, x, 545, v.item[i] == EOH_DOT_BAD ? kRed : kInk, names[i]);
        if (!checked && i < 3) Text(g_slab, 21.5f, x, 545, kInk, ",");
        x += space;
    }
    const bool next = v.can_next && !v.checking;
    const bool back = FootLink(v.first ? Tr("Quit") : Tr("Back"), 190);
    if ((next && PlateButton("done", ART_DONE, 860, 608, 230, 88)) || (next && MainKey())) Act(EOH_ACT_NEXT);
    else if (back || BackKey()) Act(v.first ? EOH_ACT_QUIT : EOH_ACT_BACK);
    else if (!v.checking && MainKey()) Act(EOH_ACT_PICK);
    else if (!g_blocked && ImGui::IsKeyPressed(ImGuiKey_F5, false)) Act(EOH_ACT_RECHECK);
}

// The first setup's end: the game is complete and the picture settings are picked. Play is one press away.
void Found() {
    EohView& v = *g_view;
    // The maker's name is left out: "GeForce RTX 5070 Ti" fits.
    const char* const card = std::strncmp(v.card, "NVIDIA ", 7) ? v.card : v.card + 7;
    std::string picture = v.picture;
    if (const size_t at = picture.find(Tr(" with ")); at != picture.npos) picture[at] = '\n';
    Fill(ART_SCENE);
    Word(ART_HEAD_FOUND, "FOUND IT", 37, 71);
    // As high as its text.
    const float high = Paragraph(22, 0, 0, 226, 29, kInk, v.found, false) + Paragraph(22, 0, 0, 226, 29, kInk, picture.c_str(), false);
    Panel(28, 170, 312, high + 222);
    Mark(88, 228, 16, v.files_dot);
    Text(g_slab, 30, 116, 228, kInk, v.files_dot == EOH_DOT_OK ? Tr("All there") : Tr("Changed"), 0, 190);
    float y = 250;
    y += Paragraph(22, 72, y, 226, 29, kInk, v.found);
    Box(72, y + 14, 225, 2, kLine);
    y += 26;
    Text(g_slab, 22, 72, y + 14.5f, kInk, v.preset < 0 ? Tr("Picture:") : v.preset == v.suggested ? Tr("Best for this PC:") : Tr("You picked:"), 0, 226);
    y += 29;
    y += Paragraph(22, 72, y, 226, 29, kInk, picture.c_str()) + 4;
    Text(g_slab, 18, 72, y + 13, kDim, Cut(g_slab, 18, card, 226).c_str());
    if (PaperLink("change", Tr("Change"), 18, 72, y + 37)) Act(EOH_ACT_CHANGE_PICTURE);
    if (y + 50 > 521) ++g_misfits;
    Card(412, 552, 446, 134);
    Text(g_slab_bold, 20, 436, 577, kInk, Tr("Good to know"));
    const std::string know = Filled(Tr("**F1**, or **R3 + L2** on a controller, opens settings.\n**F12** saves a picture of the game.\n"
                                    "Your saves are in the **%s** folder."), v.data_folder);
    Paragraph(17, 436, 592, 404, 26, kInk, know.c_str());
    if (PlateButton("play", ART_PLAY_ON, 894, 569, 330, 100) || MainKey()) Act(EOH_ACT_PLAY);
    else if (FootLink(Tr("Back"), 28) || BackKey()) Act(EOH_ACT_BACK);
}

void PictureCards() {
    EohView& v = *g_view;
    Fill(ART_BACK);
    Word(ART_HEAD_PICTURE, "PICTURE", 60, 75);
    Panel(110, 196, 1060, 374);
    const std::string card = Filled(Tr("Your graphics card: %s"), v.card);
    Text(g_slab, 21, 148, 238, kInk, Cut(g_slab, 21, card.c_str(), 980).c_str());
    const struct { const char *name, *text; } cards[] = {
        {Tr("Low-end PC"), Tr("30 FPS at 720p. For slow or very old PCs.")},
        {Tr("Fast"), Tr("30 FPS at 1080p. For laptops and older PCs.")},
        {Tr("Balanced"), Tr("60 FPS at 1080p. For most graphics cards.")},
        {Tr("Sharp"), Tr("60 FPS at 1440p. For strong graphics cards.")},
    };
    const char* const gives[] = {Tr("Smooth motion"), Tr("Sharp picture"), Tr("Easy on the PC")};
    static const int marks[4][3] = {{1, 1, 4}, {1, 2, 3}, {4, 3, 2}, {4, 4, 1}};
    for (int i = 0; i < 4; ++i) {
        const float x = 148 + float(i) * 248, y = 270, w = 236, h = 210;
        const Hit hit = Area(cards[i].name, x, y, w, h);
        if (hit.focus) Ring(x, y, w, h, 12);
        const bool on = v.preset == i;
        for (int g = 6; on && g > 0; --g) Box(x - float(g), y - float(g), w + float(g) * 2, h + float(g) * 2, Rgb(0x8bff2a, .08f), 12 + float(g));
        const float b = on ? 4.0f : 2.0f;
        Box(x, y, w, h, on ? Rgb(0x3f8a06) : hit.hot ? kPurple : kEdge, 12);
        Box(x + b, y + b, w - b * 2, h - b * 2, on ? Rgb(0xf3ffe6) : hit.hot ? kWhite : kCard, 12 - b);
        const float top = v.suggested == i ? 13 : b; // the tag covers the first 13 pixels
        Holds("its card", x + b, y + top, w - b * 2, h - b - top, 8);
        Text(g_slab_bold, 23, x + 18, y + 33, kInk, cards[i].name);
        if (Paragraph(18, x + 18, y + 50, w - 36, 23, kInk, cards[i].text) > 70) ++g_misfits;
        for (int row = 0; row < 3; ++row) {
            const float at = y + 139 + float(row) * 24;
            Text(g_slab, 16, x + 18, at, kDim, gives[row], 0, 126);
            for (int pip = 0; pip < 4; ++pip)
                Box(x + 150 + float(pip) * 18, at - 5, 14, 10, pip < marks[i][row] ? (on ? kGreen : kPurple) : Rgb(0x4c5552, .22f), 3);
        }
        if (v.suggested == i) {
            const float tag = Wide(g_slab_bold, 15, Tr("Best for this PC")) + 24;
            const float tx = x + (w - tag) / 2; // on the card's top edge: four cards leave no room beside the name
            Box(tx, y - 13, tag, 26, kGreen, 13);
            Holds("its tag", tx, y - 13, tag, 26, 5);
            Text(g_slab_bold, 15, tx + 12, y, kWhite, Tr("Best for this PC"));
        }
        if (hit.pressed) Act(EOH_ACT_PRESET, i);
    }
    const char* const more =
        v.preset < 0 ? Tr("You have your own settings now; choosing one above replaces them. For single settings, press **F1** in the game, "
                       "or **R3 + L2** on a controller.")
                     : Tr("Every single setting is in the game's own menu: press **F1**, or **R3 + L2** on a controller.");
    Paragraph(19, 148, 515.5f - Paragraph(19, 0, 0, 980, 27, kInk, more, false) / 2, 980, 27, kInk, more); // midway below the cards
    const bool back = FootLink(Tr("Back"), 110);
    if (PlateButton("done", ART_DONE, 940, 602, 230, 88) || MainKey()) Act(EOH_ACT_FINISH);
    else if (back || BackKey()) Act(EOH_ACT_BACK);
}

void Settings() {
    EohView& v = *g_view;
    Fill(ART_BACK);
    Word(ART_HEAD_SETTINGS, "SETTINGS", 60, 75);
    Panel(190, 196, 900, 332);
    const auto row = [&](int n, const char* label, int dot, const char* value, const char* link, int action) {
        const float y = 237 + float(n) * 50;
        Text(g_slab, 21, 234, y, kDim, label, 0, 170);
        float x = 410;
        if (dot != EOH_DOT_NONE) Dot(x + 7, y, dot), x += 26;
        const float link_w = link ? Wide(g_slab, 21, link) : 0;
        Text(g_slab, 21, x, y, kInk, Cut(g_slab, 21, value, 1046 - link_w - 24 - x).c_str());
        if (link && PaperLink(label, link, 21, 1046 - link_w, y)) Act(action);
        if (n < 5) Box(234, y + 24, 812, 2, kLine);
    };
    const bool bad = v.picture_dot == EOH_DOT_BAD;
    row(0, Tr("Picture"), v.picture_dot, v.picture, bad ? Tr("Fix this") : Tr("Change"), bad ? EOH_ACT_CARD_HELP : EOH_ACT_CHANGE_PICTURE);
    row(1, Tr("Online name"), EOH_DOT_NONE, v.name[0] ? v.name : Tr("Not chosen yet"), v.name[0] ? Tr("Change") : Tr("Choose"), EOH_ACT_CHANGE_NAME);
    row(2, Tr("Online"), v.server_dot, v.server, v.server_dot == EOH_DOT_BAD ? Tr("Try again") : nullptr, EOH_ACT_SERVER);
    row(3, Tr("Game files"), v.files_dot, v.files, Tr("Change"), EOH_ACT_CHANGE_FILES);
    row(4, Tr("Saves"), v.saves_dot, v.saves_line, Tr("Manage"), EOH_ACT_SAVES);
    row(5, Tr("Screenshots"), EOH_DOT_NONE, v.shots, Tr("Open folder"), EOH_ACT_SHOTS);
    float x = 190;
    const auto button = [&](const char* text, int action) {
        const float w = ButtonWidth(text);
        if (Button(text, x, 560, w, false)) Act(action);
        x += w + 16;
    };
    button(Tr("Add to Steam"), EOH_ACT_STEAM);
    button(Tr("Report a problem"), EOH_ACT_REPORT);
    button(Tr("Help and credits"), EOH_ACT_HELP);
    const std::string version = v.up_to_date ? Filled(Tr("%s, up to date"), v.version) : std::string(v.version);
    Text(g_slab, 18, 1090 - Wide(g_slab, 18, version.c_str()), 652, Rgb(0xffffff, .85f), version.c_str());
    if (FootLink(Tr("Back"), 190) || BackKey()) Act(EOH_ACT_BACK);
}

// The backups of the saves, newest first, in two columns. The marked one is what Restore puts back.
constexpr float kSaveH = 44, kSavePitch = 54;
float SavesHeight() { return float(std::min(5, (g_view->save_count + 1) / 2)) * kSavePitch + 8; }
void SavesList(float x, float y, float w) {
    EohView& v = *g_view;
    const int rows = (v.save_count + 1) / 2;
    const float card = (w - 16) / 2;
    for (int i = 0; i < v.save_count; ++i) {
        const float cx = x + float(i / rows) * (card + 16), cy = y + float(i % rows) * kSavePitch;
        const bool now = i == v.save_now, on = i == v.save_pick;
        ImGui::PushID(i);
        const Hit hit = Area("save", cx, cy, card, kSaveH, !now);
        ImGui::PopID();
        if (hit.focus) Ring(cx, cy, card, kSaveH, 8);
        for (int g = 5; on && g > 0; --g) Box(cx - float(g), cy - float(g), card + float(g) * 2, kSaveH + float(g) * 2, Rgb(0x8bff2a, .08f), 8 + float(g));
        const float b = on ? 3.0f : 2.0f;
        if (!now) {
            Box(cx, cy, card, kSaveH, on ? Rgb(0x3f8a06) : hit.hot ? kPurple : kEdge, 8);
            Box(cx + b, cy + b, card - b * 2, kSaveH - b * 2, on ? Rgb(0xf3ffe6) : hit.hot ? kWhite : kCard, 8 - b);
        } else Outline(cx, cy, card, kSaveH, kLine, 2, 8);
        Holds("its card", cx + b, cy + b, card - b * 2, kSaveH - b * 2, 5.5f);
        Text(g_slab, 19, cx + 16, cy + kSaveH / 2, now ? kDim : kInk, v.saves[i]);
        if (now) Text(g_slab, 16, cx + card - 16 - Wide(g_slab, 16, Tr("in use")), cy + kSaveH / 2, kDim, Tr("in use"));
        if (hit.pressed) Act(EOH_ACT_SAVE_PICK, i);
    }
}

void Notice(bool opened) {
    EohView& v = *g_view;
    Box(0, 0, kWidth, kHeight, Rgb(0x0b0716, .62f));
    const float w = 720, x = (kWidth - w) / 2, text_w = w - 72;
    const float text_h = Paragraph(19, 0, 0, text_w, 26, kInk, v.notice_text, false);
    const float h = 82 + text_h + (v.notice_input ? 68 : 0) + (v.notice_saves ? SavesHeight() : 0) + (v.notice_bar ? 40 : 0) + (v.button_count ? 70 : 0) + 30, y = std::max(44.0f, (kHeight - h) / 2);
    if (y + h > kHeight - 20) ++g_misfits;
    Panel(x, y, w, h);
    Bar(x + 26, y + 26, w - 52, v.notice_title);
    Paragraph(19, x + 36, y + 78, text_w, 26, kInk, v.notice_text);
    float at = y + 92 + text_h;
    bool enter = false;
    const bool typing = v.notice_input && ImGui::GetIO().WantTextInput;
    if (v.notice_input) {
        enter = NameBox(x + 36, at, 300, opened);
        Paragraph(17, x + 354, at + 1, text_w - 318, 23, v.edit_problem[0] ? kRed : kInk,
                  v.edit_problem[0] ? v.edit_problem : Tr("3 to 16 letters or numbers.\nOther players see this."));
        at += 68;
    }
    if (v.notice_saves) SavesList(x + 36, at, text_w), at += SavesHeight();
    if (v.notice_bar) {
        const float done = (text_w - 6) * float(std::clamp(v.progress, 0, 1000)) / 1000;
        Box(x + 36, at, text_w, 22, kNight, 11);
        if (done > 16) Box(x + 39, at + 3, done, 16, Rgb(0x74dd12), 8);
        at += 40;
    }
    float right = x + w - 36;
    int pressed = -1;
    for (int i = 0; i < v.button_count; ++i) {
        const float bw = std::max(110.0f, ButtonWidth(v.buttons[i].label));
        right -= bw;
        // The marker comes along from what opened this message: otherwise Enter and a controller's A stay behind it.
        if (opened && i == 0 && !v.notice_input) ImGui::SetKeyboardFocusHere();
        if (Button(v.buttons[i].label, right, at + 4, bw, i == 0)) pressed = i;
        right -= 12;
    }
    if (opened || !v.button_count) return;
    if (pressed < 0 && (enter || (!typing && !ImGui::GetIO().NavVisible && Accept()))) pressed = 0;
    if (pressed >= 0) {
        v.notice = 0;
        Act(v.buttons[pressed].action);
    } else if (BackKey()) {
        v.notice = 0;
        Act(EOH_ACT_CLOSE);
    }
}

// The window has no frame of Windows' own: its two buttons, top right. The strip beside them moves it (Procedure).
constexpr float kTitleHeight = 40, kTitleButtons = 88;
void TitleButtons() {
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav | ImGuiItemFlags_NoTabStop, true);
    const float x = kWidth - kTitleButtons;
    const Hit small = Area("minimize", x, 0, 44, 32), close = Area("close", x + 44, 0, 44, 32, !g_view->busy);
    ImGui::PopItemFlag();
    Box(x, 0, 44, 32, small.hot ? Rgb(0x3c237a) : Rgb(0x0b0716, .45f));
    Box(x + 44, 0, 44, 32, close.hot ? Rgb(0xc42b1c) : Rgb(0x0b0716, .45f));
    Box(x + 15, 15, 14, 2, kWhite);
    const float cx = x + 66, cy = 16, r = 5.3f;
    Draw()->AddLine(P(cx - r, cy - r), P(cx + r, cy + r), kWhite, 2 * g_scale);
    Draw()->AddLine(P(cx - r, cy + r), P(cx + r, cy - r), kWhite, 2 * g_scale);
    if (small.pressed) ShowWindow(g_window, SW_MINIMIZE);
    if (close.pressed) Act(EOH_ACT_QUIT);
}

void Screen() {
    static int last_notice;
    static char last_title[sizeof g_view->notice_title];
    EohView& v = *g_view;
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("launcher", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                          ImGuiWindowFlags_NoBackground);
    const int notice = v.notice; // an action below may open one: it is drawn from the next frame on
    const std::string shown = v.notice_title;
    g_blocked = notice != 0;
    switch (v.screen) {
    case EOH_SCREEN_HOME: Home(); break;
    case EOH_SCREEN_FILES: Files(); break;
    case EOH_SCREEN_FOUND: Found(); break;
    case EOH_SCREEN_PICTURE: PictureCards(); break;
    case EOH_SCREEN_SETTINGS: Settings(); break;
    }
    g_blocked = false;
    if (notice) {
        ImGui::PushID("notice");
        g_layer = 1;
        Notice(!last_notice || std::strcmp(last_title, v.notice_title)); // or one message after another
        g_layer = 0;
        ImGui::PopID();
    }
    TitleButtons();
    last_notice = notice;
    if (notice != 0) std::snprintf(last_title, sizeof last_title, "%s", shown.c_str());
    ImGui::End();
}

// ---- Window ----
// With a caption, for its shadow and the minimize animation; WM_NCCALCSIZE leaves no room for one.
constexpr DWORD kStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
void MakeTarget() {
    ID3D11Texture2D* back = nullptr;
    if (SUCCEEDED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back)))) g_device->CreateRenderTargetView(back, nullptr, &g_target);
    Release(back);
}
// The design's size at this screen's scaling, smaller where the screen has no room for it.
float ScaleFor(HMONITOR monitor, UINT dpi) {
    MONITORINFO info{};
    info.cbSize = sizeof info;
    float scale = float(dpi) / 96.0f;
    if (GetMonitorInfoW(monitor, &info))
        scale = std::min({scale, float(info.rcWork.right - info.rcWork.left) / kWidth, float(info.rcWork.bottom - info.rcWork.top) / kHeight});
    return std::max(scale, 0.5f);
}
SIZE WindowSize(float scale) { return {LONG(std::lround(kWidth * scale)), LONG(std::lround(kHeight * scale))}; }
LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(window, message, w, l)) return TRUE;
    switch (message) {
    case WM_NCCALCSIZE: return 0; // all of it is ours
    case WM_NCACTIVATE: return DefWindowProcW(window, message, w, -1); // without drawing a caption
    case WM_NCHITTEST: {
        POINT at{short(LOWORD(l)), short(HIWORD(l))};
        ScreenToClient(window, &at);
        return float(at.y) < kTitleHeight * g_scale && float(at.x) < (kWidth - kTitleButtons) * g_scale ? HTCAPTION : HTCLIENT;
    }
    case WM_SIZE:
        if (w != SIZE_MINIMIZED) g_resize_w = LOWORD(l), g_resize_h = HIWORD(l);
        return 0;
    case WM_DPICHANGED: {
        const RECT* r = reinterpret_cast<RECT*>(l);
        g_scale = ScaleFor(MonitorFromRect(r, MONITOR_DEFAULTTONEAREST), LOWORD(w));
        const SIZE size = WindowSize(g_scale);
        SetWindowPos(window, nullptr, r->left, r->top, size.cx, size.cy, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_DROPFILES: {
        const HDROP drop = reinterpret_cast<HDROP>(w);
        const UINT length = DragQueryFileW(drop, 0, nullptr, 0);
        std::wstring path(size_t(length) + 1, L'\0');
        DragQueryFileW(drop, 0, path.data(), length + 1);
        DragFinish(drop);
        std::string text(size_t(length) * 3 + 1, '\0');
        WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, text.data(), int(text.size()), nullptr, nullptr);
        if (!g_view->notice) Act(EOH_ACT_DROPPED, 0, text.c_str());
        return 0;
    }
    case WM_CLOSE:
        if (!g_view->busy) Act(EOH_ACT_QUIT);
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}
bool OpenWindow(HINSTANCE instance, bool visible) {
    WNDCLASSEXW c{};
    c.cbSize = sizeof c;
    c.lpfnWndProc = Procedure;
    c.hInstance = instance;
    c.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    c.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
    c.lpszClassName = L"EyesOfHeavenLauncher";
    RegisterClassExW(&c);
    const HMONITOR monitor = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    const UINT dpi = GetDpiForSystem();
    if (visible) g_scale = ScaleFor(monitor, dpi);
    const SIZE size = WindowSize(g_scale);
    MONITORINFO info{};
    info.cbSize = sizeof info;
    GetMonitorInfoW(monitor, &info);
    const RECT& r = info.rcWork;
    g_window = CreateWindowExW(0, c.lpszClassName, L"Eyes of Heaven", kStyle, r.left + (r.right - r.left - size.cx) / 2,
                               r.top + (r.bottom - r.top - size.cy) / 2, size.cx, size.cy, nullptr, nullptr, instance, nullptr);
    if (!g_window) return false;
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(g_window, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
    DragAcceptFiles(g_window, visible);
    return true;
}
bool OpenDevice(bool software) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    for (const D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
        if (software && type != D3D_DRIVER_TYPE_WARP) continue;
        if (SUCCEEDED(D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION,
                                        &g_device, nullptr, &g_context)))
            return true;
    }
    return false;
}
bool OpenSwapChain() {
    IDXGIDevice* dxgi = nullptr;
    IDXGIAdapter* adapter = nullptr;
    IDXGIFactory* factory = nullptr;
    DXGI_SWAP_CHAIN_DESC d{};
    d.BufferCount = 2;
    d.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.OutputWindow = g_window;
    d.SampleDesc.Count = 1;
    d.Windowed = TRUE;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    bool ok = SUCCEEDED(g_device->QueryInterface(IID_PPV_ARGS(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter)) &&
              SUCCEEDED(adapter->GetParent(IID_PPV_ARGS(&factory)));
    if (ok) {
        ok = SUCCEEDED(factory->CreateSwapChain(g_device, &d, &g_swap));
        factory->MakeWindowAssociation(g_window, DXGI_MWA_NO_ALT_ENTER);
    }
    Release(factory), Release(adapter), Release(dxgi);
    if (ok) MakeTarget();
    return ok && g_target;
}
bool OpenImGui() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowPadding = {0, 0}, s.WindowMinSize = {1, 1};
    s.WindowBorderSize = 0, s.DisabledAlpha = 1.0f;
    s.Colors[ImGuiCol_NavCursor] = {0, 0, 0, 0}; // Ring() marks the button
    LoadFonts();
    return ImGui_ImplWin32_Init(g_window) && ImGui_ImplDX11_Init(g_device, g_context) && OpenPictures();
}
void CloseDevice() {
    for (Picture& p : g_art) Release(p.view);
    Release(g_trophy.view); // made again when they are drawn
    Release(g_target), Release(g_swap), Release(g_context), Release(g_device);
}
void CloseAll() {
    if (ImGui::GetCurrentContext()) {
        if (ImGui::GetIO().BackendRendererUserData) ImGui_ImplDX11_Shutdown();
        if (ImGui::GetIO().BackendPlatformUserData) ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
    }
    CloseDevice();
    Release(g_wic);
    if (g_window) DestroyWindow(g_window);
    g_window = nullptr;
}
void OneFrame(const ImVec2* size = nullptr) {
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    if (size) {
        ImGui::GetIO().DisplaySize = *size;
        ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    }
    ImGui::NewFrame();
    g_misfits = 0;
    g_inks.clear(), g_holders.clear();
    if (g_trophy.data != g_view->trophy_picture) OpenPicture(g_trophy, g_view->trophy_picture, g_view->trophy_bytes);
    Screen();
    ImGui::Render();
    const float clear[] = {.227f, .09f, .325f, 1};
    g_context->OMSetRenderTargets(1, &g_target, nullptr);
    g_context->ClearRenderTargetView(g_target, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

bool SavePng(const BYTE* pixels, UINT pitch, UINT w, UINT h, const wchar_t* path) {
    IWICImagingFactory* wic = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    std::vector<BYTE> rows(size_t(w) * h * 3);
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) std::memcpy(&rows[(size_t(y) * w + x) * 3], pixels + size_t(y) * pitch + size_t(x) * 4, 3);
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    const bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
                    SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path, GENERIC_WRITE)) &&
                    SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
                    SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
                    SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(w, h)) && SUCCEEDED(frame->SetPixelFormat(&format)) &&
                    format == GUID_WICPixelFormat24bppBGR && SUCCEEDED(frame->WritePixels(h, w * 3, UINT(rows.size()), rows.data())) &&
                    SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
    Release(frame), Release(encoder), Release(stream), Release(wic);
    return ok;
}
} // namespace

extern "C" HWND eoh_ui_window(void) { return g_window; }

extern "C" int eoh_ui_run(HINSTANCE instance, EohView* view, EohAction act) {
    g_view = view, g_act = act;
    if (!OpenWindow(instance, true) || !OpenDevice(false) || !OpenSwapChain() || !OpenImGui()) {
        CloseAll();
        return 0;
    }
    bool shown = false;
    ULONGLONG lively = 0; // every screen refresh until then; after that a few times a second
    int last[3] = {-1, -1, -1};
    while (!view->quit) {
        if (view->hidden || GetTickCount64() >= lively)
            MsgWaitForMultipleObjectsEx(0, nullptr, view->hidden ? 250 : 100, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
            if (m.message == WM_QUIT) view->quit = 1;
            lively = GetTickCount64() + 700;
        }
        act(view, EOH_ACT_TICK, 0, "");
        if (view->quit) break;
        if (view->hidden) {
            if (shown) ShowWindow(g_window, SW_HIDE);
            shown = false;
            continue;
        }
        const int now[3] = {view->screen, view->notice, view->busy};
        if (std::memcmp(now, last, sizeof now)) {
            std::memcpy(last, now, sizeof now);
            lively = GetTickCount64() + 700;
        }
        if (IsIconic(g_window)) continue;
        if (g_resize_w && g_resize_h) {
            Release(g_target);
            g_swap->ResizeBuffers(0, g_resize_w, g_resize_h, DXGI_FORMAT_UNKNOWN, 0);
            MakeTarget();
            g_resize_w = g_resize_h = 0;
        }
        if (!g_target) break;
        OneFrame();
        const HRESULT r = g_swap->Present(1, 0);
        if (r == DXGI_ERROR_DEVICE_REMOVED || r == DXGI_ERROR_DEVICE_RESET) {
            // The graphics driver restarted (an update, a crash): start the drawing again.
            ImGui_ImplDX11_Shutdown();
            CloseDevice();
            if (!OpenDevice(false) || !OpenSwapChain() || !ImGui_ImplDX11_Init(g_device, g_context)) break;
        }
        if (!shown) {
            // Shown once its first picture is there: no white flash.
            ShowWindow(g_window, SW_SHOW);
            SetForegroundWindow(g_window);
            shown = true;
        }
    }
    const int ended = view->quit;
    CloseAll();
    return ended;
}

extern "C" int eoh_ui_picture(HINSTANCE instance, EohView* view, float scale, const wchar_t* png) {
    g_view = view, g_act = [](EohView*, int, int, const char*) {};
    g_scale = scale;
    g_trophy = {};
    const ImVec2 size(std::round(kWidth * scale), std::round(kHeight * scale));
    ID3D11Texture2D *target = nullptr, *copy = nullptr;
    D3D11_TEXTURE2D_DESC d{};
    d.Width = UINT(size.x), d.Height = UINT(size.y), d.MipLevels = 1, d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM, d.SampleDesc.Count = 1, d.BindFlags = D3D11_BIND_RENDER_TARGET;
    bool ok = OpenWindow(instance, false) && OpenDevice(true) && SUCCEEDED(g_device->CreateTexture2D(&d, nullptr, &target)) &&
              SUCCEEDED(g_device->CreateRenderTargetView(target, nullptr, &g_target)) && OpenImGui();
    if (ok) {
        for (int frame = 0; frame < 3; ++frame) {
            g_checking = frame == 2;
            OneFrame(&size);
        }
        CheckInks();
        g_checking = false;
        D3D11_MAPPED_SUBRESOURCE map{};
        d.BindFlags = 0, d.Usage = D3D11_USAGE_STAGING, d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ok = SUCCEEDED(g_device->CreateTexture2D(&d, nullptr, &copy));
        if (ok) g_context->CopyResource(copy, target);
        ok = ok && SUCCEEDED(g_context->Map(copy, 0, D3D11_MAP_READ, 0, &map));
        if (ok) {
            ok = SavePng(static_cast<const BYTE*>(map.pData), map.RowPitch, d.Width, d.Height, png);
            g_context->Unmap(copy, 0);
        }
    }
    Release(copy), Release(target);
    CloseAll();
    return ok ? g_misfits : -1;
}
