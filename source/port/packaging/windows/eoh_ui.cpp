// SPDX-License-Identifier: GPL-2.0-or-later
// The launcher's window (eoh_ui.h). Everything is placed in the design's units, 1280 x 720, and scaled to the
// screen. The backgrounds and the brush lettering are pictures (launcher_art); the rest is drawn here.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "eoh_texts.h"
#include "eoh_ui.h"
#include "eoh_setup.h"
#include "eoh_pad.h"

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
constexpr ImU32 kInk = Rgb(0x0b0716), kWhite = Rgb(0xffffff), kGold = Rgb(0xffe890), kText = Rgb(0xf2eef8), kDim = Rgb(0xc0b8d4),
                kGreen = Rgb(0x52e65e), kAmber = Rgb(0xffb838), kRed = Rgb(0xe8354f);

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
// A word in another language is 100 further on for each (eoh_texts.h's order); the ones without a picture there are the
// same as in English.
enum { ART_FIRST = 111, ART_HOME = ART_FIRST, ART_HOME_DIO, ART_PANEL, ART_PANEL_CYAN, ART_LOGO, ART_CURSOR, ART_CLOCK, ART_TROPHY, ART_STAR,
       ART_ARROW, ART_ARROW_ONLINE, ART_ARROW_DIO, ART_SEAM_PLAY, ART_SEAM_ONLINE, ART_SEAM_SETUP, ART_SEAM_DIO, ART_PLAY, ART_ONLINE,
       ART_MODS, ART_QUIT, ART_DONE, ART_HEAD_FILES, ART_HEAD_FOUND, ART_HEAD_PICTURE, ART_HEAD_SETTINGS, ART_END };
// Each is shrunk to the very pixels it covers, by a filter that weighs every pixel of the original, and drawn one to
// one: ImGui's sampler reads only the full-size copy and skips the pixels between, which leaves jagged edges.
struct Picture {
    const void* data;
    UINT bytes;
    float w, h;
    ID3D11ShaderResourceView* view;
    int at_w, at_h; // view's size
};
Picture g_art[ART_END - ART_FIRST];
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
// To another size: every new pixel weighs all the old ones it covers (Lanczos, three lobes). Windows' own scaler weighs
// them so roughly that thin lines and lettering get steps.
using Four = float __attribute__((vector_size(16)));
void Resize(const std::vector<BYTE>& from, int fw, int fh, std::vector<BYTE>& to, int w, int h) {
    struct Weights { std::vector<int> first; std::vector<float> weight; int count; };
    const auto weigh = [](int old_size, int new_size) {
        const float step = float(old_size) / float(new_size), wide = std::max(step, 1.0f), reach = 3 * wide;
        Weights r{std::vector<int>(size_t(new_size)), {}, int(std::ceil(reach)) * 2 + 1};
        r.weight.assign(size_t(new_size) * size_t(r.count), 0);
        for (int i = 0; i < new_size; ++i) {
            const float middle = (float(i) + .5f) * step - .5f;
            const int first = int(std::ceil(middle - reach));
            float sum = 0;
            float* const out = &r.weight[size_t(i) * size_t(r.count)];
            r.first[size_t(i)] = first;
            for (int k = 0; k < r.count; ++k) {
                const float x = std::fabs(float(first + k) - middle) / wide * 3.14159265f;
                out[k] = x < 1e-4f ? 1 : x >= 3 * 3.14159265f ? 0 : 3 * std::sin(x) * std::sin(x / 3) / (x * x);
                sum += out[k];
            }
            for (int k = 0; k < r.count; ++k) out[k] /= sum;
        }
        return r;
    };
    const Weights across = weigh(fw, w), down = weigh(fh, h);
    std::vector<Four> line(static_cast<size_t>(fw)), rows(size_t(w) * size_t(fh));
    for (int y = 0; y < fh; ++y) {
        const BYTE* in = &from[size_t(y) * size_t(fw) * 4];
        for (int x = 0; x < fw; ++x, in += 4) line[size_t(x)] = Four{float(in[0]), float(in[1]), float(in[2]), float(in[3])};
        for (int x = 0; x < w; ++x) {
            Four sum{};
            const float* const weight = &across.weight[size_t(x) * size_t(across.count)];
            for (int k = 0; k < across.count; ++k) sum += line[size_t(std::clamp(across.first[size_t(x)] + k, 0, fw - 1))] * weight[k];
            rows[size_t(y) * size_t(w) + size_t(x)] = sum;
        }
    }
    std::vector<Four> sums(static_cast<size_t>(w));
    for (int y = 0; y < h; ++y) {
        std::fill(sums.begin(), sums.end(), Four{});
        for (int k = 0; k < down.count; ++k) {
            const float weight = down.weight[size_t(y) * size_t(down.count) + size_t(k)];
            if (weight == 0) continue;
            const Four* const row = &rows[size_t(std::clamp(down.first[size_t(y)] + k, 0, fh - 1)) * size_t(w)];
            for (int x = 0; x < w; ++x) sums[size_t(x)] += row[x] * weight;
        }
        BYTE* out = &to[size_t(y) * size_t(w) * 4];
        for (int x = 0; x < w; ++x, out += 4) {
            const Four& c = sums[size_t(x)]; // the colour is premultiplied: divided again, by what it is see-through
            const float alpha = std::clamp(c[3], 0.0f, 255.0f);
            for (int i = 0; i < 3; ++i) out[i] = alpha < .5f ? BYTE(0) : BYTE(std::clamp(c[i] * 255 / alpha, 0.0f, 255.0f) + .5f);
            out[3] = BYTE(alpha + .5f);
        }
    }
}
bool FitPicture(Picture& p, int w, int h) {
    if (p.view && p.at_w == w && p.at_h == h) return true;
    Release(p.view);
    if (!p.data || w <= 0 || h <= 0) return false;
    // Premultiplied while it shrinks: the colour of see-through pixels must not leak into the edges.
    IWICBitmapFrameDecode* frame = Decode(p);
    IWICFormatConverter* source = nullptr;
    const int fw = int(p.w), fh = int(p.h);
    std::vector<BYTE> whole(size_t(fw) * size_t(fh) * 4), pixels(size_t(w) * size_t(h) * 4);
    const bool ok = frame && SUCCEEDED(g_wic->CreateFormatConverter(&source)) &&
                    SUCCEEDED(source->Initialize(frame, GUID_WICPixelFormat32bppPRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
                    SUCCEEDED(source->CopyPixels(nullptr, UINT(fw) * 4, UINT(whole.size()), whole.data()));
    Release(source), Release(frame);
    if (ok) Resize(whole, fw, fh, pixels, w, h);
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
// one into the other. track: the room between the letters, in the design's units.
struct Face { ImFont* font; float line, track; };
Face g_serif, g_italic, g_body, g_semi, g_bold, g_mono;
struct FontFile { const char* name; float line; };
Face LoadFace(std::initializer_list<FontFile> files, bool folders = false) {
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
    for (const FontFile& file : files)
        if (ImFont* font = add(file.name, false)) {
            // Folder names can hold Japanese, Chinese or Korean.
            if (folders)
                for (const char* more : {"YuGothM.ttc", "msyh.ttc", "malgun.ttf"}) add(more, true);
            return {font, file.line, 0};
        }
    return {ImGui::GetIO().Fonts->AddFontDefault(), 1.0f, 0};
}
void LoadFonts() {
    g_serif = LoadFace({{"palab.ttf", 1.0161f}, {"georgiab.ttf", 1.1362f}, {"segoeuib.ttf", 1.3301f}});
    g_italic = LoadFace({{"palabi.ttf", 1.0161f}, {"georgiaz.ttf", 1.1362f}, {"segoeuib.ttf", 1.3301f}});
    g_body = LoadFace({{"segoeui.ttf", 1.3301f}, {"arial.ttf", 1.117f}}, true);
    g_semi = LoadFace({{"seguisb.ttf", 1.3301f}, {"segoeuib.ttf", 1.3301f}, {"arialbd.ttf", 1.117f}});
    g_bold = LoadFace({{"segoeuib.ttf", 1.3301f}, {"arialbd.ttf", 1.117f}});
    g_mono = LoadFace({{"consola.ttf", 1.0f}, {"segoeui.ttf", 1.3301f}}, true);
}
Face Tracked(const Face& f, float track) { return {f.font, f.line, track}; }

ImDrawList* Draw() { return ImGui::GetWindowDrawList(); }
ImVec2 P(float x, float y) { return {x * g_scale, y * g_scale}; }
const char* NextLetter(const char* s, const char* end) {
    unsigned code = 0;
    return s + ImTextCharFromUtf8(&code, s, end);
}
float Wide(const Face& f, float size, const char* s, const char* end = nullptr) {
    float w = f.font->CalcTextSizeA(size * f.line * g_scale, FLT_MAX, 0.0f, s, end).x / g_scale;
    if (f.track != 0) {
        if (!end) end = s + std::strlen(s);
        for (bool first = true; s < end; s = NextLetter(s, end), first = false) w += first ? 0 : f.track;
    }
    return w;
}
// The largest size up to `size` a text of ours fits its place in.
float Fit(const Face& f, float size, const char* s, float max, float least) {
    while (size > least && Wide(f, size, s) > max) size -= .25f;
    return size;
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
// One line, its capitals centred on y. max: the width it must fit in (the launcher's own texts).
float Text(const Face& f, float size, float x, float y, ImU32 color, const char* s, float max = 0, const char* end = nullptr) {
    const float w = Wide(f, size, s, end), h = size * f.line * g_scale;
    if (max > 0 && w > max + 0.5f) {
        ++g_misfits;
        if (g_checking) std::printf("  \"%s\" is %.0f wide, its place %.0f\n", s, w, max);
    }
    const ImVec2 capital = Capital(f, size);
    const ImVec2 at(std::round(x * g_scale), std::round(y * g_scale - (capital.x + capital.y) / 2));
    if (f.track == 0) Draw()->AddText(f.font, h, at, color, s, end);
    else {
        float pen = at.x;
        for (const char *c = s, *stop = end ? end : s + std::strlen(s); c < stop;) {
            const char* const next = NextLetter(c, stop);
            Draw()->AddText(f.font, h, {std::round(pen), at.y}, color, c, next);
            pen += f.font->CalcTextSizeA(h, FLT_MAX, 0.0f, c, next).x + f.track * g_scale;
            c = next;
        }
    }
    if (g_checking) Note(f, size, at, s, end);
    return w;
}
void Centred(const Face& f, float size, float x, float y, ImU32 color, const char* s, float max) {
    Text(f, size, x - Wide(f, size, s) / 2, y, color, s, max);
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
// In capitals: ASCII and the accented letters of our four languages.
std::string Upper(const char* s) {
    std::string t = s;
    for (size_t i = 0; i < t.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(t[i]);
        if (c >= 'a' && c <= 'z') t[i] = char(c - 32);
        else if (c == 0xc3 && i + 1 < t.size()) {
            const unsigned char d = static_cast<unsigned char>(t[++i]);
            if (d >= 0xa0 && d <= 0xbe && d != 0xb7) t[i] = char(d - 32);
        }
    }
    return t;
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
// Several lines from the top y; returns their height. **bold** changes the face and the colour.
float Paragraph(float size, float x, float y, float width, float pitch, ImU32 color, const char* s, bool draw = true, const Face* plain = nullptr) {
    const float top = y;
    bool heavy = false;
    float at = x;
    y += pitch / 2;
    while (*s) {
        const Face& face = heavy ? g_bold : plain ? *plain : g_body;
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
        if (draw) Text(face, size, at, y, heavy ? kGold : color, s, 0, end);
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
// A picture has one size at a time (FitPicture): each is drawn at only one size on a screen.
void ImageTo(int id, float x, float y, float w, float h) { DrawPicture(g_art[id - ART_FIRST], x, y, w, h); }
void Fill(int id) { ImageTo(id, 0, 0, kWidth, kHeight); }
// Brush lettering as large as its place allows; from the left (centre 0) or in the middle.
void Word(int id, const char* name, float x, float y, float w, float h, float centre) {
    const Picture& p = g_art[id - ART_FIRST];
    if (p.w <= 0) return;
    const float k = std::min(w / p.w, h / p.h), pw = p.w * k, ph = p.h * k;
    x += (w - pw) * centre, y += (h - ph) / 2;
    ImageTo(id, x, y, pw, ph);
    if (g_checking) g_inks.push_back({x, y, x + pw, y + ph, g_layer, name});
}

// ---- Shapes ----
// Gold is a run of colours over the shape: `across` of it from left to right, the rest from top to bottom.
struct Stop { float at; ImU32 c; };
struct Run { Stop stops[4]; int count; float across; };
constexpr Run kBevel{{{0, Rgb(0xfff5ba)}, {.32f, Rgb(0xecc65c)}, {.72f, Rgb(0xc8922c)}, {1, Rgb(0xf7de84)}}, 4, .5f};
constexpr Run kSoft{{{0, Rgb(0xf6de86, .88f)}, {.5f, Rgb(0xc99534, .55f)}, {1, Rgb(0xf6de86, .88f)}, {}}, 3, 1};
constexpr Run kEmerald{{{0, Rgb(0xb8ff8a)}, {.48f, Rgb(0x3cc644)}, {1, Rgb(0x146422)}, {}}, 3, 0};
constexpr Run kPrimary{{{0, Rgb(0x4e1d8c)}, {.52f, Rgb(0x7a26ae)}, {1, Rgb(0x3b1566)}, {}}, 3, 1};
constexpr Run kPrimaryHot{{{0, Rgb(0x6a2fb4)}, {.52f, Rgb(0x9a3fd4)}, {1, Rgb(0x54228c)}, {}}, 3, 1};
constexpr Run kGauge{{{0, Rgb(0xff4868)}, {.52f, Rgb(0xffb032)}, {1, Rgb(0xfff07a)}, {}}, 3, 1};
constexpr Run kGaugeGreen{{{0, Rgb(0x22a854)}, {.55f, Rgb(0x6ee860)}, {1, Rgb(0xdcff82)}, {}}, 3, 1};
constexpr Run Plain(ImU32 c) { return {{{0, c}, {1, c}, {}, {}}, 2, 1}; }
ImU32 At(const Run& run, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    for (int i = 1; i < run.count; ++i) {
        const Stop &a = run.stops[i - 1], &b = run.stops[i];
        if (t > b.at) continue;
        const float k = (t - a.at) / (b.at - a.at);
        ImU32 c = 0;
        for (int shift = 0; shift < 32; shift += 8) {
            const float from = float(a.c >> shift & 255), to = float(b.c >> shift & 255);
            c |= ImU32(std::lround(from + (to - from) * k)) << shift;
        }
        return c;
    }
    return run.stops[run.count - 1].c;
}
// Colours all that was drawn since `from` by where it lies in the box; its own see-through edges stay.
void Tint(int from, const Run& run, float x, float y, float w, float h) {
    ImDrawList* d = Draw();
    for (int i = from; i < d->VtxBuffer.Size; ++i) {
        ImDrawVert& v = d->VtxBuffer[i];
        const ImU32 c = At(run, (v.pos.x / g_scale - x) / w * run.across + (v.pos.y / g_scale - y) / h * (1 - run.across));
        const ImU32 alpha = (c >> IM_COL32_A_SHIFT) * (v.col >> IM_COL32_A_SHIFT) / 255;
        v.col = (c & ~IM_COL32_A_MASK) | alpha << IM_COL32_A_SHIFT;
    }
}
void Box(float x, float y, float w, float h, ImU32 c, float round = 0) {
    Draw()->AddRectFilled(P(x, y), P(x + w, y + h), c, round * g_scale);
}
void Shape(std::initializer_list<ImVec2> points, ImU32 c) {
    ImVec2 at[12];
    int n = 0;
    for (const ImVec2& p : points) at[n++] = P(p.x, p.y);
    Draw()->AddConvexPolyFilled(at, n, c);
}
// A line around: its middle is on the edge, like the design's.
void Outline(float x, float y, float w, float h, float round, float thick, const Run& run) {
    ImDrawList* d = Draw();
    const int from = d->VtxBuffer.Size;
    d->PathRect(P(x, y), P(x + w, y + h), round * g_scale);
    d->PathStroke(kWhite, thick * g_scale, ImDrawFlags_Closed);
    Tint(from, run, x, y, w, h);
}
// The design's plates: a rectangle with its corners cut off.
struct Eight { ImVec2 at[8]; };
Eight Cornered(float x, float y, float w, float h, float c) {
    return {{{x + c, y}, {x + w - c, y}, {x + w, y + c}, {x + w, y + h - c}, {x + w - c, y + h}, {x + c, y + h}, {x, y + h - c}, {x, y + c}}};
}
void Plate(float x, float y, float w, float h, float cut, ImU32 c) {
    Eight e = Cornered(x, y, w, h, cut);
    for (ImVec2& p : e.at) p = P(p.x, p.y);
    Draw()->AddConvexPolyFilled(e.at, 8, c);
}
void Edge(float x, float y, float w, float h, float cut, float thick, const Run& run) {
    ImDrawList* d = Draw();
    const int from = d->VtxBuffer.Size;
    const Eight e = Cornered(x, y, w, h, cut);
    for (int i = 0; i < 8; ++i) { // in short pieces, for the run of colours
        const ImVec2 a = e.at[i], b = e.at[(i + 1) % 8];
        const int pieces = 1 + int(std::hypot(b.x - a.x, b.y - a.y) / 36);
        for (int k = 0; k < pieces; ++k) d->PathLineTo(P(a.x + (b.x - a.x) * float(k) / float(pieces), a.y + (b.y - a.y) * float(k) / float(pieces)));
    }
    d->PathStroke(kWhite, thick * g_scale, ImDrawFlags_Closed);
    Tint(from, run, x, y, w, h);
}
void Shadow(float x, float y, float w, float h, float cut, float deep = 7) {
    for (float g = deep; g > 0; --g) Plate(x + 2 - g, y + 4 - g, w + g * 2, h + g * 2, cut + g * .6f, Rgb(0x04010a, .11f));
}
// A plate filled by a run from left to right.
void Glow(float x, float y, float w, float h, float cut, const Run& run) {
    ImDrawList* d = Draw();
    std::vector<float> xs{0, cut / w, 1 - cut / w, 1};
    for (int i = 1; i + 1 < run.count; ++i) xs.push_back(run.stops[i].at);
    std::sort(xs.begin(), xs.end());
    const ImVec2 uv = d->_Data->TexUvWhitePixel;
    for (size_t i = 0; i + 1 < xs.size(); ++i) {
        const auto in = [&](float t) { return std::max({0.0f, cut - t * w, cut - (1 - t) * w}); };
        const float a = xs[i], b = xs[i + 1];
        d->PrimReserve(6, 4);
        const ImDrawIdx n = ImDrawIdx(d->_VtxCurrentIdx);
        for (const int corner : {0, 1, 2, 0, 2, 3}) d->PrimWriteIdx(ImDrawIdx(n + corner));
        d->PrimWriteVtx(P(x + a * w, y + in(a)), uv, At(run, a));
        d->PrimWriteVtx(P(x + b * w, y + in(b)), uv, At(run, b));
        d->PrimWriteVtx(P(x + b * w, y + h - in(b)), uv, At(run, b));
        d->PrimWriteVtx(P(x + a * w, y + h - in(a)), uv, At(run, a));
    }
}
void Star(float x, float y, float radius, ImU32 c) {
    ImVec2 points[10];
    for (int i = 0; i < 10; ++i) {
        const float a = (float(i) * 36 - 90) * 3.14159265f / 180, r = i % 2 ? radius * .42f : radius;
        points[i] = P(x + r * std::cos(a), y + r * std::sin(a));
    }
    Draw()->AddConcavePolyFilled(points, 10, c);
}
// The four-pointed star between the tabs.
void Glint(float x, float y, float r, ImU32 c) {
    const float k = r * .3f;
    const ImVec2 points[] = {P(x, y - r), P(x + k, y - k), P(x + r, y), P(x + k, y + k), P(x, y + r), P(x - k, y + k), P(x - r, y), P(x - k, y - k)};
    Draw()->AddConcavePolyFilled(points, 8, c);
}
// Slanted gold marks: on the top edge of a card, before a line of text, on a main button.
void Slash(float x, float y, float w, float h, float lean, ImU32 c) { Shape({{x + lean, y}, {x + lean + w, y}, {x + w, y + h}, {x, y + h}}, c); }
void Ticks(float x, float y, int count) {
    const float w[] = {6, 5, 4}, at[] = {0, 10, 19}, alpha[] = {1, .8f, .55f};
    for (int i = 0; i < count; ++i) Slash(x + at[i], y, w[i], 5, 3, Rgb(0xffe890, alpha[i]));
}
// A dark card strewn with stars, in a gold frame.
struct Frame { float cut = 10, thick = 1.8f; const Run* run = &kBevel; ImU32 inner = 0; int ticks = 0; const char* name = "its card"; };
void Card(float x, float y, float w, float h, const Frame& f) {
    Shadow(x, y, w, h, f.cut);
    Edge(x, y, w, h, f.cut, f.thick + 2.4f, Plain(kInk));
    Plate(x, y, w, h, f.cut, Rgb(0x130d24));
    for (float gy = std::floor(y / 38) * 38; gy < y + h; gy += 38)
        for (float gx = std::floor(x / 38) * 38; gx < x + w; gx += 38) {
            const float sx = gx + 19, sy = gy + 12.4f, dx = gx + 3, dy = gy + 34;
            if (sx - 13 > x && sx + 13 < x + w && sy - 13 > y && sy + 13 < y + h) Star(sx, sy, 7.6f, Rgb(0x21173b, .92f));
            if (dx - 7 > x && dx + 7 < x + w && dy - 7 > y && dy + 7 < y + h) Draw()->AddCircleFilled(P(dx, dy), 1.4f * g_scale, Rgb(0x291d46, .65f));
        }
    if (f.inner) Edge(x + 3.5f, y + 3.5f, w - 7, h - 7, f.cut - 1.5f, 1, Plain(f.inner));
    Edge(x, y, w, h, f.cut, f.thick, *f.run);
    if (f.ticks) Ticks(x + f.cut + 3, y - 1, f.ticks);
    Holds(f.name, x + 1, y + 1, w - 2, h - 2, 6);
}
void Rule(float x, float y, float w, float alpha = .38f) {
    ImDrawList* d = Draw();
    const float at[] = {0, .5f, 1};
    for (int i = 0; i < 2; ++i) {
        const ImU32 a = i ? Rgb(0xc99534, alpha * .8f) : Rgb(0xf6de86, alpha), b = i ? Rgb(0xf6de86, alpha) : Rgb(0xc99534, alpha * .8f);
        d->AddRectFilledMultiColor(P(x + w * at[i], y - .55f), P(x + w * at[i + 1], y + .55f), a, b, b, a);
    }
}
ImU32 DotColor(int state) {
    return state == EOH_DOT_OK ? kGreen : state == EOH_DOT_BAD ? kRed : state == EOH_DOT_WARN ? kAmber : Rgb(0x9e95b8);
}
void Dot(float x, float y, int state) {
    Draw()->AddCircleFilled(P(x, y), 6 * g_scale, kInk);
    Draw()->AddCircleFilled(P(x, y), 5 * g_scale, DotColor(state));
}
// A check mark, centred.
void Tick(float x, float y, float size, ImU32 c) {
    ImDrawList* d = Draw();
    d->PathLineTo(P(x - .5f * size, y + .04f * size));
    d->PathLineTo(P(x - .14f * size, y + .4f * size));
    d->PathLineTo(P(x + .5f * size, y - .38f * size));
    d->PathStroke(c, size * .26f * g_scale);
}
// A round mark for a result: a tick, or an exclamation mark.
void Mark(float x, float y, float radius, int state) {
    Draw()->AddCircleFilled(P(x, y), radius * g_scale, state == EOH_DOT_NONE ? Rgb(0x5a5070) : DotColor(state));
    if (state == EOH_DOT_OK) Tick(x, y, radius * .85f, kInk);
    else if (state != EOH_DOT_NONE) { // drawn, not written: a dot and a stroke
        const ImU32 c = state == EOH_DOT_BAD ? kWhite : kInk;
        Box(x - radius * .13f, y - radius * .56f, radius * .26f, radius * .68f, c, radius * .13f);
        Box(x - radius * .15f, y + radius * .28f, radius * .3f, radius * .3f, c, radius * .15f);
    }
}
constexpr float kIcon = 42; // the card pictures' one size
void Icon(int id, float x, float y) { ImageTo(id, x - kIcon / 2, y - kIcon / 2, kIcon, kIcon); }
// "* LAST PLAYED"
void Kicker(float x, float y, const char* text, float max, float size = 11, float track = 1.2f, ImU32 c = Rgb(0xedd074)) {
    const std::string s = Upper(text);
    const Face f = Tracked(g_italic, track);
    const float lead = size * 1.25f;
    Star(x + size * .45f, y, size * .5f, c);
    Text(f, Fit(f, size, s.c_str(), max - lead, size - 2), x + lead, y, c, s.c_str(), max - lead);
}

// ---- Things to press ----
bool g_blocked; // a message is over the screen
constexpr float kNavHeight = 58, kTitleButtons = 88;
std::vector<ImVec4> g_title_hits; // what can be pressed in the strip that moves the window
struct Hit { bool pressed, hot, focus; };
Hit Area(const char* id, float x, float y, float w, float h, bool enabled = true) {
    if (y < kNavHeight) g_title_hits.push_back({x, y, x + w, y + h});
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
// With the mouse only: the tabs and what is beside them have their own keys.
Hit MouseArea(const char* id, float x, float y, float w, float h, bool enabled = true) {
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav | ImGuiItemFlags_NoTabStop, true);
    const Hit r = Area(id, x, y, w, h, enabled);
    ImGui::PopItemFlag();
    return r;
}
// Around what the keys or the controller mark.
void Ring(float x, float y, float w, float h, float cut) {
    Edge(x - 4, y - 4, w + 8, h + 8, cut + 2, 5, Plain(kInk));
    Edge(x - 4, y - 4, w + 8, h + 8, cut + 2, 2.4f, Plain(kWhite));
}
constexpr float kButtonH = 48;
Face ButtonFace() { return Tracked(g_serif, .9f); }
float ButtonWidth(const char* text, float size = 18) { return Wide(ButtonFace(), size, text) + 72; }
bool Button(const char* text, float x, float y, float w, bool strong = true, float size = 18) {
    constexpr float h = kButtonH, cut = 9;
    const Hit hit = Area(text, x, y, w, h);
    Shadow(x, y, w, h, cut, 5);
    Edge(x, y, w, h, cut, 3.6f, Plain(kInk));
    if (strong) Glow(x, y, w, h, cut, hit.hot ? kPrimaryHot : kPrimary);
    else Plate(x, y, w, h, cut, hit.hot ? Rgb(0x34255a) : Rgb(0x1b1330));
    Edge(x, y, w, h, cut, 1.8f, strong || hit.hot ? kBevel : kSoft);
    if (strong) Slash(x + 10, y + 10, 5, 28, 4, Rgb(0xffe890, .88f)), Slash(x + 19, y + 10, 3.5f, 28, 4, Rgb(0xffe890, .52f));
    Centred(ButtonFace(), size, x + w / 2 + (strong ? 6 : 0), y + h / 2, strong ? Rgb(0xfff7dc) : Rgb(0xe6e0f4), text, w - 48);
    if (hit.focus) Ring(x, y, w, h, cut);
    Holds("its button", x, y, w, h, 5.5f);
    return hit.pressed;
}
// A row of buttons in the middle of its place, smaller when a language needs it. Returns the pressed one, or -1.
struct Choice { const char* text; bool strong; };
int ButtonRow(const std::vector<Choice>& choices, float x, float y, float w, int marked = -1) {
    float size = 18, total = 0;
    for (;; size -= .5f) {
        total = 18 * float(choices.size() - 1);
        for (const Choice& c : choices) total += std::max(130.0f, ButtonWidth(c.text, size));
        if (total <= w || size <= 13) break;
    }
    if (total > w + .5f) ++g_misfits;
    x += (w - total) / 2;
    int pressed = -1;
    for (int i = 0; i < int(choices.size()); ++i) {
        const float bw = std::max(130.0f, ButtonWidth(choices[size_t(i)].text, size));
        if (i == marked) ImGui::SetKeyboardFocusHere();
        if (Button(choices[size_t(i)].text, x, y, bw, choices[size_t(i)].strong, size)) pressed = i;
        x += bw + 18;
    }
    return pressed;
}
// The small button at the end of a line in Settings. *lit: the line is marked with it.
bool RowButton(const char* id, const char* text, float right, float y, bool* lit) {
    const float w = std::max(94.0f, Wide(g_bold, 12.8f, text) + 32), x = right - w, h = 28;
    const Hit hit = Area(id, x, y - h / 2, w, h);
    Plate(x, y - h / 2, w, h, 6, hit.hot ? Rgb(0x452b80) : Rgb(0x221540));
    Edge(x, y - h / 2, w, h, 6, 1.2f, hit.hot ? kBevel : kSoft);
    Centred(g_bold, 12.8f, x + w / 2, y, Rgb(0xffe890), text, w - 16);
    if (hit.focus) Ring(x, y - h / 2, w, h, 6);
    Holds("its button", x, y - h / 2, w, h, 5);
    *lit = hit.hot || hit.focus;
    return hit.pressed;
}
bool Link(const char* id, const char* text, const Face& f, float size, float x, float y, ImU32 color) {
    const float w = Wide(f, size, text), h = size * 1.6f;
    const Hit hit = Area(id, x - 4, y - h / 2, w + 8, h);
    if (hit.focus) Ring(x - 4, y - h / 2, w + 8, h, 3);
    const ImU32 c = hit.hot ? kWhite : color;
    Text(f, size, x, y, c, text);
    Box(x, y + size * .62f, w, 1.2f, c); // below the g
    return hit.pressed;
}
bool FootLink(const char* text) { return Link(text, text, g_serif, 17, 58, 682, Rgb(0xe6dff4)); }
// The strip's plates, top right. Returns the left edge.
float Pill(const char* id, float right, float least, const char* text, const Run& run, ImU32 color, int dot, bool pressable, bool* pressed) {
    const float lead = dot >= 0 ? 31.0f : 16.0f, w = std::max(least, Wide(g_semi, 12, text) + lead + 16), x = right - w;
    const Hit hit = pressable ? MouseArea(id, x, 13, w, 32) : Hit{};
    Plate(x, 13, w, 32, 8, hit.hot ? Rgb(0x34255a) : Rgb(0x18102c));
    Edge(x, 13, w, 32, 8, 1.3f, run);
    if (dot >= 0) {
        Draw()->AddCircleFilled(P(x + 18, 29), 5 * g_scale, DotColor(dot));
        Text(g_semi, 12, x + 31, 29, color, text, w - 40);
    } else Centred(g_semi, 12, x + w / 2, 29, color, text, w - 16);
    Holds("its plate", x, 13, w, 32, 6);
    *pressed = hit.pressed;
    return x;
}
// The golden arrow: the screen's main button, with its word. x, y: the arrow's own corner; it is 472 x 76.
bool Arrow(const char* id, int word, int art, float x, float y) {
    const Hit hit = Area(id, x, y, 472, 76);
    if (hit.hot || hit.focus) { // a golden breath around it
        for (float g = 9; g > 0; --g) {
            const float k = g * 1.1f;
            const ImVec2 around[] = {P(x + 4 - k, y + 10 - k), P(x + 386, y + 10 - k), P(x + 389, y - k * 1.3f), P(x + 472 + k * 1.4f, y + 38), P(x + 389, y + 76 + k * 1.3f), P(x + 386, y + 66 + k), P(x - k, y + 66 + k)};
            Draw()->AddConcavePolyFilled(around, 7, Rgb(0xffd65c, .055f));
        }
    }
    ImageTo(art, x - 24, y - 20, 520, 120); // with the room for its glow
    Word(word, id, x + 80, y + 16, 292, 44, .5f);
    Holds("the arrow", x + 62, y + 10, 328, 56, 4);
    return hit.pressed;
}
// What the keys do, bottom right.
struct Key { const char *key, *does; };
void Keys(std::initializer_list<Key> keys, float least) {
    constexpr float right = 1222, y = 683;
    const auto cap = [](const Key& k) { return std::max(36.0f, Wide(g_bold, 11.5f, k.key) + 20); };
    float gap = 24, total = 0;
    for (;; gap -= 2) {
        total = 28 - gap;
        for (const Key& k : keys) total += cap(k) + 8 + Wide(g_semi, 12.5f, k.does) + gap;
        if (right - total >= least || gap <= 12) break;
    }
    if (right - total < least) ++g_misfits;
    float x = right - total;
    Slash(x, y - 8, 6, 16, 4, Rgb(0xe8c254, .72f)), Slash(x + 10, y - 8, 5, 16, 4, Rgb(0xe8c254, .45f));
    x += 28;
    for (const Key& k : keys) {
        const float w = cap(k);
        Box(x, y - 11, w, 22, Rgb(0x18102c), 4);
        Outline(x, y - 11, w, 22, 4, 1.2f, kSoft);
        Centred(g_bold, 11.5f, x + w / 2, y, kGold, k.key, w - 8);
        x += w + 8;
        x += Text(g_semi, 12.5f, x, y, Rgb(0xdad4e8), k.does) + gap;
    }
}
// The box a name is typed in. True on Enter.
bool NameBox(float x, float y, float w, bool focus) {
    Box(x, y, w, 44, Rgb(0x0d0818), 6);
    Outline(x, y, w, 44, 6, 1.6f, kBevel);
    ImGui::SetCursorScreenPos(P(x + 6, y + 5));
    ImGui::BeginDisabled(g_blocked);
    ImGui::PushFont(g_semi.font, 18 * g_semi.line * g_scale);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, 0u);
    ImGui::PushStyleColor(ImGuiCol_Text, kText);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, Rgb(0x8d84a6));
    ImGui::PushStyleColor(ImGuiCol_InputTextCursor, kGold);
    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, Rgb(0x5d229c));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, P(8, 5));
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
bool Pressed(std::initializer_list<ImGuiKey> keys) {
    return !g_blocked && std::any_of(keys.begin(), keys.end(), [](ImGuiKey k) { return ImGui::IsKeyPressed(k, true); });
}

// A screen's colours: the marked tab, the thin line below the strip, and the banner.
struct Look { ImU32 text, line; int seam; };
Look LookFor(int seam) {
    if (g_view->theme) return {Rgb(0x9cf58c), Rgb(0x34c868), ART_SEAM_DIO};
    if (seam == ART_SEAM_ONLINE) return {Rgb(0x7fe0ff), Rgb(0x2eb8ec), seam};
    if (seam == ART_SEAM_SETUP) return {Rgb(0xf0d4ff), Rgb(0xc444ff), seam};
    return {kGold, Rgb(0xc444ff), seam};
}
void Backdrop(int art, const Look& look) {
    Fill(art);
    ImageTo(look.seam, 0, 468, 1280, 96);
    Box(0, 60, kWidth, 1.2f, (look.line & ~IM_COL32_A_MASK) | ImU32(148) << IM_COL32_A_SHIFT);
}
// The tabs, top left. done: how many of them are behind the player (the first setup). Returns the pressed one, or -1.
bool g_still; // no motion: pictures for a test, or the player's Windows has it off
int Tabs(const std::vector<std::string>& names, int active, int done, const Look& look, float room) {
    const float y = kNavHeight / 2;
    float size = 19.5f, small = 16.5f, k = 1;
    std::vector<float> at(names.size());
    float cursor = 0, end = 0;
    const auto wide = [&](size_t i) {
        return int(i) == active ? Wide(Tracked(g_italic, 3.6f * k), size, names[i].c_str()) : Wide(Tracked(g_serif, 3 * k), small, names[i].c_str());
    };
    for (;; size -= .3f, small -= .25f, k -= .06f) {
        float x = active == 0 ? 20.0f : 63.0f;
        for (size_t i = 0; i < names.size(); ++i) {
            if (int(i) == active) cursor = x, x += 50;
            else if (int(i) < done) x += 22;
            at[i] = x;
            end = x + wide(i);
            x = end + (int(i) + 1 == active ? 26.0f : 44.0f);
        }
        if (end <= room || size <= 15) break;
    }
    if (end > room) ++g_misfits;
    int pressed = -1;
    for (size_t i = 0; i < names.size(); ++i) {
        const float x = at[i], w = wide(i);
        const bool on = int(i) == active, behind = int(i) < done;
        const Hit hit = MouseArea(names[i].c_str(), x - 10, 6, w + 20, 46, done < 0);
        if (hit.pressed) pressed = int(i);
        if (on) {
            Text(Tracked(g_italic, 3.6f * k), size, x, y, look.text, names[i].c_str());
            const float e = x + w;
            Slash(x - 10, 53, 5, 5, 2, look.text), Slash(x - 2, 53, 5, 5, 2, look.text);
            ImDrawList* d = Draw();
            const int from = d->VtxBuffer.Size;
            Shape({{x + 8, 53}, {e + 2, 53}, {e + 10, 55.5f}, {e + 2, 58}, {x + 6, 58}}, kWhite);
            Tint(from, kBevel, x + 6, 53, e + 4 - x, 5);
        } else {
            if (behind) Mark(x - 14, y, 8, EOH_DOT_OK);
            Text(Tracked(g_serif, 3 * k), small, x, y, hit.hot ? kWhite : behind ? Rgb(0xc8ffa2) : done >= 0 ? Rgb(0x8d84a6) : Rgb(0xbdb8ce), names[i].c_str());
        }
        if (i + 1 < names.size() && int(i) + 1 != active) Glint(x + w + (int(i) + 1 < done ? 16.0f : 22.0f), y, 6, Rgb(0xd6b04c, .58f));
    }
    static float shown = -1;
    const float step = std::min(1.0f, ImGui::GetIO().DeltaTime * 20); // glides to the marked tab
    shown = shown < 0 || g_still || std::fabs(cursor - shown) < 1 ? cursor : shown + (cursor - shown) * step;
    ImageTo(ART_CURSOR, shown, 17, 38, 23.5f);
    return pressed;
}
enum { TAB_PLAY, TAB_ONLINE, TAB_SETTINGS, TAB_MODS, TAB_QUIT, TAB_COUNT };
std::vector<std::string> TabNames() { return {Upper(Tr("Play")), Upper(Tr("Online")), Upper(Tr("Settings")), Upper(Tr("Mods")), Upper(Tr("Quit"))}; }
// The strip of home and Settings, with the theme and the server on its right. Returns the pressed tab, or -1.
int Strip(int active, const Look& look) {
    EohView& v = *g_view;
    std::string server = v.server;
    if (v.server_dot == EOH_DOT_OK && !v.test_build) // "beta 7" is short here: "b7"
        if (const char* number = std::strrchr(v.version, ' ')) server += std::string(" \u00b7 b") + (number + 1);
    server = Cut(g_semi, 12, server.c_str(), 200);
    bool ask = false, theme = false;
    const Run green = Plain(v.server_dot == EOH_DOT_OK ? Rgb(0x52d660, .58f) : (DotColor(v.server_dot) & ~IM_COL32_A_MASK) | ImU32(148) << IM_COL32_A_SHIFT);
    const float left = Pill("server", 1166, 150, server.c_str(), green, Rgb(0xeef6ef), v.server_dot, v.server_dot == EOH_DOT_BAD, &ask);
    const std::string name = Filled(Tr("Theme: %s"), v.theme ? "DIO" : "8 JoJos");
    const float end = Pill("theme", left - 14, 130, name.c_str(), kSoft, Rgb(0xf0dfa8), -1, true, &theme);
    const int pressed = Tabs(TabNames(), active, -1, look, end - 24);
    if (ask) Act(EOH_ACT_SERVER);
    if (theme) Act(EOH_ACT_THEME);
    return pressed;
}
// The strip of the setup's screens: its three steps the first time, else where in Settings this is.
void SetupStrip(int step, const char* name, const Look& look) {
    EohView& v = *g_view;
    bool help = false, unused = false;
    const float left = Pill("help", 1166, 96, Tr("Help"), kSoft, Rgb(0xeef0f6), -1, true, &help);
    if (help) Act(v.screen == EOH_SCREEN_FILES ? EOH_ACT_FILES_HELP : EOH_ACT_HELP);
    if (!v.first) {
        if (Tabs({Upper(Tr("Settings")), Upper(name)}, 1, -1, look, left - 24) == 0) Act(EOH_ACT_BACK);
        return;
    }
    const float end = Pill("first", left - 14, 150, Upper(Tr("First-time setup")).c_str(), kSoft, Rgb(0xf0dfa8), -1, false, &unused);
    const char* const steps[] = {Tr("Your game"), Tr("Picture"), Tr("Ready")};
    std::vector<std::string> names;
    for (int i = 0; i < 3; ++i) names.push_back(i < step ? Upper(steps[i]) : std::to_string(i + 1) + ". " + Upper(steps[i]));
    Tabs(names, step, step, look, end - 24);
}
void SideHead(int word, const char* name) {
    ImageTo(ART_LOGO, 36, 74, 282, 282.0f * 596 / 1014);
    Word(word, name, 42, 240, 290, 76, 0);
}
void GoodToKnow(float x, float y, float w, float h, const char* text, float size = 14, float pitch = 23) {
    Card(x, y, w, h, {.run = &kSoft, .ticks = 1});
    Icon(ART_STAR, x + 36, y + h / 2);
    const float text_h = Paragraph(size, 0, 0, w - 88, pitch, kText, text, false), top = y + (h - text_h - 18) / 2;
    if (text_h + 26 > h) ++g_misfits;
    Kicker(x + 68, top + 7, Tr("Good to know"), w - 88, 12, 1.6f);
    Paragraph(size, x + 68, top + 18, w - 88, pitch, kText, text);
}

// What the player did last, how far the trophies are, and what is new.
constexpr float kCardY = 568, kCardH = 88;
bool InfoCards(const Look& look, bool marked) {
    EohView& v = *g_view;
    const float y = kCardY;
    const ImU32 inner = (look.line & ~IM_COL32_A_MASK) | ImU32(87) << IM_COL32_A_SHIFT;
    float x = 548, w = 214, room = w - 58 - 15;
    Card(x, y, w, kCardH, {.inner = inner, .ticks = 3});
    Icon(ART_CLOCK, x + 31, y + 45);
    Kicker(x + 58, y + 20, Tr("Last played"), room);
    Text(g_serif, Fit(g_serif, 17.5f, v.played, room, 13), x + 58, y + 40, kText, v.played, room);
    Text(g_body, Fit(g_body, 12, v.played_time, room, 10.5f), x + 58, y + 64, kDim, v.played_time, room);

    x = 776, w = 246, room = w - 58 - 15;
    Card(x, y, w, kCardH, {.inner = inner, .ticks = 3});
    Icon(ART_TROPHY, x + 31, y + 45);
    // Most trophies' texts need two lines: the count goes beside the heading for them.
    const char* next = v.trophy_next;
    float small = 11.5f;
    const auto lines = [&] { return int(std::lround(Paragraph(small, 0, 0, room, 13, kDim, next, false) / 13)); };
    while (lines() > 2) {
        const char* const mark = std::strstr(next, ": ");
        if (small > 10.5f) small -= .25f;
        else if (mark && next == v.trophy_next) next = mark + 2, small = 11.5f; // loses its "Next:"
        else { ++g_misfits; break; }
    }
    const bool two = lines() > 1;
    const std::string count = Filled(Tr("%d of %d"), v.trophies, v.trophy_total);
    const float count_w = Wide(g_serif, 15, count.c_str());
    Kicker(x + 58, y + 20, Tr("Trophies"), two ? room - count_w - 8 : room);
    if (two) Text(g_serif, 15, x + 58 + room - count_w, y + 20, kText, count.c_str());
    else Text(g_serif, 17.5f, x + 58, y + 39, kText, count.c_str(), room);
    {
        const float bx = x + 64, by = y + (two ? 33.0f : 51.0f), bw = w - 82, done = v.trophy_total ? bw * float(v.trophies) / float(v.trophy_total) : 0;
        Slash(bx, by, bw - 4, 9, 4, Rgb(0x7d6028));
        Slash(bx + 1.2f, by + 1, bw - 6.4f, 7, 3.2f, Rgb(0x221738));
        if (done > 6) {
            const int from = Draw()->VtxBuffer.Size;
            const Run& run = v.theme || look.seam == ART_SEAM_ONLINE ? kGaugeGreen : kGauge;
            Slash(bx, by, done - 4, 9, 4, kWhite);
            Tint(from, run, bx, by, std::max(done, bw * .6f), 9);
        }
        for (int i = 1; i < 3; ++i) Slash(bx + bw * float(i) / 3, by, 1.6f, 9, 4, kInk);
    }
    Paragraph(small, x + 58, y + (two ? 48.0f : 63.0f), room, 13, kDim, next);

    x = 1036, w = 214, room = w - 58 - 15;
    const bool update = v.update[0] != 0;
    const Hit hit = MouseArea("news", x, y, w, kCardH);
    Card(x, y, w, kCardH, {.thick = hit.hot ? 2.6f : 1.8f, .inner = update ? kAmber : inner, .ticks = 3});
    Icon(ART_STAR, x + 31, y + 45);
    std::string kicker = update ? Filled(Tr("%s is out"), v.update) : Filled(Tr("New in %s"), v.version);
    if (Wide(Tracked(g_italic, 1.2f), 9.5f, Upper(kicker.c_str()).c_str()) > room - 14) kicker = Tr("What's new");
    const char *const what = update ? Tr("Update now") : v.news, *const where = update ? Tr("It installs itself.") : Tr("In-game menu (F1)");
    Kicker(x + 58, y + 20, kicker.c_str(), room, 11, 1.2f, update ? kAmber : Rgb(0xedd074));
    Text(g_serif, Fit(g_serif, 17.5f, what, room, 13), x + 58, y + 40, kText, what, room);
    Text(g_body, Fit(g_body, 12, where, room, 10.5f), x + 58, y + 64, kDim, where, room);
    if (marked) Ring(x, y, w, kCardH, 10);
    return hit.pressed;
}
void Home() {
    EohView& v = *g_view;
    static bool news; // the card is marked, not a tab
    if (Pressed({ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight, ImGuiKey_GamepadR1})) news ? news = false : (v.tab = (v.tab + 1) % TAB_COUNT);
    if (Pressed({ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadL1})) news ? news = false : (v.tab = (v.tab + TAB_COUNT - 1) % TAB_COUNT);
    if (Pressed({ImGuiKey_Tab})) v.tab = (v.tab + (ImGui::GetIO().KeyShift ? TAB_COUNT - 1 : 1)) % TAB_COUNT, news = false;
    if (Pressed({ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown})) news = true;
    if (Pressed({ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp})) news = false;
    const bool online = v.tab == TAB_ONLINE;
    const Look look = LookFor(online ? ART_SEAM_ONLINE : ART_SEAM_PLAY);
    Backdrop(v.theme ? ART_HOME_DIO : ART_HOME, look);
    const int tab = Strip(v.tab, look);

    ImageTo(ART_LOGO, 26, 136, 336, 336.0f * 596 / 1014);
    Slash(45, 386, 6, 10, 3, Rgb(0xffe688)), Slash(55, 386, 5, 10, 3, Rgb(0xffe688, .65f));
    const std::string port = Upper(Tr("Unofficial PC port"));
    const Face port_face = Tracked(g_italic, 2);
    Text(port_face, Fit(port_face, 14.5f, port.c_str(), 280, 11), 72, 391, Rgb(0xffe694), port.c_str(), 280);
    Text(g_semi, 13.5f, 46, 427, kText, online ? Tr("Rollback netcode at 30 or 60 FPS") : Tr("60 FPS and rollback online play"), 310);
    Text(g_body, 13, 46, 449, kDim, online ? Tr("Quick matches, rooms and invites.") : Tr("All 8 parts, together on your PC."), 310);

    const std::string name = v.name[0] ? Filled(Tr("Singles and Doubles, as %s"), v.name) : Tr("Singles and Doubles, up to 4 players");
    const struct { const char* id; int word, action; const char *text, *key; } items[TAB_COUNT] = {
        {"play", ART_PLAY, EOH_ACT_PLAY,
         v.files_dot == EOH_DOT_BAD ? Tr("Choose your game folder first") : v.picture_dot == EOH_DOT_BAD ? Tr("Your graphics driver needs a look") : Tr("Story, Free Battle and more"), Tr("Play")},
        {"online", ART_ONLINE, EOH_ACT_ONLINE, name.c_str(), Tr("Play")},
        {"settings", ART_HEAD_SETTINGS, EOH_ACT_SETTINGS, Tr("Picture, name, saves, Steam"), Tr("Open")},
        {"mods", ART_MODS, EOH_ACT_MODS, v.mods, Tr("Open")},
        {"quit", ART_QUIT, EOH_ACT_QUIT, Tr("Close this window"), Tr("Quit")},
    };
    const auto& item = items[v.tab];
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav | ImGuiItemFlags_NoTabStop, true); // the arrows move the tab, not ImGui's mark
    const bool go = Arrow(item.id, item.word, v.theme ? ART_ARROW_DIO : online ? ART_ARROW_ONLINE : ART_ARROW, 40, 574);
    ImGui::PopItemFlag();
    Text(g_italic, 14.5f, 54, 664, Rgb(0xffe99c), item.text, 470);
    const bool trouble = v.files_dot == EOH_DOT_BAD || v.files_dot == EOH_DOT_WARN || v.picture_dot == EOH_DOT_BAD;
    const std::string state = std::string(v.files) + "  \u00b7  " + v.picture;
    Text(g_body, 12.5f, 54, 687, trouble ? kAmber : Rgb(0x9e95b8), state.c_str(), 470);
    const bool card = InfoCards(look, news);
    Keys({{"Enter", news ? Tr("Open") : item.key}, {"L1 \u00b7 R1", Tr("Tabs")}, {"F1 / R3 + L2", Tr("Menu in the game")}, {"Esc", Tr("Quit")}}, 548);

    if (tab == TAB_PLAY || tab == TAB_ONLINE) v.tab = tab, news = false;
    else if (tab > 0) Act(items[tab].action);
    else if (card || (news && !g_blocked && Accept())) Act(EOH_ACT_UPDATE);
    else if (go || (!g_blocked && Accept())) Act(item.action);
    else if (BackKey()) Act(EOH_ACT_QUIT);
}

void Dashes(float x, float y, float w, float h, float round, ImU32 c) {
    ImDrawList* d = Draw();
    d->PathRect(P(x, y), P(x + w, y + h), round * g_scale);
    std::vector<ImVec2> way(d->_Path.Data, d->_Path.Data + d->_Path.Size);
    d->PathClear();
    way.push_back(way.front());
    const float on = 12 * g_scale, off = 8 * g_scale;
    float left = on;
    bool ink = true;
    for (size_t i = 0; i + 1 < way.size(); ++i) {
        ImVec2 a = way[i];
        const ImVec2 b = way[i + 1];
        for (float length; (length = std::hypot(b.x - a.x, b.y - a.y)) > 0.01f;) {
            const float step = std::min(left, length);
            const ImVec2 to(a.x + (b.x - a.x) * step / length, a.y + (b.y - a.y) * step / length);
            if (ink) d->AddLine(a, to, c, 2.2f * g_scale);
            a = to, left -= step;
            if (left <= 0.01f) ink = !ink, left = ink ? on : off;
        }
    }
}
void FolderSign(float x, float y) { // 108 x 66, from its middle
    ImDrawList* d = Draw();
    x -= 54, y -= 33;
    const auto shape = [&](float in, const Run& run) {
        const int from = d->VtxBuffer.Size;
        Box(x + in, y + in, 46 - in * 2, 40, kWhite, 8 - in);
        Shape({{x + 34, y + in}, {x + 41 - in * .4f, y + in}, {x + 54, y + 13 + in}, {x + 54, y + 30}, {x + 34, y + 30}}, kWhite);
        Box(x + in, y + 13 + in, 108 - in * 2, 53 - in * 2, kWhite, 8 - in);
        Tint(from, run, x, y, 108, 66);
    };
    shape(0, kBevel), shape(3, Plain(Rgb(0x2b1660)));
    d->AddLine(P(x + 54, y + 22), P(x + 54, y + 46), kGold, 4.5f * g_scale);
    d->PathLineTo(P(x + 42, y + 37)), d->PathLineTo(P(x + 54, y + 49)), d->PathLineTo(P(x + 66, y + 37));
    d->PathStroke(kGold, 4.5f * g_scale);
}
void PathBox(float y, const char* path, ImU32 edge) {
    Box(474, y, 698, 38, Rgb(0x0d0818), 6);
    Outline(474, y, 698, 38, 6, 1.2f, Plain(edge));
    Text(g_mono, 14, 492, y + 19, Rgb(0xc8bfd6), Cut(g_mono, 14, path, 662).c_str());
}
void Files() {
    EohView& v = *g_view;
    const Look look = LookFor(ART_SEAM_SETUP);
    Backdrop(ART_PANEL, look);
    SetupStrip(0, Tr("Your game"), look);
    SideHead(ART_HEAD_FILES, "YOUR GAME");
    Paragraph(14, 46, 322, 296, 21, kText, Tr("Your own European PS4 copy, version 1.00."), true, &g_semi);
    const Face label = Tracked(g_bold, 1.2f);
    Text(label, 12, 46, 385, Rgb(0xd9b452), Upper(Tr("Inside the folder:")).c_str(), 296);
    static const char* const names[] = {"eboot.bin", "data", "sce_sys", "sce_module"};
    for (int i = 0; i < 4; ++i) {
        const float x = i % 2 ? 190.0f : 46.0f, y = i > 1 ? 434.0f : 398.0f;
        const int state = v.item[i];
        const ImU32 edge = state ? DotColor(state) : Rgb(0x5a4a86);
        Box(x, y, 134, 28, Rgb(0x17102a), 5);
        Outline(x, y, 134, 28, 5, 1.2f, Plain((edge & ~IM_COL32_A_MASK) | ImU32(190) << IM_COL32_A_SHIFT));
        if (state) Mark(x + 16, y + 14, 6.5f, state);
        else Shape({{x + 16, y + 10}, {x + 20, y + 14}, {x + 16, y + 18}, {x + 12, y + 14}}, Rgb(0xe8c254));
        Text(g_mono, 13, x + 30, y + 14, state == EOH_DOT_OK ? Rgb(0xb8f4b2) : state == EOH_DOT_BAD ? Rgb(0xff9ea6) : kText, names[i], 100);
    }

    Card(408, 76, 830, 374, {.cut = 16, .thick = 2.2f, .ticks = 2, .name = "the panel"});
    const bool fixing = !v.checking && v.fix_title[0];
    const ImU32 state = !fixing ? kGold : DotColor(v.fix_dot);
    Box(440, 106, 766, 314, fixing && v.fix_dot == EOH_DOT_BAD ? Rgb(0x180a16, .88f) : Rgb(0x0c0918, .88f), 12);
    Dashes(440, 106, 766, 314, 12, !fixing ? Rgb(0xd9b452) : state);
    constexpr float middle = 823;
    if (v.checking) {
        FolderSign(middle, 186);
        Centred(g_serif, 30, middle, 256, kText, Tr("Checking your game\u2026"), 700);
        PathBox(296, v.folder, Rgb(0x7d6028));
    } else if (!fixing) {
        FolderSign(middle, 180);
        const char* const drop = Tr("Drop your game folder here");
        Centred(g_serif, Fit(g_serif, 30, drop, 700, 22), middle, 246, kText, drop, 700);
        Centred(g_body, 16.5f, middle, 283, kDim, Tr("or any folder it is in. We will find it."), 700);
        if (ButtonRow({{Tr("Choose folder"), true}}, 474, 326, 698) == 0) Act(EOH_ACT_PICK);
    } else {
        // Title, message, folder and buttons, in the middle of the dashed line together. A long message gets smaller letters.
        float size = 15.5f, pitch = 23, h = 0;
        for (;; size -= .5f, pitch -= .7f) {
            h = Paragraph(size, 0, 0, 640, pitch, kText, v.fix, false);
            if (h <= 118 || size <= 13) break;
        }
        const float path = v.folder[0] ? 54.0f : 0, all = 40 + h + 16 + path + kButtonH;
        if (all > 290) ++g_misfits;
        float y = 263 - all / 2;
        Mark(496, y + 26, 22, v.fix_dot);
        Outline(474, y + 4, 44, 44, 22, 2.4f, kBevel);
        Text(g_serif, Fit(g_serif, 25, v.fix_title, 640, 17), 534, y + 15, v.fix_dot == EOH_DOT_BAD ? Rgb(0xffd2d8) : v.fix_dot == EOH_DOT_OK ? Rgb(0xc8ffa2) : Rgb(0xffe2ac), v.fix_title, 640);
        Paragraph(size, 534, y + 36, 640, pitch, Rgb(0xe4d6e0), v.fix);
        y += 40 + h + 12;
        if (path > 0) PathBox(y, v.folder, (state & ~IM_COL32_A_MASK) | ImU32(110) << IM_COL32_A_SHIFT), y += path;
        y += 4;
        std::vector<Choice> choices{{Tr("Choose another folder"), !v.can_next}, {Tr("Check again"), false}};
        if (v.can_anyway) choices.push_back({Tr("Use it anyway"), false});
        const int actions[] = {EOH_ACT_PICK, EOH_ACT_RECHECK, EOH_ACT_ANYWAY};
        if (const int pressed = ButtonRow(choices, 456, y, 734); pressed >= 0) Act(actions[pressed]);
    }
    const bool next = v.can_next && !v.checking;
    GoodToKnow(46, 574, next ? 690 : 1192, 70, fixing && v.fix_dot == EOH_DOT_BAD ? Tr("All four parts come from the same copy of the game. The port brings no game files.")
                                                                                  : Tr("Your game folder stays as it is. The port only reads it."));
    const bool back = FootLink(v.first ? Tr("Quit") : Tr("Back"));
    const char* const leave = v.first ? Tr("Quit") : Tr("Back");
    const bool done = next && Arrow("done", ART_DONE, v.theme ? ART_ARROW_DIO : ART_ARROW, 768, 574);
    if (v.checking) Keys({{"Esc", leave}}, 400);
    else if (next) Keys({{"Enter", Tr("Done")}, {"F5", Tr("Check again")}, {"Esc", leave}}, 400);
    else if (fixing) Keys({{"Enter", Tr("Choose another folder")}, {"F5", Tr("Check again")}, {"Esc", leave}}, 400);
    else Keys({{"Enter", Tr("Choose folder")}, {"Esc", leave}}, 400);
    if (done || (next && MainKey())) Act(EOH_ACT_NEXT);
    else if (back || BackKey()) Act(v.first ? EOH_ACT_QUIT : EOH_ACT_BACK);
    else if (!v.checking && MainKey()) Act(EOH_ACT_PICK);
    else if (!g_blocked && ImGui::IsKeyPressed(ImGuiKey_F5, false)) Act(EOH_ACT_RECHECK);
}

// The first setup's end: the game is complete and the picture settings are picked. Play is one press away.
void Found() {
    EohView& v = *g_view;
    const bool good = v.files_dot == EOH_DOT_OK;
    // The maker's name is left out: "GeForce RTX 5070 Ti" fits.
    const char* const card = std::strncmp(v.card, "NVIDIA ", 7) ? v.card : v.card + 7;
    const Look look = LookFor(ART_SEAM_PLAY);
    Backdrop(v.theme ? ART_HOME_DIO : ART_HOME, look);
    SetupStrip(2, Tr("Ready"), look);
    SideHead(ART_HEAD_FOUND, "FOUND IT");
    const float x = 42, w = 304, in = x + 20, room = w - 40;
    std::string found = v.found;
    std::replace(found.begin(), found.end(), '\n', ' ');
    const float text_h = Paragraph(13.5f, 0, 0, room, 19, kText, found.c_str(), false), h = text_h + 130, y = 322;
    if (y + h > 490) ++g_misfits;
    static const Run warned{{{0, Rgb(0xffe2ac)}, {.5f, Rgb(0xffb838)}, {1, Rgb(0x8a5a10)}, {}}, 3, 0};
    Card(x, y, w, h, {.cut = 11, .run = good ? &kEmerald : &warned});
    Mark(in + 10, y + 26, 12, v.files_dot);
    Text(g_serif, 21, in + 32, y + 26, good ? Rgb(0xc8ffa2) : Rgb(0xffe2ac), good ? Tr("All there") : Tr("Changed"), room - 32);
    Paragraph(13.5f, in, y + 45, room, 19, kText, found.c_str());
    float at = y + 45 + text_h + 9;
    Rule(in, at, room);
    const Face label = Tracked(g_bold, .8f);
    const std::string best = Upper(v.preset < 0 ? Tr("Picture") : v.preset == v.suggested ? Tr("Best for this PC") : Tr("You picked"));
    Text(label, 11.5f, in, at + 16, Rgb(0xd9b452), best.c_str(), room);
    Text(g_bold, Fit(g_bold, 14, v.picture, room, 11), in, at + 37, kText, v.picture, room);
    const float link = Wide(g_bold, 12.5f, Tr("Change"));
    const std::string shown = Cut(g_body, 12.5f, card, room - link - 24);
    const float card_w = Text(g_body, 12.5f, in, at + 58, Rgb(0xb4acc8), shown.c_str());
    if (Link("change", Tr("Change"), g_bold, 12.5f, in + card_w + 18, at + 58, kGold)) Act(EOH_ACT_CHANGE_PICTURE);
    const std::string know = Filled(Tr("**F1**, or **R3 + L2** on a controller, opens settings.\n**F12** saves a picture of the game.\n"
                                    "Your saves are in the **%s** folder."), v.data_folder);
    GoodToKnow(548, 562, 702, 98, know.c_str(), 13.5f, 20);
    const bool play = Arrow("play", ART_PLAY, v.theme || good ? ART_ARROW_DIO : ART_ARROW, 40, 574);
    const bool back = FootLink(Tr("Back"));
    Keys({{"Enter", Tr("Play")}, {"Esc", Tr("Back")}}, 548);
    if (play || MainKey()) Act(EOH_ACT_PLAY);
    else if (back || BackKey()) Act(EOH_ACT_BACK);
}

void PictureCards() {
    EohView& v = *g_view;
    const Look look = LookFor(ART_SEAM_ONLINE);
    Backdrop(ART_PANEL_CYAN, look);
    SetupStrip(1, Tr("Picture"), look);
    SideHead(ART_HEAD_PICTURE, "PICTURE");
    Box(46, 334, 298, 60, Rgb(0x140e28), 8);
    Outline(46, 334, 298, 60, 8, 1.3f, kSoft);
    Holds("its box", 46, 334, 298, 60, 6);
    const Face label = Tracked(g_bold, 1.2f);
    Text(label, 11, 62, 352, Rgb(0xd9b452), Upper(Tr("Your graphics card")).c_str(), 266);
    const float size = Fit(g_serif, 17, v.card, 266, 13);
    Text(g_serif, size, 62, 374, kText, Cut(g_serif, size, v.card, 266).c_str());
    const char* const more = v.preset < 0 ? Tr("You have your own settings now. Choosing one of these replaces them.")
                                          : Tr("Every single setting is in the game's own menu: press **F1**, or **R3 + L2** on a controller.");
    if (Paragraph(13.5f, 46, 404, 304, 19, Rgb(0xd6d0e6), more) > 80) ++g_misfits;
    const struct { const char *name, *text; } cards[] = {
        {Tr("Low-end PC"), Tr("30 FPS at 720p. For slow or very old PCs.")},
        {Tr("Fast"), Tr("30 FPS at 1080p. For laptops and older PCs.")},
        {Tr("Balanced"), Tr("60 FPS at 1080p. For most graphics cards.")},
        {Tr("Sharp"), Tr("60 FPS at 1440p. For strong graphics cards.")},
    };
    const char* const gives[] = {Tr("Smooth motion"), Tr("Sharp picture"), Tr("Easy on the PC")};
    static const int marks[4][3] = {{1, 1, 4}, {1, 2, 3}, {4, 3, 2}, {4, 4, 1}};
    for (int i = 0; i < 4; ++i) {
        const float x = 408 + float(i) * 212, y = 96, w = 196, h = 354, in = x + 18, room = w - 32;
        const Hit hit = Area(cards[i].name, x, y, w, h);
        const bool on = v.preset == i;
        Card(x, y, w, h, {.cut = 12, .thick = on ? 3.0f : hit.hot ? 2.4f : 1.5f, .run = on ? &kEmerald : hit.hot ? &kBevel : &kSoft});
        if (hit.focus) Ring(x, y, w, h, 12);
        Text(g_serif, Fit(g_serif, 24.5f, cards[i].name, room - (on ? 28 : 0), 16), in, 136, on ? Rgb(0xc2ff96) : kText, cards[i].name, room);
        if (on) Mark(x + w - 28, 136, 10, EOH_DOT_OK);
        Rule(in, 160, room - 4);
        // "30 FPS at 720p." and below it who it is for.
        const std::string text = cards[i].text;
        const size_t stop = text.find(". ");
        const std::string gist = text.substr(0, stop == text.npos ? stop : stop + 1), who = stop == text.npos ? "" : text.substr(stop + 2);
        Text(g_bold, Fit(g_bold, 14.5f, gist.c_str(), room, 12), in, 183, kText, gist.c_str(), room);
        if (Paragraph(12.5f, in, 196, room, 17, Rgb(0xb4acc8), who.c_str()) > 36) ++g_misfits;
        for (int row = 0; row < 3; ++row) {
            const float at = 254 + float(row) * 56;
            Text(g_semi, 12.5f, in, at, Rgb(0xc8c2da), gives[row], room);
            for (int pip = 0; pip < 4; ++pip) {
                const float px = in + float(pip) * 39;
                Slash(px - 1, at + 13, 32, 12, 4, kInk);
                const int from = Draw()->VtxBuffer.Size;
                Slash(px, at + 14, 30, 10, 4, pip < marks[i][row] ? kWhite : Rgb(0x231a3a));
                if (pip < marks[i][row]) Tint(from, on ? kEmerald : kBevel, px, at + 14, 34, 10);
            }
        }
        if (v.suggested == i) {
            const std::string best = Upper(Tr("Best for this PC"));
            const Face f = Tracked(g_bold, .6f);
            const float letters = Fit(f, 11.5f, best.c_str(), w - 46, 9), tag = Wide(f, letters, best.c_str()) + 42, tx = x + (w - tag) / 2;
            Slash(tx - 2, 82, tag - 4, 27, 8, kInk);
            const int from = Draw()->VtxBuffer.Size;
            Slash(tx, 84, tag - 8, 23, 7, kWhite);
            Tint(from, on ? kEmerald : kBevel, tx, 84, tag, 23);
            Star(tx + 18, 95.5f, 5.5f, kInk);
            ++g_layer; // it hangs over the card's edge on purpose
            Text(f, letters, tx + 28, 95.5f, kInk, best.c_str());
            --g_layer;
        }
        if (hit.pressed) Act(EOH_ACT_PRESET, i);
    }
    const bool back = FootLink(Tr("Back"));
    const bool done = Arrow("done", ART_DONE, ART_ARROW_DIO, 768, 574);
    Keys({{"\u2190 \u00b7 \u2192", Tr("Choose")}, {"Enter", Tr("Done")}, {"Esc", Tr("Back")}}, 400);
    if (done || MainKey()) Act(EOH_ACT_FINISH);
    else if (back || BackKey()) Act(EOH_ACT_BACK);
}

void Settings() {
    EohView& v = *g_view;
    const Look look = LookFor(ART_SEAM_SETUP);
    Backdrop(ART_PANEL, look);
    const int tab = Strip(TAB_SETTINGS, look);
    SideHead(ART_HEAD_SETTINGS, "SETTINGS");
    const bool update = v.update[0] != 0;
    Card(44, 328, 304, 126, {.thick = 1.5f, .run = &kSoft});
    Kicker(64, 349, Tr("This launcher"), 264, 11.5f, 1.4f);
    Dot(70, 372, update ? EOH_DOT_WARN : v.up_to_date ? EOH_DOT_OK : EOH_DOT_NONE);
    std::string version = update ? Filled(Tr("%s is out"), v.update) : v.up_to_date ? Filled(Tr("%s, up to date"), v.version) : std::string(v.version);
    if (version[0] >= 'a' && version[0] <= 'z') version[0] = char(version[0] - 32);
    const float version_w = Text(g_bold, 14.5f, 84, 372, update ? Rgb(0xffe2ac) : Rgb(0xd8ffce), version.c_str(), 250);
    if (update && Link("update", Tr("Update"), g_bold, 13, 84 + version_w + 16, 372, kGold)) Act(EOH_ACT_UPDATE);
    Rule(64, 390, 264);
    if (Paragraph(13, 64, 396, 270, 19, Rgb(0xd4cee6), Tr("In the game, **F1** opens every other setting. On a controller: **R3 + L2**.")) > 58) ++g_misfits;

    Card(404, 76, 838, 374, {.cut = 15, .thick = 2.2f, .ticks = 2, .name = "the panel"});
    const auto row = [&](int n, const char* label, int dot, const char* value, const char* button, int action) {
        const float y = 119 + float(n) * 48;
        bool lit = false, pressed = false;
        const float bw = button ? std::max(94.0f, Wide(g_bold, 12.8f, button) + 32) : 0;
        ImDrawList* d = Draw();
        d->ChannelsSplit(2), d->ChannelsSetCurrent(1); // the light behind the line is known after its button
        if (button) pressed = RowButton(label, button, 1208, y, &lit);
        float x = 620;
        if (dot != EOH_DOT_NONE) Dot(x + 6, y, dot), x += 20;
        Text(g_serif, Fit(g_serif, 16, label, 170, 12), 438, y, Rgb(0xedd074), label, 170);
        Text(g_semi, 15, x, y, Rgb(0xf2eef8), Cut(g_semi, 15, value, 1208 - bw - 20 - x).c_str());
        d->ChannelsSetCurrent(0);
        if (lit) Box(422, y - 20, 802, 40, Rgb(0x2b1752, .56f), 6), Outline(422, y - 20, 802, 40, 6, 1, Plain(Rgb(0xd9b452, .4f)));
        else if (n < 6) Rule(432, y + 24, 782, .28f);
        d->ChannelsMerge();
        if (pressed) Act(action);
    };
    const bool bad = v.picture_dot == EOH_DOT_BAD;
    row(0, Tr("Picture"), v.picture_dot, v.picture, bad ? Tr("Fix this") : Tr("Change"), bad ? EOH_ACT_CARD_HELP : EOH_ACT_CHANGE_PICTURE);
    row(1, Tr("Online name"), EOH_DOT_NONE, v.name[0] ? v.name : Tr("Not chosen yet"), v.name[0] ? Tr("Change") : Tr("Choose"), EOH_ACT_CHANGE_NAME);
    row(2, Tr("Online"), v.server_dot, v.server, v.server_dot == EOH_DOT_BAD ? Tr("Try again") : nullptr, EOH_ACT_SERVER);
    row(3, Tr("Game files"), v.files_dot, v.files, Tr("Change"), EOH_ACT_CHANGE_FILES);
    row(4, Tr("Saves"), v.saves_dot, v.saves_line, Tr("Manage"), EOH_ACT_SAVES);
    row(5, Tr("Screenshots"), EOH_DOT_NONE, v.shots, Tr("Open folder"), EOH_ACT_SHOTS);
    row(6, Tr("Launcher theme"), EOH_DOT_NONE, v.theme ? Tr("DIO and the moon") : "8 JoJos", Tr("Switch"), EOH_ACT_THEME);
    const int actions[] = {EOH_ACT_STEAM, EOH_ACT_REPORT, EOH_ACT_HELP};
    if (const int pressed = ButtonRow({{Tr("Add to Steam"), true}, {Tr("Report a problem"), false}, {Tr("Help and credits"), false}}, 404, 581, 838); pressed >= 0) Act(actions[pressed]);
    const bool back = FootLink(Tr("Back"));
    Keys({{"Enter", Tr("Choose")}, {"L1 \u00b7 R1", Tr("Tabs")}, {"F1 / R3 + L2", Tr("Menu in the game")}, {"Esc", Tr("Back")}}, 400);
    int go = tab;
    if (Pressed({ImGuiKey_GamepadL1})) go = TAB_ONLINE;
    if (Pressed({ImGuiKey_GamepadR1})) go = TAB_MODS;
    if (go == TAB_QUIT) Act(EOH_ACT_QUIT);
    else if (tab == TAB_MODS) Act(EOH_ACT_MODS);
    else if (go >= 0 && go != TAB_SETTINGS) v.tab = go, Act(EOH_ACT_BACK);
    else if (back || BackKey()) Act(EOH_ACT_BACK);
}

// The backups of the saves, newest first, in two columns. The marked one is what Restore puts back.
constexpr float kSaveH = 40, kSavePitch = 48;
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
        if (!now) Plate(cx, cy, card, kSaveH, 7, on ? Rgb(0x1a3320) : hit.hot ? Rgb(0x34255a) : Rgb(0x1b1330));
        Edge(cx, cy, card, kSaveH, 7, on ? 2.2f : 1.3f, on ? kEmerald : now ? Plain(Rgb(0x5a4a86, .6f)) : kSoft);
        if (hit.focus) Ring(cx, cy, card, kSaveH, 7);
        Holds("its card", cx, cy, card, kSaveH, 5.5f);
        Text(g_semi, 14.5f, cx + 16, cy + kSaveH / 2, now ? Rgb(0x9e95b8) : kText, v.saves[i]);
        if (now) Text(g_body, 13, cx + card - 16 - Wide(g_body, 13, Tr("in use")), cy + kSaveH / 2, Rgb(0x9e95b8), Tr("in use"));
        else if (on) Mark(cx + card - 24, cy + kSaveH / 2, 9, EOH_DOT_OK);
        if (hit.pressed) Act(EOH_ACT_SAVE_PICK, i);
    }
}

// Purple diamonds in the message's head, kept inside its cut corners.
void Harlequin(float x, float y, float w, float h, float cut) {
    const ImVec2 head[] = {{x + cut, y}, {x + w - cut, y}, {x + w, y + cut}, {x + w, y + h}, {x, y + h}, {x, y + cut}};
    Shape({head[0], head[1], head[2], head[3], head[4], head[5]}, Rgb(0x1d0d3c));
    for (float at = x; at < x + w; at += 36) {
        std::vector<ImVec2> piece{{at + 18, y}, {at + 36, y + h / 2}, {at + 18, y + h}, {at, y + h / 2}};
        for (int side = 0; side < 6 && !piece.empty(); ++side) { // cut by every side of the head
            const ImVec2 p = head[side], q = head[(side + 1) % 6];
            const auto in = [&](ImVec2 c) { return (q.x - p.x) * (c.y - p.y) - (q.y - p.y) * (c.x - p.x); };
            std::vector<ImVec2> left;
            for (size_t i = 0; i < piece.size(); ++i) {
                const ImVec2 a = piece[i], b = piece[(i + 1) % piece.size()];
                const float da = in(a), db = in(b);
                if (da >= 0) left.push_back(a);
                if ((da > 0 && db < 0) || (da < 0 && db > 0)) left.push_back({a.x + (b.x - a.x) * da / (da - db), a.y + (b.y - a.y) * da / (da - db)});
            }
            piece = left;
        }
        if (piece.size() < 3) continue;
        for (ImVec2& p : piece) p = P(p.x, p.y);
        Draw()->AddConvexPolyFilled(piece.data(), int(piece.size()), Rgb(0x321862, .82f));
    }
}
void Notice(bool opened) {
    EohView& v = *g_view;
    Box(0, 0, kWidth, kHeight, Rgb(0x06030e, .74f));
    constexpr float w = 700, x = (kWidth - w) / 2, text_w = w - 80, head = 60, cut = 15;
    float size = 16, pitch = 24, text_h = 0, h = 0;
    for (;; size -= .5f, pitch -= .8f) { // the longest get smaller letters
        text_h = Paragraph(size, 0, 0, text_w, pitch, kText, v.notice_text, false);
        h = head + 22 + text_h + (v.notice_input ? 64 : 0) + (v.notice_saves ? SavesHeight() + 10 : 0) + (v.notice_bar ? 36 : 0) + (v.button_count ? 100 : 26);
        if (h <= 600 || size <= 13.5f) break;
    }
    const float y = (kHeight - h) / 2;
    if (h > 650) ++g_misfits;
    Shadow(x, y, w, h, cut, 14);
    Card(x, y, w, h, {.cut = cut, .thick = 2.5f, .name = "the message"});
    Harlequin(x + 1, y + 1, w - 2, head - 1, cut);
    Box(x + 1, y + head - 1, w - 2, 2, Rgb(0xd9a848));
    Edge(x, y, w, h, cut, 2.5f, kBevel);
    Ticks(x + cut + 3, y - 1, 2);
    Icon(ART_STAR, x + 40, y + head / 2);
    const Face title = Tracked(g_italic, 1.2f);
    Text(title, Fit(title, 23, v.notice_title, w - 108, 15), x + 70, y + head / 2, kGold, v.notice_title, w - 108);
    Paragraph(size, x + 40, y + head + 20, text_w, pitch, kText, v.notice_text);
    float at = y + head + 32 + text_h;
    bool enter = false;
    const bool typing = v.notice_input && ImGui::GetIO().WantTextInput;
    if (v.notice_input) {
        enter = NameBox(x + 40, at, 280, opened);
        Paragraph(13.5f, x + 340, at + 2, text_w - 300, 20, v.edit_problem[0] ? Rgb(0xff9ea6) : kDim,
                  v.edit_problem[0] ? v.edit_problem : Tr("3 to 16 letters or numbers.\nOther players see this."));
        at += 64;
    }
    if (v.notice_saves) at += 6, SavesList(x + 40, at, text_w), at += SavesHeight() + 4;
    if (v.notice_bar) {
        const float done = text_w * float(std::clamp(v.progress, 0, 1000)) / 1000;
        Slash(x + 40, at, text_w - 8, 18, 8, Rgb(0x7d6028));
        Slash(x + 41.6f, at + 1.4f, text_w - 11, 15.2f, 6.8f, Rgb(0x221738));
        if (done > 14) {
            const int from = Draw()->VtxBuffer.Size;
            Slash(x + 40, at, done - 8, 18, 8, kWhite);
            Tint(from, kGauge, x + 40, at, text_w, 18);
        }
    }
    int pressed = -1;
    if (v.button_count) { // the main one on the right; the first in the list
        Rule(x + 36, y + h - 82, w - 72);
        std::vector<Choice> choices;
        for (int i = v.button_count - 1; i >= 0; --i) choices.push_back({v.buttons[i].label, i == 0});
        // The marker comes along from what opened this message: otherwise Enter and a controller's A stay behind it.
        const int row = ButtonRow(choices, x + 30, y + h - 66, w - 60, opened && !v.notice_input ? v.button_count - 1 : -1);
        if (row >= 0) pressed = v.button_count - 1 - row;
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
void TitleButtons() {
    const float x = kWidth - kTitleButtons;
    const Hit small = MouseArea("minimize", x, 0, 44, 36), close = MouseArea("close", x + 44, 0, 44, 36, !g_view->busy);
    Box(x, 0, 44, 36, small.hot ? Rgb(0x3c237a) : Rgb(0x090712, .52f));
    Box(x + 44, 0, 44, 36, close.hot ? Rgb(0xc42b1c) : Rgb(0x090712, .52f));
    const ImU32 c = Rgb(0xf5f2ec);
    Box(x + 15, 17, 15, 2, c);
    const float cx = x + 66, cy = 18, r = 6.5f;
    Draw()->AddLine(P(cx - r, cy - r), P(cx + r, cy + r), c, 2 * g_scale);
    Draw()->AddLine(P(cx - r, cy + r), P(cx + r, cy - r), c, 2 * g_scale);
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
    if (GetMonitorInfoW(monitor, &info)) // three quarters of a large screen, so its small letters are easy to read
        scale = std::min({std::max(scale, float(info.rcWork.right - info.rcWork.left) * .75f / kWidth), float(info.rcWork.right - info.rcWork.left) / kWidth, float(info.rcWork.bottom - info.rcWork.top) / kHeight});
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
        const float x = float(at.x) / g_scale, y = float(at.y) / g_scale;
        const bool button = std::any_of(g_title_hits.begin(), g_title_hits.end(), [&](const ImVec4& r) { return x >= r.x && x < r.z && y >= r.y && y < r.w; });
        return y < kNavHeight && !button ? HTCAPTION : HTCLIENT;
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
    for (Picture& p : g_art) Release(p.view); // made again when they are drawn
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
// What the controllers did since the last picture (eoh_pad.h; Dear ImGui's own reader knows Xbox controllers only).
void Pads() {
    ImGuiIO& io = ImGui::GetIO();
    if (eoh_pad_there()) io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    else io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
    static const struct { unsigned bit; ImGuiKey key; } keys[] = {
        {EOH_PAD_UP, ImGuiKey_GamepadDpadUp}, {EOH_PAD_DOWN, ImGuiKey_GamepadDpadDown}, {EOH_PAD_LEFT, ImGuiKey_GamepadDpadLeft},
        {EOH_PAD_RIGHT, ImGuiKey_GamepadDpadRight}, {EOH_PAD_SOUTH, ImGuiKey_GamepadFaceDown}, {EOH_PAD_EAST, ImGuiKey_GamepadFaceRight},
        {EOH_PAD_WEST, ImGuiKey_GamepadFaceLeft}, {EOH_PAD_NORTH, ImGuiKey_GamepadFaceUp}, {EOH_PAD_L1, ImGuiKey_GamepadL1},
        {EOH_PAD_R1, ImGuiKey_GamepadR1}, {EOH_PAD_STICK_UP, ImGuiKey_GamepadLStickUp}, {EOH_PAD_STICK_DOWN, ImGuiKey_GamepadLStickDown},
        {EOH_PAD_STICK_LEFT, ImGuiKey_GamepadLStickLeft}, {EOH_PAD_STICK_RIGHT, ImGuiKey_GamepadLStickRight}};
    for (unsigned held; eoh_pad_next(&held);)
        for (const auto& k : keys) io.AddKeyEvent(k.key, (held & k.bit) != 0);
}
void OneFrame(const ImVec2* size = nullptr) {
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    Pads();
    if (size) {
        ImGui::GetIO().DisplaySize = *size;
        ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    }
    ImGui::NewFrame();
    g_misfits = 0;
    g_inks.clear(), g_holders.clear(), g_title_hits.clear();
    Screen();
    ImGui::Render();
    const float clear[] = {.047f, .031f, .094f, 1};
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
    BOOL motion = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &motion, 0);
    g_still = !motion;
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
            eoh_pad_stop(); // the game has them now
            continue;
        }
        const int now[3] = {view->screen, view->notice, view->busy};
        if (std::memcmp(now, last, sizeof now)) {
            std::memcpy(last, now, sizeof now);
            lively = GetTickCount64() + 700;
        }
        eoh_pad_start(g_window);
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
    eoh_pad_stop();
    CloseAll();
    return ended;
}

extern "C" int eoh_ui_picture(HINSTANCE instance, EohView* view, float scale, const wchar_t* png) {
    g_view = view, g_act = [](EohView*, int, int, const char*) {};
    g_scale = scale;
    g_still = true;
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
