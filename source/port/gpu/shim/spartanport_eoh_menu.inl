// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: the options menu for Eyes of Heaven, in the look of the game's own menus. Included by
// spartanport_overlay.cpp inside its unnamed namespace, after the trophies it shows on a page of its own.
//
// The screen is laid out on a 1920 x 1080 stage, scaled to the window and centred. Letters come from the
// player's game files (spartanport_game_font.h); ribbons, headings and examples are our own drawings
// (menu_art/, embedded as menu_art.pack); the rest is drawn here. Every option is an Item, made anew each
// frame by its page's function from the live settings.

namespace EohMenu {

// ---- the game's letters as an ImGui font ----
SpartanGameFont::Font letters;
ImFont* letter_font = nullptr; // the game's, with DejaVu Sans for what it lacks; null: not found

const SpartanGameFont::Glyph* FindLetter(ImWchar code) {
    const auto found = letters.glyphs.find(unsigned(code));
    return found == letters.glyphs.end() ? nullptr : &found->second;
}
bool LetterBakedInit(ImFontAtlas*, ImFontConfig* src, ImFontBaked* baked, void*) {
    if (!src->MergeMode) {
        baked->Ascent = std::round(baked->Size * SpartanGameFont::Baseline / SpartanGameFont::Em);
        baked->Descent = baked->Ascent - baked->Size;
    }
    return true;
}
bool LetterLoad(ImFontAtlas* atlas, ImFontConfig* src, ImFontBaked* baked, void*, ImWchar code, ImFontGlyph* out,
                float* out_advance) {
    const SpartanGameFont::Glyph* letter = FindLetter(code);
    if (!letter) return false;
    const float scale = baked->Size / SpartanGameFont::Em;
    if (out_advance) {
        *out_advance = letter->advance * scale;
        return true;
    }
    out->Codepoint = code;
    out->AdvanceX = letter->advance * scale;
    if (letter->width <= 0 || letter->height <= 0 || code == ' ' || code == 0xA0) return true;
    // Whole pixels around the letter; each takes the average of the sheet's part under it.
    const float left = letter->bearing * scale, top = baked->Ascent - letter->top * scale;
    const int x0 = int(std::floor(left)), y0 = int(std::floor(top));
    const int w = int(std::ceil(left + float(letter->width) * scale)) - x0;
    const int h = int(std::ceil(top + float(letter->height) * scale)) - y0;
    const ImFontAtlasRectId pack = ImFontAtlasPackAddRect(atlas, w, h);
    if (pack == ImFontAtlasRectId_Invalid) return false;
    ImTextureRect* rect = ImFontAtlasPackGetRect(atlas, pack);
    ImVector<unsigned char>& pixels = atlas->Builder->TempBuffer;
    pixels.resize(w * h);
    const float step = float(SpartanGameFont::Zoom) / scale;
    const float sx = float(letter->x * SpartanGameFont::Zoom), sy = float(letter->y * SpartanGameFont::Zoom);
    const float ex = sx + float(letter->width * SpartanGameFont::Zoom), ey = sy + float(letter->height * SpartanGameFont::Zoom);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float ax = sx + (float(x0 + x) - left) * step, ay = sy + (float(y0 + y) - top) * step;
            const float sum = SpartanGameFont::Coverage(letters, std::max(ax, sx), std::max(ay, sy),
                                                        std::min(ax + step, ex), std::min(ay + step, ey));
            pixels[y * w + x] = static_cast<unsigned char>(std::clamp(sum / (step * step) + 0.5f, 0.0f, 255.0f));
        }
    }
    out->X0 = float(x0), out->Y0 = float(y0);
    out->X1 = float(x0 + w), out->Y1 = float(y0 + h);
    out->Visible = true;
    out->PackId = pack;
    ImFontAtlasBakedSetFontGlyphBitmap(atlas, baked, src, out, rect, pixels.Data, ImTextureFormat_Alpha8, w);
    return true;
}

std::string GameArchives() {
#ifdef SPARTAN_OVERLAY_PREVIEW
    const char* folder = std::getenv("SPARTAN_PREVIEW_GAME");
    return folder ? folder : "";
#else
    char host[1024];
    return runtime_file_translate("/app0/data/sim", host, sizeof(host)) == 0 ? host : "";
#endif
}

void LoadLetters() {
    static bool tried = false;
    if (tried) return;
    tried = true;
#ifndef SPARTAN_OVERLAY_PREVIEW
    SpartanMenuSound::Start(GameArchives());
#endif
    std::string problem;
    if (!SpartanGameFont::Load(GameArchives(), letters, problem)) {
        std::printf("Overlay: the game's menu font is not used: %s\n", problem.c_str());
        return;
    }
    static const ImFontLoader loader = [] {
        ImFontLoader l;
        l.Name = "Eyes of Heaven";
        l.FontSrcContainsGlyph = [](ImFontAtlas*, ImFontConfig*, ImWchar code) { return FindLetter(code) != nullptr; };
        l.FontBakedInit = LetterBakedInit;
        l.FontBakedLoadGlyph = LetterLoad;
        return l;
    }();
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    ImFontConfig config;
    config.FontLoader = &loader;
    config.SizePixels = 18.0f;
    letter_font = atlas->AddFont(&config);
    if (!letter_font) return;
    ImFontConfig merge;
    merge.MergeMode = true;
    merge.DstFont = letter_font;
    merge.FontDataOwnedByAtlas = false;
    atlas->AddFontFromMemoryTTF(const_cast<unsigned char*>(spartanport_font_ttf),
                                int(spartanport_font_ttf_end - spartanport_font_ttf), 18.0f, &merge);
    std::printf("Overlay: menu letters from the game's files (%zu)\n", letters.glyphs.size());
}

// The game's font has Western European letters only: other languages keep the overlay's font whole, not a mix.
bool GameLettersFit() {
    const std::string_view code = SpartanUi::Languages[SpartanUi::language].code;
    return letter_font && code != "ru" && code != "pl" && code != "tr" && code != "zh";
}

// ---- pictures (menu_art.pack) ----
struct Picture {
    ImTextureData* texture = nullptr;
    float x = 0, y = 0, w = 0, h = 0; // on the picture's own page, in its pixels
    ImTextureData* halves[2] = {};    // the devices, full of fine lines: also at 1/2 and 1/4 of the size

    ImTextureData* Sized(float shown) const {
        const int level = SpartanPng::HalvingFor(int(w), shown, int(std::size(halves)) + 1);
        return level && halves[level - 1] ? halves[level - 1] : texture;
    }
};
std::unordered_map<std::string, Picture> pictures;
std::vector<std::string> wanted; // asked for while drawing: made before the next frame

// Before a frame: a picture becomes a texture, once. An unknown name stays empty.
void MakePicture(const std::string& name) {
    if (pictures.contains(name)) return;
    Picture& picture = pictures[name];
    const unsigned char* pack = spartanport_menu_art;
    const auto number = [&](size_t at) {
        uint32_t v;
        std::memcpy(&v, pack + at, 4);
        return v;
    };
    for (uint32_t i = 0; i < number(4); ++i) {
        const size_t at = 8 + 40 * size_t(i);
        if (std::strncmp(reinterpret_cast<const char*>(pack + at), name.c_str(), 24)) continue;
        SpartanPng::Image image;
        if (!SpartanPng::DecodeRgba(pack + number(at + 24), number(at + 28), image)) return;
        const auto texture = [](const SpartanPng::Image& from) {
            ImTextureData* tex = IM_NEW(ImTextureData)();
            tex->Create(ImTextureFormat_RGBA32, from.width, from.height);
            std::memcpy(tex->GetPixels(), from.rgba.data(), from.rgba.size());
            ImGui::RegisterUserTexture(tex);
            return tex;
        };
        picture = {texture(image), float(int32_t(number(at + 32))), float(int32_t(number(at + 36))), float(image.width), float(image.height)};
        if (name.starts_with("device_"))
            for (ImTextureData*& half : picture.halves) half = texture(image = SpartanPng::Half(image));
        return;
    }
}
const Picture* GetPicture(const std::string& name) {
    const auto found = pictures.find(name);
    if (found == pictures.end()) {
        wanted.push_back(name);
        return nullptr;
    }
    return found->second.texture ? &found->second : nullptr;
}

// ---- options ----
struct Item {
    std::string name;
    std::string group;          // the heading above it: the first of a group of options
    const char* help = "";
    std::string note;           // a cost or a state, in the teal box
    std::string value;          // the text on the right
    std::string picture;        // the example beside the help text
    float bar = -1.0f;          // 0 to 1: a slider's
    float usual = -1.0f;        // where the slider's default lies on it
    std::vector<std::string> choices; // every value there is, shown beside the list; `chosen` is the one in use
    int chosen = -1;
    std::string cells[2];       // Buttons page: keyboard, controller
    int cell_waiting = -1;
    std::string text;           // in place of `help`, already in the player's language
    const TrophyRow* trophy = nullptr; // Trophies page
    const char* action = nullptr; // what confirm does, when it is not the usual word
    bool pending = false;       // chosen, but runs from the next start
    bool waiting = false;       // something is typed into its value
    const char* reset_action = nullptr; // what the reset button does, when it is not that
    bool opens = false;         // confirm opens a page
    std::function<void(int)> change;     // left -1, right +1
    std::function<void()> press;         // confirm; without it confirm changes to the next value
    std::function<void(int)> pick;       // straight to one of `choices`; without it `change` goes there
    std::function<void(float)> slide;    // the mouse on a slider's bar, 0 to 1
    std::function<void()> reset;         // back to the default
};
using Items = std::vector<Item>;

enum Page : int { Game, Practice, PicturePage, Controls, Sound, Extras, RootCount, Buttons = RootCount, Mods, Cheats, Speed, Advanced, Trophies, Notices, Friends, MousePage, PageCount };
constexpr const char* kPageNames[PageCount] = {"Game", "Practice", "Graphics", "Controls", "Sound", "Extras",
                                               "Buttons", "Mods", "Cheats", "Performance", "Advanced", "Trophies", "Popups", "Friends", "Mouse"};
constexpr int kParent[PageCount] = {Game, Practice, PicturePage, Controls, Sound, Extras, Controls, Extras, Extras, Extras, Extras, Extras, Extras, Game, Controls};
int page = Game, row = 0, parent_row = 0, column = 0;
float bar_y = -1.0f, scroll = 0.0f; // the highlight's place, the list's
double restart_armed_until = 0.0, unlock_armed_until = 0.0;
bool alone = false;   // opened as the trophy list: back closes it
bool refused = false; // what was pressed cannot be done
bool leave_after = false; // what was pressed closes the menu

// ---- motion: clocks from 0 (just happened) to 1 (done) ----
float opened = 0.0f;                                         // the whole menu, in and out
float shifted = 1.0f, nudged = 1.0f, flashed = 1.0f, picked = 1.0f; // a new page, a changed value, a pressed row, a chosen row
int shift_way = 0, nudge_way = 0;                            // where the page and the value come from
float pill_x = -1.0f;                                        // the open tab's green pill
std::string picked_name;
std::atomic<bool> closing{false};
float Ease(float t) { return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t); } // fast, then settling
void Settle() { // no motion left (pictures)
    opened = shifted = nudged = flashed = picked = 1.0f;
    pill_x = -1.0f;
}

void Play(SpartanMenuSound::Cue cue) {
    const auto& s = SpartanSettings::Get();
    if (!s.eoh_menu_sounds) return;
#ifdef SPARTAN_OVERLAY_PREVIEW
    std::printf("Sound: %s\n", SpartanMenuSound::CueNames[size_t(cue)]);
#else
    SpartanMenuSound::Play(cue, s.master_volume);
#endif
}

void Go(int to, int to_row = 0) {
    shift_way = to >= RootCount ? 1 : page >= RootCount || to < page ? -1 : to > page ? 1 : 0;
    shifted = 0.0f;
    page = to;
    row = to_row;
    column = 0;
    bar_y = -1.0f;
    scroll = 0.0f;
    unlock_armed_until = restart_armed_until = 0.0;
    alone = false;
    if (to == Trophies) trophy_filter = trophy_grade = 0;
    auto& tab = SpartanSettings::Get().menu_tab;
    if (to < RootCount && tab != to) {
        tab = to;
        dirty = true;
    }
}
void Opened() {
    Go(std::clamp(SpartanSettings::Get().menu_tab.load(), 0, RootCount - 1));
    if (!closing.exchange(false)) opened = 0.0f; // opened again while sliding out: back from there
    shifted = 1.0f;
    pill_x = -1.0f;
    Play(SpartanMenuSound::Cue::Open);
}
void Closed() {
    closing = true;
    Play(SpartanMenuSound::Cue::Back);
}
void OpenTrophies() {
    SetOpen(true);
    Go(Trophies);
    shifted = 1.0f;
    alone = true;
}
bool ShowsTrophies() { return page == Trophies; }

// The controller's button names: SPARTAN_GLYPHS, else the kind of controller used.
bool Xbox() {
    static const char* style = std::getenv("SPARTAN_GLYPHS");
    return style ? !std::strcmp(style, "xbox") : pad_family == 1;
}

template <typename T>
T DefaultOf(const std::atomic<T>& value) {
    const std::ptrdiff_t at = reinterpret_cast<const char*>(&value) - reinterpret_cast<const char*>(&SpartanSettings::Get());
    return reinterpret_cast<const std::atomic<T>*>(reinterpret_cast<const char*>(&Defaults()) + at)->load();
}

Item Toggle(const char* name, std::atomic<bool>& value, const char* help, const char* note = "") {
    Item item{.name = Tr(name), .help = help, .note = Tr(note), .value = Tr(value ? "On" : "Off")};
    item.change = [&value](int) { Store(value, !value.load(), true); };
    item.reset = [&value] { Store(value, DefaultOf(value), true); };
    return item;
}
// `values`: what each label stores (null: its index).
Item Choose(const char* name, std::atomic<int>& value, const char* const* labels, const int* values, int count,
            const char* help, const char* note = "") {
    int at = 0;
    for (int i = 0; i < count; ++i)
        if ((values ? values[i] : i) == value.load()) at = i;
    Item item{.name = Tr(name), .help = help, .note = Tr(note), .value = Tr(labels[at])};
    item.chosen = at;
    for (int i = 0; i < count; ++i) item.choices.emplace_back(Tr(labels[i]));
    item.change = [&value, values, count, at](int d) {
        const int next = (at + d + count) % count;
        Store(value, values ? values[next] : next, true);
    };
    item.reset = [&value] { Store(value, DefaultOf(value), true); };
    return item;
}
Item Slide(const char* name, std::atomic<int>& value, int lo, int hi, int step, const char* help, const char* note = "") {
    const int now = value;
    Item item{.name = Tr(name), .help = help, .note = Tr(note), .value = std::to_string(now) + "%"};
    item.bar = float(now - lo) / float(hi - lo);
    item.usual = float(DefaultOf(value) - lo) / float(hi - lo);
    item.change = [&value, lo, hi, step](int d) { Store(value, std::clamp(value.load() + d * step, lo, hi), true); };
    item.slide = [&value, lo, hi, step](float at) {
        const int v = std::clamp(lo + int(std::lround(at * float(hi - lo) / float(step))) * step, lo, hi);
        Store(value, v, v != value.load());
    };
    item.reset = [&value] { Store(value, DefaultOf(value), true); };
    return item;
}
Item Link(const char* name, int to, const char* help) {
    Item item{.name = Tr(name), .help = help, .opens = true};
    item.press = [to] {
        parent_row = row;
        Go(to);
    };
    return item;
}
void Group(Items& items, size_t first, const char* name) { // the options from `first` on belong together
    if (first < items.size()) items[first].group = Tr(name);
}
Item Info(const char* name, std::string value, const char* help) {
    return Item{.name = Tr(name), .help = help, .value = std::move(value)};
}

// ---- pages ----
void GamePage(Items& items) {
    auto& s = SpartanSettings::Get();
    const bool fast = s.eoh_60fps_applied == 1;
    Item fps = Toggle("60 FPS", s.eoh_60fps, "Twice as smooth, at the game's normal speed.",
                      "Needs about twice the PC power of 30 FPS.");
    fps.pending = !s.eoh_60fps_forced && s.eoh_60fps != fast;
    if (s.eoh_60fps_forced)
        fps.note = Tr(fast ? "Your shortcut started the game at 60 FPS." : "Your shortcut started the game at 30 FPS.");
    items.push_back(std::move(fps));
    Group(items, 0, "General");
    if (photo_possible != SPARTAN_PHOTO_NONE) {
        Item photo{.name = Tr("Photo Mode"), .help = "Freezes the game and lets you fly the camera around, without gauges or text. Save the picture you like."};
        photo.note = Tr(photo_possible == SPARTAN_PHOTO_ONLINE ? "Photo Mode is for offline play only."
                        : photo_possible == SPARTAN_PHOTO_NO_SCENE ? "Photo Mode works in fights, cutscenes and while exploring."
                                                                   : "F10 opens it too.");
        photo.action = photo_on ? "Leave" : "Start";
        photo.press = [] {
            if (!photo_on && photo_possible != SPARTAN_PHOTO_READY) {
                refused = true;
                return;
            }
            SetPhoto(!photo_on);
            leave_after = true;
        };
        items.push_back(std::move(photo));
    }
    if (fast)
        items.push_back(Toggle("Fast menus", s.eoh_fast_menus,
                               "Menus and result screens move twice as fast. Fights and cutscenes stay the same."));
    if (s.eoh_cheats_supported)
        items.push_back(Toggle("Skip intro logos", s.eoh_skip_logos,
                               "Skips the company logos when the game starts."));
    items.push_back(Toggle("Pause while menu is open", s.pause_game, "Pauses the game while you use this menu. Online matches never pause."));
    items.push_back(Slide("Message size", s.menu_size, 75, 150, 5,
                          "The size of pop-ups, the trophy list and the performance display."));

    size_t from = items.size();
    if (friend_functions.list) { // started with Play Online
        items.push_back(Link("Friends", Friends, "Add players, answer requests and see who is online."));
        if (fast)
            items.push_back(Toggle("60 FPS rooms only", s.eoh_online_60_only, "Leaves online rooms where someone plays at 30 FPS.",
                                   "When off, everyone in such a room plays at 30 FPS."));
    }
    if (s.eoh_cheats_supported)
        items.push_back(Toggle("Discord status", s.eoh_discord, "Shows friends on Discord what you are playing.",
                               "Needs Discord open on this PC."));
    Group(items, from, "Online");

    from = items.size();
    if (s.eoh_60fps_applied != -1) { // Eyes of Heaven only
        static const char* languages[SpartanSettings::EohGameLanguageCount];
        for (int i = 0; i < SpartanSettings::EohGameLanguageCount; ++i) languages[i] = SpartanSettings::EohGameLanguages[i].name;
        Item game = Choose("Game language", s.eoh_game_language, languages, nullptr, SpartanSettings::EohGameLanguageCount,
                           "The language of the game's text. The voices stay Japanese.");
        const int next = SpartanSettings::EohGameLanguage();
        if (s.eoh_game_language == 0) {
            for (const SpartanSettings::EohLanguage& language : SpartanSettings::EohGameLanguages)
                if (language.console == next) game.value = language.name;
            game.note = Tr("Same as Windows");
        }
        game.pending = next != s.startup_eoh_game_language;
        items.push_back(std::move(game));
    }
    static std::vector<int> codes; // -1: the game's, or the launcher's when it says one
    static std::vector<const char*> names;
    static std::string same;
    const int launcher = SpartanSettings::DefaultUiLanguage();
    const char* follows = Tr(s.eoh_60fps_applied != -1 ? "Same as the game" : "Same as the launcher");
    codes.assign(1, -1);
    same = std::string(follows) + " (" + SpartanUi::Languages[launcher].name + ")";
    names.assign(1, same.c_str());
    for (int i = 0; i < SpartanUi::LanguageCount; ++i) {
        if (SpartanUi::Languages[i].code == "zh" && !SpartanUi::chinese_font) continue;
        codes.push_back(i);
        names.push_back(SpartanUi::Languages[i].name);
    }
    Item language = Choose("Menu language", s.ui_language, names.data(), codes.data(), int(codes.size()),
                           "The language of this menu and the trophies.");
    if (s.ui_language < 0) { // short enough for the row; the rest in the note
        language.value = SpartanUi::Languages[launcher].name;
        language.note = follows;
    }
    language.choices[0] = Tr("Automatic");
    const auto then_apply = [launcher] {
        const int chosen = SpartanSettings::Get().ui_language;
        ApplyLanguage(chosen >= 0 ? chosen : launcher);
    };
    language.change = [change = language.change, then_apply](int d) { change(d); then_apply(); };
    language.reset = [reset = language.reset, then_apply] { reset(); then_apply(); };
    items.push_back(std::move(language));
    Group(items, from, "Language");
}

// Game > Friends (online play only): the friends, the requests both ways and the players met in rooms, from the
// network library (SetFriends). Two players are friends once both have asked, so Accept sends a request back.
// Rows: the player's own name is typed in the first one, with the keyboard or letter by letter with a controller.
constexpr std::string_view kNameLetters = "abcdefghijklmnopqrstuvwxyz0123456789-_";
struct NameEntry {
    bool active = false;
    std::string text;
    int held = 0;       // the controller's up or down: goes on while held
    double next = 0.0;
} name_entry;
bool friends_unsent = false; // the last request did not go out: not signed in
double friends_listed = -10.0;

void SendName() {
    if (name_entry.text.size() < 3) return Play(SpartanMenuSound::Cue::Refuse);
    friends_unsent = !friend_functions.request(name_entry.text.c_str());
    Play(friends_unsent ? SpartanMenuSound::Cue::Refuse : SpartanMenuSound::Cue::Confirm);
    if (!friends_unsent) name_entry = {};
    name_entry.active = false;
    friends_listed = -10.0;
}
void TurnLetter(int way) {
    std::string& text = name_entry.text;
    if (text.empty()) {
        text = way > 0 ? "a" : "_";
    } else {
        const size_t n = kNameLetters.size(), at = kNameLetters.find(char(std::tolower(static_cast<unsigned char>(text.back()))));
        text.back() = kNameLetters[((at == std::string_view::npos ? 0 : at) + n + size_t(way + int(n))) % n];
    }
    Play(SpartanMenuSound::Cue::Move);
}
// HandleEvent, while a name is typed: presses are for the name. Releases go on to the menu, as with BindEvent.
bool NameEvent(const SDL_Event& event) {
    if (!name_entry.active) return false;
    if (!menu_open || page != Friends) {
        name_entry.active = false;
        return false;
    }
    std::string& text = name_entry.text;
    const auto stop = [] {
        name_entry.active = false;
        Play(SpartanMenuSound::Cue::Back);
    };
    const auto erase = [&] {
        if (!text.empty()) text.pop_back();
        Play(SpartanMenuSound::Cue::Move);
    };
    if (event.type == SDL_EVENT_KEY_DOWN) {
        const SDL_Keycode key = event.key.key;
        if (IsMenuKey(key) || (key >= SDLK_F1 && key <= SDLK_F12)) return false;
        last_input_pad = false;
        if (key == SDLK_BACKSPACE || key == SDLK_LEFT) erase();
        else if (event.key.repeat) return true;
        else if (key == SDLK_ESCAPE) stop();
        else if (key == SDLK_RETURN || key == SDLK_KP_ENTER) SendName();
        else {
            const SDL_Keycode typed = SDL_GetKeyFromScancode(event.key.scancode, event.key.mod, false);
            const char c = typed > 0 && typed < 128 ? char(typed) : 0;
            if (c && kNameLetters.find(char(std::tolower(static_cast<unsigned char>(c)))) != std::string_view::npos && text.size() < 16) {
                text += c;
                Play(SpartanMenuSound::Cue::Move);
            }
        }
        return true;
    }
    if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        if (event.gbutton.button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) return false; // opens and closes the menu
        last_input_pad = true;
        switch (KeyFromGamepad(event.gbutton.button)) {
        case ImGuiKey_GamepadDpadUp:
        case ImGuiKey_GamepadDpadDown:
            name_entry.held = KeyFromGamepad(event.gbutton.button) == ImGuiKey_GamepadDpadDown ? 1 : -1;
            name_entry.next = ImGui::GetTime() + 0.35;
            TurnLetter(name_entry.held);
            break;
        case ImGuiKey_GamepadDpadRight:
            if (text.size() < 16) text += text.empty() ? 'a' : text.back();
            Play(SpartanMenuSound::Cue::Move);
            break;
        case ImGuiKey_GamepadDpadLeft: erase(); break;
        case ImGuiKey_GamepadFaceDown: SendName(); break;
        case ImGuiKey_GamepadFaceRight: stop(); break;
        default: break;
        }
        return true;
    }
    if (event.type == SDL_EVENT_GAMEPAD_BUTTON_UP) name_entry.held = 0;
    return false;
}

void FriendsPage(Items& items) {
    static char names[64][17];
    static int kinds[64];
    static int count = 0;
    static std::string leaving; // the friend Remove was pressed for once
    static double leaving_until = 0.0;
    const double now = ImGui::GetTime();
    if (now - friends_listed > 1.0) { // it changes with the server's messages; the chosen player stays chosen
        const std::string chosen = page == Friends && row > 0 && row <= count ? names[row - 1] : "";
        friends_listed = now;
        count = friend_functions.list ? std::clamp(friend_functions.list(names, kinds, 64), 0, 64) : 0;
        for (int i = 0; i < count && !chosen.empty(); ++i)
            if (chosen == names[i]) row = i + 1;
    }
    if (name_entry.active && name_entry.held && now >= name_entry.next) {
        name_entry.next = now + 0.07;
        TurnLetter(name_entry.held);
    }
    Item add{.name = Tr("Add a friend"), .help = "Type the player's online name.",
             .note = Tr("Names have 3 to 16 letters, numbers, - or _."), .value = name_entry.text};
    if (name_entry.active) {
        add.waiting = true;
        add.action = "Send request";
        if (last_input_pad) add.help = "Up and down pick a letter, right adds one, left erases.";
        if (std::fmod(now, 1.0) < 0.5 && !last_input_pad) add.value += "|";
    } else if (friends_unsent) {
        add.note = Tr("Not connected to the online server.");
    }
    add.press = [] {
        name_entry.active = true;
        name_entry.held = 0;
        friends_unsent = false;
    };
    items.push_back(std::move(add));
    static constexpr struct {
        const char *state, *help, *action;
    } kKinds[] = {{"Offline", "Your friend. Friends come first when you invite someone to your room.", "Remove"},
                  {"Online now", "Your friend. Friends come first when you invite someone to your room.", "Remove"},
                  {"Wants to be friends", "Accept to become friends.", "Accept"},
                  {"Waiting for them", "You become friends when they add you too.", "Cancel request"},
                  {"Played together", "You met online. Add them to see when they are online.", "Add"}};
    for (int i = 0; i < count; ++i) {
        const int kind = std::clamp(kinds[i], 0, 4);
        const std::string name = names[i];
        Item item{.name = name, .help = kKinds[kind].help, .value = Tr(kKinds[kind].state), .action = kKinds[kind].action};
        const auto call = [name](int (*what)(const char*)) {
            friends_listed = -10.0;
            leaving.clear();
            if (!what || !what(name.c_str())) refused = true;
        };
        if (kind <= 1) {
            const bool armed = leaving == name && now < leaving_until;
            if (armed) item.action = "Press again to remove";
            item.press = [name, call, armed] {
                if (armed) return call(friend_functions.remove);
                leaving = name;
                leaving_until = ImGui::GetTime() + 4.0;
            };
        } else if (kind == 3) {
            item.press = [call] { call(friend_functions.remove); };
        } else {
            item.press = [call] { call(friend_functions.request); };
        }
        if (kind == 2) {
            item.reset = [call] { call(friend_functions.remove); Play(SpartanMenuSound::Cue::Confirm); };
            item.reset_action = "Decline";
        }
        items.push_back(std::move(item));
    }
}

void PictureItems(Items& items) {
    namespace G = SpartanGraphics;
    using namespace SpartanSettings;
    auto& s = Get();
    const int status = s.dlss_status;
    const bool no_dlss = status == Values::DlssUnsupported || status == Values::DlssMissingFiles;
    struct Preset { int size, aa, anisotropy; };
    const int smooth = no_dlss ? EohAaFsr3 : EohAaDlss;
    constexpr int own = EohRenderSizeNative, count = 5;
    const std::array<Preset, count> presets{{{0, EohAaFxaa, 2}, {own, EohAaFxaa, 4}, {own + 1, smooth, 16}, {own + 2, smooth, 16},
                                             {own + 3, smooth, 16}}};
    static const char* const preset_names[] = {"Low-end PC", "Fast", "Balanced", "Sharp", "Sharpest", "Custom"};
    int preset = count;
    for (int i = 0; i < count; ++i) {
        const Preset& p = presets[size_t(i)];
        if (p.size == s.eoh_render_size && p.aa == s.eoh_aa && p.anisotropy == s.anisotropy) preset = i;
    }
    const int size = std::clamp(s.eoh_render_size.load(), 0, EohRenderSizeCount - 1);
    // The help pictures start at 1080p; the smaller sizes show that one.
    const std::string picture = "size_" + std::to_string(std::max(size - own, 0));
    Item quality{.name = Tr("Preset"), .help = "Sets the three options below together.",
                 .note = Tr(preset == 0 ? "The fastest option, at 30 FPS." : "Too slow? Go down one step."), .value = Tr(preset_names[preset]),
                 .picture = picture};
    quality.pick = [presets, preset](int to) {
        const Preset& p = presets[size_t(to)];
        auto& s = Get();
        Store(s.eoh_render_size, p.size, true);
        Store(s.eoh_aa, p.aa, true);
        Store(s.anisotropy, p.anisotropy, true);
        // Low-end PC also means 30 FPS; stepping on from it puts back the rate the game runs at now.
        if (!s.eoh_60fps_forced && (to == 0 || preset == 0)) Store(s.eoh_60fps, to != 0 && s.eoh_60fps_applied == 1, true);
    };
    quality.change = [pick = quality.pick, preset](int d) { pick(preset == count ? (d > 0 ? 0 : count - 1) : (preset + d + count) % count); };
    for (int i = 0; i < count; ++i) quality.choices.emplace_back(Tr(preset_names[i]));
    quality.chosen = preset < count ? preset : -1; // -1: "Custom"
    items.push_back(std::move(quality));

    if (s.eoh_render_width_applied > 0) {
        static const char* const sizes[] = {"720p", "900p", "1080p", "1440p", "4K", "5K"};
        static_assert(std::size(sizes) == EohRenderSizeCount);
        Item item = Choose("Resolution", s.eoh_render_size, sizes, nullptr, EohRenderSizeCount,
                           "How sharp the game looks. Has the biggest effect on performance.");
        item.picture = picture;
        item.pending = !s.eoh_render_size_forced && (EohRenderSizes[size].width != s.eoh_render_width_applied ||
                                                     EohRenderSizes[size].height != s.eoh_render_height_applied);
        if (s.eoh_render_size_forced) item.note = Tr("Your shortcut chose the resolution for now.");
        items.push_back(std::move(item));
    }
    static const char* const smoothing[] = {"Off", "DLSS", "FSR 3.1", "FSR 4", "SMAA", "FXAA"};
    static const int smoothing_values[] = {EohAaOff, EohAaDlss, EohAaFsr3, EohAaFsr4, EohAaSmaa, EohAaFxaa};
    const int aa = s.eoh_aa;
    Item edges = Choose("Anti-aliasing", s.eoh_aa, smoothing, smoothing_values, EohAaCount,
                        "Smooths jagged edges. DLSS looks best on GeForce RTX cards. SMAA works well on every card.",
                        aa == EohAaDlss && status == Values::DlssUnsupported    ? "DLSS needs a GeForce RTX card."
                        : aa == EohAaDlss && status == Values::DlssMissingFiles ? "The DLSS files are missing."
                        : aa == EohAaFsr4 ? "Needs a new graphics card. Others use FSR 3.1."
                        : aa == EohAaFxaa ? "The fastest option, but a little softer."
                                          : "");
    edges.change = [change = edges.change](int d) {
        change(d);
        Get().dlss = Get().eoh_aa == EohAaDlss;
    };
    for (int i = 0; i < EohAaCount; ++i)
        if (smoothing_values[i] == aa) edges.picture = "edge_" + std::to_string(i);
    edges.pending = EohAaNeedsRestart();
    items.push_back(std::move(edges));

    static const char* const filters[] = {"Game default", "2x", "4x", "8x", "16x"};
    Item filter = Choose("Texture filtering", s.anisotropy, filters, G::Anisotropies.data(), int(G::Anisotropies.size()),
                         "Keeps floors and walls sharp in the distance.", "Costs almost nothing on most cards.");
    filter.pending = s.anisotropy != s.startup_anisotropy;
    items.push_back(std::move(filter));
    Group(items, 0, "Quality");

    size_t from = items.size();

    static const char* const blurs[] = {"Full", "Reduced", "Off"};
    static const int blur_values[] = {EohBlurFull, EohBlurReduced, EohBlurOff};
    Item blur = Choose("Motion blur", s.eoh_motion_blur, blurs, blur_values, 3, "Blurs fast movement. Full matches the PS4 version.");
    blur.picture = "blur_" + std::to_string(std::clamp(s.eoh_motion_blur.load(), 0, 2));
    blur.pending = s.eoh_motion_blur != s.startup_eoh_motion_blur;
    items.push_back(std::move(blur));
    Item depth = Toggle("Depth of field", s.depth_of_field, "Blurs the background behind the fighters, as on PS4.");
    depth.picture = s.depth_of_field ? "dof_1" : "dof_0";
    items.push_back(std::move(depth));

    // One slider for the sharpening (RCAS): 0% is off.
    const int strength = s.rcas ? s.rcas_strength.load() : 0;
    Item sharpen{.name = Tr("Sharpening"), .help = "Makes the picture crisper. 0% turns it off.",
                 .value = std::to_string(strength) + "%", .bar = float(strength) / 100.0f};
    sharpen.usual = DefaultOf(s.rcas) ? float(DefaultOf(s.rcas_strength)) / 100.0f : 0.0f;
    if (s.rcas && !s.rcas_applied && s.image_width > 0) sharpen.note = Tr("No effect at this window size.");
    const auto set_strength = [](int v) {
        auto& s = Get();
        Store(s.rcas, v > 0, true);
        if (v > 0) Store(s.rcas_strength, v, true);
    };
    sharpen.change = [set_strength, strength](int d) { set_strength(std::clamp(strength + d * 5, 0, 100)); };
    sharpen.slide = [set_strength, strength](float at) {
        if (const int v = std::clamp(int(std::lround(at * 20.0f)) * 5, 0, 100); v != strength) set_strength(v);
    };
    sharpen.reset = [] {
        auto& s = Get();
        Store(s.rcas, DefaultOf(s.rcas), true);
        Store(s.rcas_strength, DefaultOf(s.rcas_strength), true);
    };
    items.push_back(std::move(sharpen));
    Group(items, from, "Effects");

    from = items.size();

    static const char* const modes[] = {"Windowed", "Borderless", "Fullscreen"};
    static_assert(std::size(modes) == size_t(G::DisplayModeCount));
    items.push_back(Choose("Display mode", s.display_mode, modes, nullptr, G::DisplayModeCount,
                           "Borderless fills the screen and lets you switch programs quickly."));
    static const std::vector<std::string> window_sizes = [] {
        std::vector<std::string> list;
        for (const auto& name : G::ResolutionNames()) {
            const auto [w, h] = name == "native" ? std::pair{1920, 1080} : G::ResolutionSize(name);
            list.push_back(w > 0 && h > 0 ? std::to_string(w) + " x " + std::to_string(h) : std::string(name));
        }
        return list;
    }();
    static const std::vector<const char*> window_labels = [] {
        std::vector<const char*> list;
        for (const std::string& text : window_sizes) list.push_back(text.c_str());
        return list;
    }();
    Item window = Choose("Window size", s.render_resolution, window_labels.data(), nullptr, int(window_labels.size()),
                         "The size of the window when the game starts. Resolution sets how sharp the game looks.");
    window.pending = s.render_resolution != s.startup_render_resolution;
    items.push_back(std::move(window));
    items.push_back(Toggle("VSync", s.vsync, "Prevents screen tearing.", "Adds a little input delay."));
    static const char* const limits[] = {"30", "60", "100", "120", "144", "180", "240", "Unlimited"};
    static_assert(std::size(limits) == G::FpsLimits.size());
    items.push_back(Choose("Frame rate limit", s.fps_limit, limits, G::FpsLimits.data(), int(G::FpsLimits.size()),
                           "The most frames shown each second. The game itself runs at 30 or 60."));
    Group(items, from, "Display");
}

int vibration_row = -1, confirm_row = -1; // on the Controls page; the picture of the controller shows what they do
void ControlsPage(Items& items) {
    auto& s = SpartanSettings::Get();
    items.push_back(Link("Button mapping", Buttons, "Choose the key or button for each action."));
    items.push_back(Link("Mouse", MousePage, "Camera speed, and an action for up to 12 buttons of your mouse."));
    static const char* const playstation[] = {"Cross", "Circle"};
    static const char* const xbox[] = {"A", "B"};
    confirm_row = int(items.size());
    items.push_back(Choose("Confirm button", s.menu_confirm_swap, Xbox() ? xbox : playstation, nullptr, 2,
                           "The button that confirms in this menu and in save lists. The other one goes back."));
    vibration_row = int(items.size());
    items.push_back(Slide("Vibration", s.vibration, 0, 100, 10, "How strongly the controller shakes."));
    static const char* const layouts[] = {"Mouse and keyboard", "Keyboard only", "Classic"};
    static const int layout_values[] = {KEY_LAYOUT_MOUSE, KEY_LAYOUT_KEYBOARD, KEY_LAYOUT_CLASSIC};
    Item keys = Choose("Keyboard layout", s.key_layout, layouts, layout_values, 3,
                       "The first two give every skill its own key. Classic copies the controller's buttons.",
                       "Keys you changed yourself go back to their defaults.");
    const auto chosen = [](auto store) { // keys moved for one layout mean nothing in another
        return [store](auto... way) {
            const int before = SpartanSettings::Get().key_layout;
            store(way...);
            if (SpartanSettings::Get().key_layout == before) return;
            SpartanSettings::ButtonMaps maps = SpartanSettings::GetButtonMaps();
            maps.keys.clear();
            maps.mouse.clear();
            SpartanSettings::SetButtonMaps(maps);
        };
    };
    keys.change = chosen(keys.change);
    keys.reset = chosen(keys.reset);
    items.push_back(std::move(keys));
}

void SoundPage(Items& items) {
    auto& s = SpartanSettings::Get();
    items.push_back(Slide("Volume", s.master_volume, SpartanSettings::MasterVolumeMin, SpartanSettings::MasterVolumeMax, 5,
                          "The volume of the whole game. 100% is the original level."));
    static const char* const speakers[] = {"Automatic", "Stereo", "5.1", "7.1"};
    static_assert(std::size(speakers) == size_t(SpartanSettings::AudioChannelsCount));
    Item item = Choose("Speakers", s.audio_channels, speakers, nullptr, SpartanSettings::AudioChannelsCount,
                       "Automatic matches your sound device.", "Takes effect after a restart.");
    items.push_back(std::move(item));
    items.push_back(Toggle("Menu sounds", s.eoh_menu_sounds, "The sounds you hear in this menu."));
}

void ExtrasPage(Items& items) {
    auto& s = SpartanSettings::Get();
    if (trophy_ready) {
        Item trophies = Link("Trophies", Trophies, "See the trophies you have and the ones left to earn.");
        const auto have = std::ranges::count_if(trophy_rows, [](const TrophyRow& trophy) { return TrophyUnlocked(trophy.id); });
        trophies.value = std::to_string(have) + " / " + std::to_string(trophy_rows.size());
        items.push_back(std::move(trophies));
        items.push_back(Link("Trophy pop-ups", Notices, "How a trophy appears when you earn it."));
    }
    std::string dir, loaded;
    SpartanSettings::EohMods(dir, loaded);
    const auto how_many = [](auto on) { return on ? std::string(Tr("On")) + " (" + std::to_string(on) + ")" : std::string(Tr("Off")); };
    if (!dir.empty()) {
        Item mods = Link("Mods", Mods, "Turn your mods on or off.");
        mods.value = how_many(std::ranges::count(loaded, '\n') + (!loaded.empty() && loaded.back() != '\n')); // those this start loaded
        items.push_back(std::move(mods));
    }
    if (s.eoh_cheats_supported) items.push_back(Link("Cheats", Cheats, "Add gold or unlock everything."));
    Item speed = Link("Performance display", Speed, "Shows the frame rate and PC load in a corner of the screen.");
    speed.value = Tr(s.show_fps ? "On" : "Off");
    items.push_back(std::move(speed));
    items.push_back(Link("Advanced", Advanced, "Technical settings. Most players never need these."));
}

void ButtonsPage(Items& items) {
    const SpartanSettings::ButtonMaps maps = SpartanSettings::GetButtonMaps();
    const BindTable tables[2] = {ReadBindings(maps.keys, true), ReadBindings(maps.pad, false)};
    for (const BindRow& bind : kBindRows) {
        Item item{.name = Tr(bind.label),
                  .help = "Press confirm, then press the new key or button. If it is already used, the two swap places."};
        for (int c = 0; c < 2; ++c) {
            const bool pad = c == 1;
            const std::string source = BoundSource(tables[c], bind.button);
            item.cells[c] = pad && bind.stick ? Tr(bind.stick) : source.empty() ? Tr("(none)")
                            : pad ? Tr(PadLabel(source)) : source == "Return" ? "Enter" : source;
            if (BindWaiting() && bind_wait.button == bind.button && bind_wait.pad == pad) {
                item.cell_waiting = c;
                item.cells[c] = Tr(pad ? "Press a button" : "Press a key");
            }
        }
        item.change = [](int d) { column = std::clamp(column + d, 0, 1); };
        item.press = [&bind] {
            if (column == 1 && bind.stick) { // the sticks stay
                refused = true;
                return;
            }
            bind_wait.button = bind.button;
            bind_wait.pad = column == 1;
            bind_wait.until = ImGui::GetTime() + kBindWaitSeconds;
        };
        item.reset = [&bind] {
            const bool keyboard = column == 0;
            Bind(bind.button, DefaultSource(bind.button, keyboard), keyboard);
        };
        items.push_back(std::move(item));
    }
    Item all{.name = Tr("Reset all buttons"), .help = "Puts every key and button back to its default."};
    all.press = [] {
        SpartanSettings::SetButtonMaps({});
        dirty = true;
    };
    items.push_back(std::move(all));
}

#include "spartanport_eoh_mouse.inl"

// The mods folder's .cpk files; "off" is the file renamed to .cpk.off, which the loader skips. The first five
// that are on load, in name order.
void ModsPage(Items& items) {
    namespace fs = std::filesystem;
    static std::vector<std::pair<std::string, bool>> files; // name without .off, on
    static double listed_at = -10.0;
    static std::string stuck; // the mod that could not be switched
    std::string dir, loaded;
    SpartanSettings::EohMods(dir, loaded);
    std::error_code error;
    if (ImGui::GetTime() - listed_at > 1.0) {
        listed_at = ImGui::GetTime();
        files.clear();
        for (const auto& entry : fs::directory_iterator(fs::u8path(dir), error)) {
            const auto u8 = entry.path().filename().u8string();
            const std::string name(u8.begin(), u8.end());
            const auto ends = [&](const char* tail) {
                const size_t n = std::strlen(tail);
                return name.size() > n && !SDL_strcasecmp(name.c_str() + name.size() - n, tail);
            };
            if (ends(".cpk")) files.emplace_back(name, true);
            else if (ends(".cpk.off")) files.emplace_back(name.substr(0, name.size() - 4), false);
        }
        std::sort(files.begin(), files.end());
    }
    int on = 0;
    for (const auto& [name, enabled] : files) {
        const bool now = ("\n" + loaded).find("\n" + name + "\n") != std::string::npos;
        const bool will = enabled && on < 5;
        on += enabled;
        Item item{.name = name.substr(0, name.size() - 4),
                  .help = "If two mods change the same thing, the one lower in this list wins.",
                  .value = Tr(enabled ? "On" : "Off")};
        item.pending = now != will;
        if (enabled && !will) item.note = Tr("Not used: only the first five load.");
        if (name == stuck) item.note = Tr("This mod could not be changed. Look in the mods folder.");
        item.change = [name, enabled, dir](int) {
            stuck = SpartanSettings::SwitchMod(dir, name, !enabled) ? "" : name;
            listed_at = -10.0;
        };
        items.push_back(std::move(item));
    }
    Item open{.name = Tr("Open the mods folder"), .help = "Put mod files (.cpk) here. They load when the game starts."};
    if (files.empty()) open.note = Tr("No mods yet.");
    open.press = [dir] {
        std::error_code failed;
        fs::create_directories(fs::u8path(dir), failed);
        const auto u8 = fs::absolute(fs::u8path(dir), failed).generic_u8string();
        SDL_OpenURL(("file:///" + std::string(u8.begin(), u8.end())).c_str());
    };
    items.push_back(std::move(open));
}

// What helps to practice. The probe keeps every one of these off in online rooms.
void PracticePage(Items& items) {
    auto& s = SpartanSettings::Get();
    if (!s.eoh_cheats_supported) {
        items.push_back(Info("Practice", "", "Practice options do not work with this version of the game."));
        return;
    }
    constexpr const char* offline = "Off in online matches.";
    items.push_back(Toggle("Infinite health", s.eoh_health_team, "Your team never loses health.",
                           "If you turn it on during a fight, health stays at its current level."));
    items.push_back(Toggle("Full heat gauge", s.eoh_full_gauge, "Your team can use Dual and Great Heat Attacks at any time.", offline));
    items.push_back(Toggle("No skill cooldowns", s.eoh_abilities_ready, "Your team's skills are ready again right away.", offline));
    static const char* const doing[] = {"Normal", "Stand still", "Guard", "Jump"}; // EOH_DUMMY_* (src/eoh_cpu_still.h)
    items.push_back(Choose("Partner", s.eoh_partner_still, doing, nullptr, 2,
                           "What your computer partner does. Stand still keeps your partner out of the fight.", offline));
    Group(items, 0, "Your team");
    size_t from = items.size();
    items.push_back(Toggle("Infinite health", s.eoh_health_other, "The fight never ends. Good for practicing combos.", offline));
    items.push_back(Toggle("Full heat gauge", s.eoh_full_gauge_other, "Opponents can use Dual and Great Heat Attacks at any time.", offline));
    items.push_back(Choose("Behavior", s.eoh_cpu_still, doing, nullptr, int(std::size(doing)),
                           "What computer opponents do in a fight.", offline));
    Group(items, from, "Opponents");
    from = items.size();
    items.push_back(Toggle("Damage numbers", s.eoh_damage_display, "Shows the damage of your team's hits and combos.", offline));
    items.push_back(Toggle("Button display", s.eoh_button_display, "Shows the last buttons you pressed in a fight, newest on the left.", offline));
    Group(items, from, "Information");
}

void CheatsPage(Items& items) {
    auto& s = SpartanSettings::Get();
    Item gold{.name = Tr("Add 1,000,000 gold"), .help = "Gold for the Shop, up to 99,999,999.",
              .note = Tr("Stays once the game saves.")};
    if (const int now = s.eoh_gold_now; now >= 0) gold.value = std::to_string(now);
    gold.press = [] { SpartanSettings::Get().eoh_gold_presses.fetch_add(1); };
    items.push_back(std::move(gold));
    const bool armed = ImGui::GetTime() < unlock_armed_until;
    Item unlock{.name = Tr("Unlock everything"), .help = "Unlocks every character and item. Your gold stays the same.",
                .note = Tr("Cannot be undone once the game saves."), .value = armed ? Tr("Press again") : ""};
    unlock.press = [armed] {
        if (armed) SpartanSettings::Get().eoh_unlock_presses.fetch_add(1);
        unlock_armed_until = armed ? 0.0 : ImGui::GetTime() + 4.0;
    };
    items.push_back(std::move(unlock));
}

void SpeedPage(Items& items) {
    auto& s = SpartanSettings::Get();
    items.push_back(Toggle("Show on screen", s.show_fps, "Shows the lines you turn on below in a corner of the screen."));
    static const char* const names[] = {"Frame rate", "Frame time", "Anti-aliasing", "Graphics card", "Processor", "Memory",
                                        "Video memory"};
    for (unsigned i = 0; i < std::size(names); ++i) {
        const unsigned bit = 1u << i;
        Item item{.name = Tr(names[i]), .help = "One line of the performance display.", .value = Tr(s.overlay_items & bit ? "On" : "Off")};
        item.change = [bit](int) {
            auto& s = SpartanSettings::Get();
            Store(s.overlay_items, s.overlay_items.load() ^ bit, true);
        };
        item.reset = [bit] {
            auto& s = SpartanSettings::Get();
            Store(s.overlay_items, (s.overlay_items.load() & ~bit) | (DefaultOf(s.overlay_items) & bit), true);
        };
        items.push_back(std::move(item));
    }
    Group(items, 1, "What to show");
    const size_t from = items.size();
    static const char* const corners[] = {"Top left", "Top right", "Bottom left", "Bottom right"};
    items.push_back(Choose("Corner", s.overlay_corner, corners, nullptr, 4, "Where the display appears."));
    static const char* const layouts[] = {"One line", "One item per line"};
    items.push_back(Choose("Layout", s.overlay_layout, layouts, nullptr, 2, "Side by side or stacked."));
    items.push_back(Slide("Text size", s.overlay_scale, 50, 300, 10, "The size of its text."));
    items.push_back(Slide("Background", s.overlay_opacity, 0, 100, 10, "How dark the box behind it is. 0% turns it off."));
    Group(items, from, "Appearance");
    const std::string now = OverlayText();
    for (Item& item : items) item.note = now; // what it shows with these choices
}

void AdvancedPage(Items& items) {
    namespace G = SpartanGraphics;
    auto& s = SpartanSettings::Get();
    static const char* const queued[] = {"1", "2", "Unlimited"};
    static_assert(std::size(queued) == G::FramesQueued.size());
    items.push_back(Choose("Frames queued", s.frames_queued, queued, G::FramesQueued.data(), int(G::FramesQueued.size()),
                           "Higher is smoother, but adds input delay."));
    items.push_back(Toggle("Compile shaders in background", s.async_shaders,
                           "Reduces stutter. A new effect may appear a moment late."));
    Item stale = Toggle("Faster lighting", s.stale_readback, "Much faster. Turn it off if lighting or objects look wrong.");
    stale.pending = s.stale_readback != s.startup_stale_readback;
    items.push_back(std::move(stale));
    Item deferred = Toggle("Faster textures", s.deferred_readback, "Faster. Turn it off if textures or shadows look wrong.");
    deferred.pending = s.deferred_readback != s.startup_deferred_readback;
    items.push_back(std::move(deferred));
    Group(items, 0, "Performance");
    const size_t from = items.size();
    const auto size = [](int w, int h) { return std::to_string(w) + " x " + std::to_string(h); };
    if (s.eoh_render_width_applied > 0)
        items.push_back(Info("Current resolution", size(s.eoh_render_width_applied, s.eoh_render_height_applied), "The resolution the game is using now."));
    items.push_back(Info("Window", size(s.window_width, s.window_height), "The current size of the game's window."));
    const int running = std::clamp(s.eoh_aa_running.load(), 0, int(SpartanSettings::EohAaCount) - 1);
    items.push_back(Info("Current anti-aliasing", Tr(SpartanSettings::EohAaLabels[running]), "The anti-aliasing the game is using now."));
    const u32 total = background_total;
    items.push_back(Info("Shader cache", total ? std::to_string(u64(background_done) * 100 / total) + "%" : Tr("Ready"),
                         "Shaders saved from earlier sessions."));
    const auto& elf = Common::ElfInfo::Instance();
    items.push_back(Info("Game version", std::string(elf.GameSerial()) + (elf.AppVer().empty() ? "" : " v") + std::string(elf.AppVer()),
                         "The version of your copy of the game."));
    Group(items, from, "Information");
}

std::string EarnedText(float percent) {
    char number[16];
    std::snprintf(number, sizeof(number), "%.1f", percent);
    std::string text = trophy_labels.rarity;
    const size_t at = text.find("{}");
    return at == std::string::npos ? text : text.replace(at, 2, number);
}
const char* GradeName(SpartanToast::Grade grade) {
    static constexpr const char* names[] = {"All grades", "Bronze", "Silver", "Gold", "Platinum"};
    return Tr(names[int(grade)]);
}

void TrophiesPage(Items& items) {
    std::vector<const TrophyRow*> shown;
    for (const TrophyRow& trophy : trophy_rows) {
        const bool got = TrophyUnlocked(trophy.id);
        if ((trophy_filter == 0 || got == (trophy_filter == 1)) && (trophy_grade == 0 || int(trophy.grade) == trophy_grade))
            shown.push_back(&trophy);
    }
    std::stable_sort(shown.begin(), shown.end(), [](const TrophyRow* a, const TrophyRow* b) {
        return SpartanTrophyRarity::Before(a->earned, b->earned, trophy_order);
    });
    const auto filter = [](int d) {
        trophy_filter = (trophy_filter + d + 3) % 3;
        row = 0;
        bar_y = -1.0f;
        scroll = 0.0f;
    };
    for (const TrophyRow* trophy : shown) {
        const bool got = TrophyUnlocked(trophy->id);
        Item item{.name = trophy->name, .note = got ? trophy_labels.only_unlocked : trophy_labels.only_locked, .text = trophy->detail,
                  .trophy = trophy};
        if (trophy->earned >= 0.0f) {
            const std::string* const tiers[] = {&trophy_labels.common, &trophy_labels.rare, &trophy_labels.very_rare,
                                                &trophy_labels.ultra_rare};
            item.note += "\n" + *tiers[SpartanTrophyRarity::Tier(trophy->earned)] + ", " + EarnedText(trophy->earned);
        }
        item.change = filter;
        items.push_back(std::move(item));
    }
    if (items.empty()) {
        Item none{.name = Tr("No trophies here"), .help = "Left and right show the others."};
        none.change = filter;
        items.push_back(std::move(none));
    }
}

int notice_grade = 1; // the one "Show a notice" shows

void NoticesPage(Items& items) {
    using SpartanToast::Options, SpartanToast::Theme;
    const Options o = SpartanToast::GetOptions();
    const auto set = [](auto&& edit) { // edit(options, step)
        return [edit](int d) {
            Options now = SpartanToast::GetOptions();
            edit(now, d);
            SpartanToast::SetOptions(now);
        };
    };
    const auto on = [](bool value) { return Tr(value ? "On" : "Off"); };
    Item theme{.name = Tr("Style"), .help = "The look of the pop-up.", .value = Tr(SpartanToast::ThemeLabel(o.theme))};
    theme.change = set([](Options& now, int d) { now.theme = Theme((int(now.theme) + d + int(Theme::Count)) % int(Theme::Count)); });
    for (int i = 0; i < int(Theme::Count); ++i) theme.choices.emplace_back(Tr(SpartanToast::ThemeLabel(Theme(i))));
    theme.chosen = int(o.theme);
    items.push_back(std::move(theme));
    Item time{.name = Tr("Time on screen"), .help = "How long the pop-up stays on screen.", .value = Tr("Automatic")};
    if (o.hold_seconds >= 0.05f) {
        char text[16];
        std::snprintf(text, sizeof(text), "%.1f s", o.hold_seconds);
        time.value = text;
    }
    time.change = set([](Options& now, int d) { now.hold_seconds = std::clamp(std::round(now.hold_seconds * 2.0f + float(d)) * 0.5f, 0.0f, 20.0f); });
    items.push_back(std::move(time));
    Item sound{.name = Tr("Sound"), .help = "Plays a sound when you earn a trophy.", .value = on(!o.muted)};
    sound.change = set([](Options& now, int) { now.muted = !now.muted; });
    items.push_back(std::move(sound));
    if (!o.muted) {
        Item volume{.name = Tr("Sound volume"), .help = "How loud the trophy sound is.", .value = std::to_string(o.volume) + "%",
                    .bar = float(o.volume) / 100.0f};
        volume.change = set([](Options& now, int d) { now.volume = std::clamp(now.volume + d * 5, 0, 100); });
        volume.slide = [](float at) {
            Options now = SpartanToast::GetOptions();
            const int v = std::clamp(int(std::lround(at * 20.0f)) * 5, 0, 100);
            if (v == now.volume) return;
            now.volume = v;
            SpartanToast::SetOptions(now);
        };
        items.push_back(std::move(volume));
    }
    if (o.theme == Theme::CardCinematic) {
        Item light{.name = Tr("Platinum light"), .help = "How bright the light on the platinum pop-up is.",
                   .value = std::to_string(o.cinematic_intensity) + "%", .bar = float(o.cinematic_intensity) / 100.0f};
        light.change = set([](Options& now, int d) { now.cinematic_intensity = std::clamp(now.cinematic_intensity + d * 5, 0, 100); });
        items.push_back(std::move(light));
    }
    if (o.theme != Theme::Original) {
        Item moving{.name = Tr("Animate the platinum"), .help = "When off, it shows a still picture like the other trophies.",
                    .value = on(o.platinum_animation)};
        moving.change = set([](Options& now, int) { now.platinum_animation = !now.platinum_animation; });
        items.push_back(std::move(moving));
        Item grade{.name = Tr("Show the grade"), .help = "Shows bronze, silver, gold or platinum on the pop-up.", .value = on(o.grade_label)};
        grade.change = set([](Options& now, int) { now.grade_label = !now.grade_label; });
        items.push_back(std::move(grade));
    }
    Item show{.name = Tr("Preview"), .help = "Shows an example. Nothing is earned or saved.",
              .value = GradeName(SpartanToast::Grade(notice_grade)), .action = "Show"};
    show.change = [](int d) { notice_grade = (notice_grade - 1 + d + 4) % 4 + 1; };
    show.press = [] { PreviewNotice(SpartanToast::Grade(notice_grade)); };
    items.push_back(std::move(show));
    Item own{.name = Tr("Reload custom sounds"), .help = "Your own sounds, pictures and texts go in the folder user/custom_trophy.",
             .note = std::string(Tr("Sounds:")) + " " + SpartanToast::SoundSummary() + "\n" + Tr("Pictures:") + " " + SpartanToast::PictureSummary()};
    own.press = [] { SpartanToast::ReloadSounds(); };
    items.push_back(std::move(own));
}

// ---- drawing: stage units, scaled to the window ----
ImDrawList* dl = nullptr;
ImFont* face = nullptr;
float u = 1.0f, ox = 0.0f, oy = 0.0f, fade = 1.0f; // pixels per unit, the stage's corner, the slide-in's opacity
float cap = 0.8f, grow = 1.0f;                      // capital height over font size; the overlay's own font runs small

ImU32 Rgb(unsigned hex, float a = 1.0f) {
    return IM_COL32(hex >> 16 & 255, hex >> 8 & 255, hex & 255, int(std::clamp(a * fade, 0.0f, 1.0f) * 255.0f + 0.5f));
}
ImVec2 At(float x, float y) { return ImVec2(ox + x * u, oy + y * u); }
void Box(float x, float y, float w, float h, ImU32 color, float round = 0.0f) {
    dl->AddRectFilled(At(x, y), At(x + w, y + h), color, round * u);
}
void Shape(std::initializer_list<ImVec2> points, ImU32 fill, ImU32 line = 0, float thick = 0.0f) {
    ImVec2 p[16];
    int n = 0;
    for (const ImVec2& point : points) p[n++] = At(point.x, point.y);
    dl->AddConcavePolyFilled(p, n, fill);
    if (thick > 0.0f) dl->AddPolyline(p, n, line, thick * u, ImDrawFlags_Closed);
}
void Star(float x, float y, ImU32 color) { // 30 wide, its top point at x, y
    static constexpr ImVec2 kStar[] = {{0, 0}, {4, 10}, {15, 11}, {7, 18}, {10, 29}, {0, 23}, {-10, 29}, {-7, 18}, {-15, 11}, {-4, 10}};
    ImVec2 p[std::size(kStar)];
    for (size_t i = 0; i < std::size(kStar); ++i) p[i] = At(x + kStar[i].x, y + kStar[i].y);
    dl->AddConcavePolyFilled(p, int(std::size(p)), color);
}
float Measure(const char* text, float size) { return face->CalcTextSizeA(size * u, FLT_MAX, 0.0f, text).x / u; }
float Width(const char* text, float size) { return Measure(text, size * grow); }
// One line, capitals centred on `y`. align: 0 left of x, 0.5 centred on it, 1 right. Too wide: smaller, then cut.
void Text(const char* text, float x, float y, float size, ImU32 color, float align = 0.0f, float most = 0.0f, bool shadow = false) {
    if (!*text) return;
    size *= grow;
    std::string cut;
    float w = Measure(text, size);
    if (most > 0.0f && w > most) {
        const float least = size * 0.68f;
        size = std::max(size * most / w, least);
        w = Measure(text, size);
        for (; w > most + 1.0f && size > least; w = Measure(text, size)) size = std::max(size * 0.98f, least); // letters come in whole pixels
        if (w > most + 1.0f) {
            const char* end = nullptr;
            face->CalcTextSizeA(size * u, std::max(most - Measure("...", size), 1.0f) * u, 0.0f, text, nullptr, &end);
            cut.assign(text, end ? end : text);
            cut += "...";
#ifdef SPARTAN_OVERLAY_PREVIEW
            std::printf("Cut: %s\n", text);
#endif
            text = cut.c_str();
            w = Measure(text, size);
        }
    }
    const float ascent = face->GetFontBaked(size * u)->Ascent;
    ImVec2 at = At(x - w * align, y + size * cap * 0.5f);
    at = ImVec2(std::round(at.x), std::round(at.y) - ascent);
    if (shadow) dl->AddText(face, size * u, ImVec2(at.x, at.y + std::max(1.0f, 2.0f * u)), Rgb(0x000000, 0.6f), text);
    dl->AddText(face, size * u, at, color, text);
}
// Wrapped lines from `y` down; returns the height used.
float Paragraph(const char* text, float x, float y, float width, float size, ImU32 color, bool draw = true) {
    const char* const end = text + std::strlen(text);
    const float line = size * 1.34f;
    float used = 0.0f;
    while (text < end) {
        const char* stop = static_cast<const char*>(std::memchr(text, '\n', size_t(end - text)));
        const char* wrap = face->CalcWordWrapPosition(size * grow * u, text, stop ? stop : end, width * u);
        if (wrap == text && wrap != stop) ++wrap; // a letter wider than the box
        if (draw && wrap > text) Text(std::string(text, wrap).c_str(), x, y + used + line * 0.5f, size, color);
        used += line;
        text = wrap;
        if (text == stop) ++text;
        else while (text < end && *text == ' ') ++text;
    }
    return used;
}
// In pieces of at most 256 pixels: SDL's software renderer (the preview) loses half of a very wide one.
void Image(const Picture& picture, ImVec2 from, ImVec2 to) {
    const int pieces = int(std::ceil(picture.w / 256.0f));
    for (int i = 0; i < pieces; ++i) {
        const float a = float(i) / float(pieces), b = float(i + 1) / float(pieces);
        dl->AddImage(picture.texture->GetTexRef(), ImVec2(std::lerp(from.x, to.x, a), from.y), ImVec2(std::lerp(from.x, to.x, b), to.y),
                     ImVec2(a, 0), ImVec2(b, 1), Rgb(0xffffff));
    }
}

void Backdrop(ImVec2 from, ImVec2 to) {
    dl->AddRectFilledMultiColor(from, to, Rgb(0x872471), Rgb(0x872471), Rgb(0x3a1753), Rgb(0x3a1753));
    const float w = 170.0f * u, h = 216.0f * u;
    for (float y = from.y; y < to.y; y += h)
        for (float x = from.x; x < to.x; x += w)
            dl->AddQuadFilled(ImVec2(x + w * 0.5f, y), ImVec2(x + w, y + h * 0.5f), ImVec2(x + w * 0.5f, y + h),
                              ImVec2(x, y + h * 0.5f), Rgb(0x2a0634, 0.34f));
    // The ribbons sit in the window's corners, also when it is wider or taller than the stage. Pictures are
    // twice the stage's size.
    const float half = 0.5f * u, away = (1.0f - Ease(opened)) * 260.0f * u;
    if (const Picture* top = GetPicture("ribbon_top"))
        Image(*top, ImVec2(from.x + top->x * half, from.y + top->y * half - away),
              ImVec2(from.x + (top->x + top->w) * half, from.y + (top->y + top->h) * half - away));
    if (const Picture* low = GetPicture("ribbon_low"))
        Image(*low, ImVec2(to.x - low->w * half, to.y - low->h * half + away), ImVec2(to.x, to.y + away));
}

void Heading() {
    const char* name = kPageNames[page];
    const char* word = Tr(name);
    const float big = 0.84f + 0.16f * Ease(std::min(shifted, opened)); // it grows into place
    if (!std::strcmp(word, name)) {
        const auto place = [big](float px, float py) { return At(150.0f + (px - 150.0f) * big, 170.0f + (py - 170.0f) * big); };
        if (const Picture* p = GetPicture(std::string("head_") + name))
            Image(*p, place(110.0f + p->x * 0.5f, p->y * 0.5f), place(110.0f + (p->x + p->w) * 0.5f, (p->y + p->h) * 0.5f));
        return;
    }
    // Another language: the word in the menu's letters, green to blue on white and black edges.
    const float size = 118.0f * big, x = 150.0f, y = 116.0f, most = 900.0f;
    for (int ring = 0; ring < 2; ++ring)
        for (int k = 0; k < 24; ++k) {
            const float a = float(k) * IM_PI / 12.0f, r = ring ? 6.0f : 11.0f;
            Text(word, x + r * std::cos(a), y + r * std::sin(a), size, Rgb(ring ? 0xffffff : 0x0b0716), 0.0f, most);
        }
    const int from = dl->VtxBuffer.Size;
    Text(word, x, y, size, Rgb(0xffffff), 0.0f, most);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, from, dl->VtxBuffer.Size, At(0, 68), At(0, 166), Rgb(0x7ae52a), Rgb(0x1d6be0));
}

// A rounded frame: red, gold, pale and teal lines around a near-black body, and a soft shadow.
void Frame(float x, float y, float w, float h) {
    for (int i = 6; i > 0; --i) {
        const float g = 10.0f + float(i) * 4.0f;
        Box(x - g, y - g + 14.0f, w + g * 2, h + g * 2, Rgb(0x000000, 0.07f), 26.0f + g);
    }
    constexpr std::pair<float, unsigned> rings[] = {{12.0f, 0x1b464d}, {7.0f, 0xf3e9a1}, {4.0f, 0xb98e28}, {0.0f, 0x5e1500}, {-4.0f, 0x232121}};
    for (const auto& [out, color] : rings) Box(x - out, y - out, w + out * 2, h + out * 2, Rgb(color), 26.0f + out);
}
void Paper(float x, float y, float w, float h) {
    Box(x, y, w, h, Rgb(0x4c5552));
    Box(x + 7, y + 7, w - 14, h - 14, Rgb(0xd7d5c8));
    dl->PushClipRect(At(x + 7, y + 7), At(x + w - 7, y + h - 7), true);
    for (float sy = 0; sy < h; sy += 90)
        for (float sx = 0; sx < w; sx += 96) {
            Star(x + 7 + sx + 24, y + 7 + sy + 8, Rgb(0xcdcbbd));
            Star(x + 7 + sx + 72, y + 7 + sy + 53, Rgb(0xcdcbbd));
        }
    dl->PopClipRect();
}

// ---- button prompts ----
enum Prompt { Confirm, Back, Reset, Restart, Order, Grade };
constexpr const char* kPromptKeys[] = {"Enter", "Esc", "R", "F5", "Tab", "G"};
// The default button whose job a prompt names, and the short name of the button that has it now.
int PromptJob(Prompt prompt) {
    const bool swapped = SpartanSettings::Get().menu_confirm_swap != 0;
    return prompt == Reset || prompt == Order ? SDL_GAMEPAD_BUTTON_NORTH : prompt == Restart || prompt == Grade ? SDL_GAMEPAD_BUTTON_WEST
           : (prompt == Back) != swapped ? SDL_GAMEPAD_BUTTON_EAST : SDL_GAMEPAD_BUTTON_SOUTH;
}
std::string SourceLabel(int source) {
    if (source == kLeftTrigger || source == kRightTrigger) return Xbox() ? (source == kLeftTrigger ? "LT" : "RT") : source == kLeftTrigger ? "L2" : "R2";
    switch (source) {
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return Xbox() ? "LB" : "L1";
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return Xbox() ? "RB" : "R1";
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return Xbox() ? "LS" : "L3";
    default: break;
    }
    const char* const name = SDL_GetGamepadStringForButton(SDL_GamepadButton(source));
    return name ? Tr(PadLabel(name)) : "?";
}
float PromptWidth(Prompt prompt) {
    if (last_input_pad) {
        const int source = MenuSource(PromptJob(prompt));
        return source <= SDL_GAMEPAD_BUTTON_NORTH ? 40.0f : std::max(40.0f, Width(SourceLabel(source).c_str(), 22.0f) + 20.0f);
    }
    return std::max(40.0f, Width(kPromptKeys[prompt], 22.0f) + 20.0f);
}
// A controller button at x, centred on y: 0 cross, 1 circle, 2 square, 3 triangle. `bare`: only what is on it.
void FaceIcon(int button, float x, float y, bool bare = false) {
    const ImVec2 c = At(x + 20, y);
    if (!bare) dl->AddCircleFilled(c, 21.0f * u, Rgb(0x29262c));
    if (Xbox()) {
        static constexpr const char* names[] = {"A", "B", "X", "Y"};
        static constexpr unsigned colors[] = {0x8fe36a, 0xff7c74, 0x7fb0ff, 0xffd95e};
        Text(names[button], x + 20, y, 26.0f, Rgb(colors[button]), 0.5f);
        return;
    }
    const float t = 3.0f * u;
    if (button == 0) {
        const float k = 7.0f * u;
        dl->AddLine(ImVec2(c.x - k, c.y - k), ImVec2(c.x + k, c.y + k), Rgb(0x8fb4ff), t);
        dl->AddLine(ImVec2(c.x + k, c.y - k), ImVec2(c.x - k, c.y + k), Rgb(0x8fb4ff), t);
    } else if (button == 1) {
        dl->AddCircle(c, 8.5f * u, Rgb(0xff7c74), 0, t);
    } else if (button == 2) {
        const float k = 7.5f * u;
        const ImVec2 p[] = {{c.x - k, c.y - k}, {c.x + k, c.y - k}, {c.x + k, c.y + k}, {c.x - k, c.y + k}};
        dl->AddPolyline(p, 4, Rgb(0xf49ad0), t, ImDrawFlags_Closed);
    } else {
        const ImVec2 p[] = {{c.x, c.y - 9.5f * u}, {c.x + 9.0f * u, c.y + 6.5f * u}, {c.x - 9.0f * u, c.y + 6.5f * u}};
        dl->AddPolyline(p, 3, Rgb(0x5fe0b4), t, ImDrawFlags_Closed);
    }
}
// The prompt's button or key at x, centred on y.
void PromptIcon(Prompt prompt, float x, float y) {
    if (!last_input_pad) {
        const float w = PromptWidth(prompt);
        Box(x, y - 19, w, 38, Rgb(0x29262c), 7.0f);
        Text(kPromptKeys[prompt], x + w * 0.5f, y, 22.0f, Rgb(0xffffff), 0.5f);
        return;
    }
    const int source = MenuSource(PromptJob(prompt));
    if (source <= SDL_GAMEPAD_BUTTON_NORTH) { // SDL's order is FaceIcon's: south, east, west, north
        FaceIcon(source, x, y);
        return;
    }
    const float w = PromptWidth(prompt);
    Box(x, y - 19, w, 38, Rgb(0x29262c), 14.0f);
    Text(SourceLabel(source).c_str(), x + w * 0.5f, y, 22.0f, Rgb(0xffffff), 0.5f);
}

bool Pressed(std::initializer_list<ImGuiKey> keys, bool repeat) {
    return std::any_of(keys.begin(), keys.end(), [&](ImGuiKey key) { return ImGui::IsKeyPressed(key, repeat); });
}
bool Released(std::initializer_list<ImGuiKey> keys) {
    return std::any_of(keys.begin(), keys.end(), [](ImGuiKey key) { return ImGui::IsKeyReleased(key); });
}

int RestartsWaiting() {
    const auto& s = SpartanSettings::Get();
    return EohRestartChanges() + EohAaNeedsRestart() + (s.render_resolution != s.startup_render_resolution) +
           (s.anisotropy != s.startup_anisotropy) + (s.deferred_readback != s.startup_deferred_readback) +
           (s.stale_readback != s.startup_stale_readback);
}

// The list inside the main frame's paper; the value of a row, its slider bar, the Buttons page's two boxes.
constexpr float kListX = 153.0f, kListW = 1030.0f, kRow = 54.0f, kGroup = 36.0f, kRight = kListX + kListW - 18.0f;
constexpr float kValueW = 430.0f, kValueX = kRight - kValueW, kBarX = kValueX + 50.0f, kBarW = kValueW - 204.0f;
constexpr float kCellsW = 580.0f, kCellsX = kRight - kCellsW, kCellStep = 295.0f, kCellW = 285.0f;
bool Headed() { return page == Buttons || page == Trophies; }
float ListTop() { return Headed() ? 399.0f : 355.0f; } // below the columns' names
float ListHeight() { return Headed() ? 9.0f * kRow : 10.0f * kRow; } // whole rows
// Where row `at` starts below the list's top, its group's heading above it; for `at` = the number of rows, where they end.
float RowTop(const Items& items, int at) {
    float y = 0.0f;
    for (int i = 0; i < int(items.size()) && i <= at; ++i) y += (items[size_t(i)].group.empty() ? 0.0f : kGroup) + (i < at ? kRow : 0.0f);
    return y;
}

ImU32 Tint(const ImVec4& c, float a = 1.0f) { return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, c.w * a * fade)); }

void DrawTrophy(const Item& item, float y, bool on) {
    const TrophyRow& trophy = *item.trophy;
    const bool got = TrophyUnlocked(trophy.id);
    const float mid = y + kRow * 0.5f, x = kListX + 26.0f;
    const ImVec4 grade = Ink::Grade(trophy.grade);
    Box(x - 3, mid - 26, 52, 52, Tint(grade, got ? 1.0f : 0.45f), 4.0f);
    Box(x, mid - 23, 46, 46, Rgb(0x232121), 2.0f);
    if (trophy.tex) dl->AddImage(trophy.Sized(46 * u)->GetTexRef(), At(x, mid - 23), At(x + 46, mid + 23), ImVec2(0, 0), ImVec2(1, 1), Rgb(0xffffff, got ? 1.0f : 0.35f));
    const char* state = (got ? trophy_labels.only_unlocked : trophy_labels.only_locked).c_str();
    const float state_w = std::min(Width(state, 25.0f), 230.0f), left = x + 66.0f, right = kRight - 14.0f;
    Text(item.name.c_str(), left, mid, 30.0f, on ? Rgb(0xffffff) : Rgb(0x111111, got ? 1.0f : 0.68f), 0.0f, right - state_w - 26.0f - left, on);
    Text(state, right, mid, 25.0f, on ? Rgb(got ? 0xb8ff7a : 0xffffff, got ? 1.0f : 0.7f) : got ? Rgb(0x2a6600) : Rgb(0x111111, 0.68f), 1.0f, 230.0f, on);
}

void DrawItem(const Item& item, float y, bool on) {
    if (item.trophy) return DrawTrophy(item, y, on);
    const float mid = y + kRow * 0.5f;
    const ImU32 ink = on ? Rgb(0xffffff) : Rgb(0x111111);
    const bool cells = !item.cells[0].empty();
    const float end = cells ? kCellsX : item.value.empty() && item.bar < 0.0f ? kRight - 62.0f : kValueX;
    const char* chip = Tr("needs restart");
    const float chip_w = item.pending ? Width(chip, 21.0f) + 24.0f : 0.0f;
    const float name_w = end - kListX - 34.0f - (item.pending ? chip_w + 14.0f : 0.0f);
    Text(item.name.c_str(), kListX + 24.0f, mid, 32.0f, ink, 0.0f, name_w, on);
    if (item.pending) {
        const float x = kListX + 24.0f + std::min(Width(item.name.c_str(), 32.0f), name_w) + 14.0f;
        Box(x, mid - 15, chip_w, 30, Rgb(0x5e1500), 4.0f);
        Text(chip, x + 12, mid, 21.0f, Rgb(0xffffff));
    }
    if (cells) {
        for (int c = 0; c < 2; ++c) {
            const float x = kCellsX + float(c) * kCellStep;
            const bool chosen = on && column == c, waiting = item.cell_waiting == c;
            Box(x, y + 7, kCellW, kRow - 14, waiting ? Rgb(0x3f8606) : chosen ? Rgb(0xfff588) : Rgb(0x000000, on ? 0.3f : 0.1f), 6.0f);
            Text(item.cells[c].c_str(), x + kCellW * 0.5f, mid, 27.0f, waiting ? Rgb(0xffffff) : chosen ? Rgb(0x111111) : ink, 0.5f, kCellW - 20.0f);
        }
        return;
    }
    if (item.waiting) {
        Box(kValueX, y + 7, kValueW, kRow - 14, Rgb(0x58b80a), 6.0f);
        Text(item.value.c_str(), kValueX + kValueW * 0.5f, mid, 32.0f, Rgb(0xffffff), 0.5f, kValueW - 30.0f, true);
        return;
    }
    const float push = on ? 1.0f - Ease(nudged) : 0.0f; // the arrow that was pressed jumps, the new value follows
    if (on && item.change) {
        const float l = kValueX - (nudge_way < 0 ? 10.0f * push : 0.0f), r = kRight + (nudge_way > 0 ? 10.0f * push : 0.0f);
        Shape({{l + 14, mid}, {l + 32, mid - 12}, {l + 32, mid + 12}}, Rgb(0xffffff));
        Shape({{r - 14, mid}, {r - 32, mid + 12}, {r - 32, mid - 12}}, Rgb(0xffffff));
    } else if (item.press && (on || item.opens)) {
        Shape({{kRight - 14, mid}, {kRight - 32, mid + 12}, {kRight - 32, mid - 12}}, on ? Rgb(0xffffff) : Rgb(0x111111, 0.45f));
    }
    if (item.bar >= 0.0f) {
        Box(kBarX - 2, mid - 9, kBarW + 4, 18, ink);
        Box(kBarX, mid - 7, kBarW, 14, on ? Rgb(0x2a1858) : Rgb(0x8f8e86));
        Box(kBarX, mid - 7, kBarW * std::clamp(item.bar, 0.0f, 1.0f), 14, Rgb(0x74dd12));
        if (item.usual > 0.0f && item.usual < 1.0f) Box(kBarX + kBarW * item.usual - 1.5f, mid - 15, 3, 30, ink); // its default
        Text(item.value.c_str(), kRight - 97, mid, 32.0f, ink, 0.5f, 86.0f, on);
    } else {
        const float whole = fade;
        fade *= 1.0f - 0.7f * push;
        Text(item.value.c_str(), kValueX + kValueW * 0.5f - float(nudge_way) * 22.0f * push, mid, 32.0f,
             on ? Rgb(0xffffff) : ink, 0.5f, kValueW - 92.0f, on);
        fade = whole;
    }
}

// Every value the chosen option has, in lines from `y` down, the one in use filled in. A click goes straight to it.
struct Chip {
    int choice;
    float x, y, w;
};
std::vector<Chip> chips; // as last drawn, for the mouse
float chip_h = 40.0f, chip_text = 25.0f;

float PlaceChoices(const Item& item, float x, float y, float width, bool small) {
    chips.clear();
    chip_h = small ? 34.0f : 40.0f;
    chip_text = small ? 21.0f : 25.0f;
    float at = x;
    for (int i = 0; i < int(item.choices.size()); ++i) {
        const float w = std::min(Width(item.choices[size_t(i)].c_str(), chip_text) + (small ? 13.0f : 28.0f), width);
        if (at > x && at + w > x + width) at = x, y += chip_h + (small ? 6.0f : 8.0f);
        chips.push_back({i, at, y, w});
        at += w + (small ? 6.0f : 8.0f);
    }
    return chips.empty() ? 0.0f : y + chip_h; // its lower end
}
void DrawChoices(const Item& item) {
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    for (const Chip& c : chips) {
        const bool now = c.choice == item.chosen;
        const ImVec2 from = At(c.x, c.y), to = At(c.x + c.w, c.y + chip_h);
        const bool over = !last_input_pad && mouse.x >= from.x && mouse.x < to.x && mouse.y >= from.y && mouse.y < to.y;
        Box(c.x, c.y, c.w, chip_h, now ? Rgb(0x3c237a) : over ? Rgb(0xfff588) : Rgb(0x000000, 0.1f), 6.0f);
        Text(item.choices[size_t(c.choice)].c_str(), c.x + c.w * 0.5f, c.y + chip_h * 0.5f, chip_text, now ? Rgb(0xffffff) : Rgb(0x111111), 0.5f, c.w - 8.0f);
    }
}

// ---- what fills the room short pages leave ----
// How the game runs and how far the trophies are, below the chosen option's text when there is room for it.
void Status(float from, float to) {
    constexpr float x = 1323.0f, w = 434.0f, line = 40.0f, size = 26.0f;
    std::pair<const char*, std::string> lines[3];
    int n = 0;
    const auto& s = SpartanSettings::Get();
    if (frame_ms_avg > 0.0f) lines[n++] = {"Frame rate", std::to_string(int(std::lround(1000.0f / frame_ms_avg))) + Tr(" FPS")};
    if (const int width = s.eoh_render_width_applied, height = s.eoh_render_height_applied; width > 0)
        lines[n++] = {"Resolution", std::to_string(width) + " x " + std::to_string(height)};
    int have = 0;
    const int total = trophy_ready ? int(trophy_rows.size()) : 0;
    if (total) {
        for (const TrophyRow& trophy : trophy_rows) have += TrophyUnlocked(trophy.id) ? 1 : 0;
        lines[n++] = {"Trophies", std::to_string(have) + " / " + std::to_string(total)};
    }
    const float h = float(n) * line + (total ? 22.0f : 0.0f) + 16.0f;
    if (!n || to - from < h) return;
    float y = to - h;
    Box(x, y, w, 2, Rgb(0x4c5552, 0.4f));
    y += 16.0f + line * 0.5f;
    for (int i = 0; i < n; ++i, y += line) {
        const float value = Width(lines[i].second.c_str(), size);
        Text(Tr(lines[i].first), x, y, size, Rgb(0x4a4340), 0.0f, w - value - 24.0f);
        Text(lines[i].second.c_str(), x + w, y, size, Rgb(0x3c237a), 1.0f);
    }
    if (total) {
        y -= line * 0.5f - 3.0f;
        Box(x, y, w, 16, Rgb(0x0b0716), 8.0f);
        if (have) Box(x + 3, y + 3, std::max(10.0f, (w - 6) * float(have) / float(total)), 10, Rgb(0x74dd12), 5.0f);
    }
}

// The chosen option: its name, an example, what it does, its choices, and what it costs.
void Side(const Item& item) {
    constexpr float x = 1294.0f, y = 258.0f, w = 492.0f;
    Frame(1272, 236, 536, 706);
    Box(x, y, w, 64, Rgb(0x3c7ab2));
    Box(x, y, w, 3, Rgb(0xb98e28));
    Box(x, y + 61, w, 3, Rgb(0xb98e28));
    Paper(x, 336, w, 584);
    const float whole = fade, pick = Ease(picked), size = 0.94f + 0.06f * pick;
    fade *= 0.3f + 0.7f * pick;
    // A trophy's name can be a whole sentence: it goes in lines below its picture, and its grade up here.
    const bool graded = item.trophy && item.trophy->grade != SpartanToast::Grade::Unknown;
    if (graded) {
        SmallCup(dl, At(x + 38, y + 32), 32.0f * u, Rgb(0x111111));
        SmallCup(dl, At(x + 38, y + 32), 27.0f * u, Tint(Ink::Grade(item.trophy->grade)));
    }
    Text(graded ? GradeName(item.trophy->grade) : item.trophy ? trophy_labels.heading.c_str() : item.name.c_str(),
         x + (graded ? 66 : 22), y + 32, 30.0f, Rgb(0xffffff), 0.0f, w - (graded ? 88 : 44), true);
    float at = 363.0f;
    if (item.trophy) {
        const TrophyRow& trophy = *item.trophy;
        const bool got = TrophyUnlocked(trophy.id);
        const ImVec4 grade = Ink::Grade(trophy.grade);
        const auto turned = [size](float px, float py) { // 1.4 degrees, like the other pages' examples
            const float dx = px * size, dy = py * size;
            return At(1540.0f + dx * 0.9997f + dy * 0.0244f, 478.0f - dx * 0.0244f + dy * 0.9997f);
        };
        const auto square = [&](float half, ImU32 color, float off = 0.0f) {
            dl->AddQuadFilled(turned(-half + off, -half + off * 2), turned(half + off, -half + off * 2), turned(half + off, half + off * 2),
                              turned(-half + off, half + off * 2), color);
        };
        square(118, Rgb(0x000000, 0.28f), 4.0f);
        square(118, Rgb(0xfffdf2));
        square(108, Tint(grade));
        square(102, Rgb(0x232121));
        if (trophy.tex)
            dl->AddImageQuad(trophy.Sized(204 * size * u)->GetTexRef(), turned(-102, -102), turned(102, -102), turned(102, 102), turned(-102, 102), ImVec2(0, 0),
                             ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1), Rgb(0xffffff, got ? 1.0f : 0.35f));
        const float t = std::fmod(float(ImGui::GetTime()), 4.5f) / 0.9f;
        if (got && trophy.grade == SpartanToast::Grade::Platinum && t < 1.0f) { // a light crosses the platinum now and then
            const float a = -102.0f + 204.0f * std::max(0.0f, t * 1.3f - 0.3f), b = -102.0f + 204.0f * std::min(1.0f, t * 1.3f);
            dl->AddQuadFilled(turned(a, -102), turned(b, -102), turned(b, 102), turned(a, 102), Rgb(0xffffff, 0.35f));
        }
        at = 616.0f;
        at += Paragraph(item.name.c_str(), x + 29, at, w - 56, 29.0f, Rgb(0x3c237a)) + 6.0f;
    }
    if (!item.picture.empty()) {
        if (const Picture* picture = GetPicture(item.picture)) {
            const auto turned = [size](float px, float py) { // 1.4 degrees, like a photo laid on the page
                const float dx = (px - 1540.0f) * size * 0.9f, dy = (py - 478.0f) * size * 0.9f;
                return At(1540.0f + dx * 0.9997f + dy * 0.0244f, 465.0f - dx * 0.0244f + dy * 0.9997f);
            };
            dl->AddQuadFilled(turned(1326, 368), turned(1760, 368), turned(1760, 598), turned(1326, 598), Rgb(0x000000, 0.28f));
            dl->AddQuadFilled(turned(1323, 361), turned(1757, 361), turned(1757, 591), turned(1323, 591), Rgb(0xfffdf2));
            dl->AddImageQuad(picture->texture->GetTexRef(), turned(1332, 370), turned(1748, 370), turned(1748, 582), turned(1332, 582),
                             ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1), Rgb(0xffffff));
        }
        at += 224.0f;
    }
    const float words = item.trophy ? 26.0f : 29.0f;
    at += Paragraph(item.text.empty() ? Tr(item.help) : item.text.c_str(), x + 29, at, w - 56, words, Rgb(0x111111));
    const float h = item.note.empty() ? 0.0f : Paragraph(item.note.c_str(), 0, 0, w - 88, 25.0f, 0, false) + 22.0f;
    const float top = 893.0f - h;
#ifdef SPARTAN_OVERLAY_PREVIEW
    if (at > top) std::printf("Too long beside the list: %s\n", item.name.c_str());
#endif
    if (PlaceChoices(item, x + 29, at + 16.0f, w - 58, false) > top - 10.0f &&
        PlaceChoices(item, x + 29, at + 16.0f, w - 58, true) > top - 10.0f) { // no room: the arrows still reach them all
        chips.clear();
#ifdef SPARTAN_OVERLAY_PREVIEW
        std::printf("No room for the choices: %s (%zu, from %.0f, over %.0f)\n", item.name.c_str(), item.choices.size(), at, top);
#endif
    }
    DrawChoices(item);
    if (!item.trophy && page != Speed) Status((chips.empty() ? at : chips.back().y + chip_h) + 26.0f, item.note.empty() ? 890.0f : top - 20.0f);
    if (!item.note.empty()) {
        Box(x + 29, top, w - 58, h, Rgb(0x167f74));
        Paragraph(item.note.c_str(), x + 45, top + 11, w - 88, 25.0f, Rgb(0xffffff));
    }
    fade = whole;
}

constexpr float kTabX = 222.0f, kTabStep = 904.0f / float(RootCount), kTabW = kTabStep - 10.0f;

void Tabs(float dt) {
    const auto shoulder = [](float x, const char* text) {
        Box(x, 272, 62, 38, Rgb(0xeeeeee), 14.0f);
        Box(x + 3, 275, 56, 32, Rgb(0x1c1a1c), 11.0f);
        Text(text, x + 31, 291, 23.0f, Rgb(0xffffff), 0.5f);
    };
    shoulder(148, !last_input_pad ? "Q" : SourceLabel(MenuSource(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)).c_str());
    shoulder(kTabX + float(RootCount) * kTabStep, !last_input_pad ? "E" : SourceLabel(MenuSource(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)).c_str());
    for (int i = 0; i < RootCount; ++i) {
        const float x = kTabX + float(i) * kTabStep;
        Box(x, 268, kTabW, 46, Rgb(0xa8842e), 23.0f);
        Box(x + 3, 271, kTabW - 6, 40, Rgb(0x5e4420), 20.0f);
    }
    const float aim = kTabX + float(kParent[page]) * kTabStep; // the open tab: a green pill that glides there
    pill_x = pill_x < 0.0f || std::abs(aim - pill_x) < 0.5f ? aim : pill_x + (aim - pill_x) * (1.0f - std::exp(-dt * 26.0f));
    for (int g = 4; g > 0; --g) {
        const float out = float(g) * 3.0f;
        Box(pill_x - out, 268 - out, kTabW + out * 2, 46 + out * 2, Rgb(0x8bff2a, 0.16f), 23.0f + out);
    }
    Box(pill_x, 268, kTabW, 46, Rgb(0xf4ffdf), 23.0f);
    Box(pill_x + 3, 271, kTabW - 6, 40, Rgb(0x3f8606), 20.0f);
    for (int i = 0; i < RootCount; ++i)
        Text(Tr(kPageNames[i]), kTabX + float(i) * kTabStep + kTabW * 0.5f, 291, 24.0f, Rgb(0xffffff), 0.5f, kTabW - 20, true);
}

// Whether it is known how many players earned the trophies (spartanport_trophy_rarity.h); without that
// there is only one order.
bool RarityKnown() {
    return std::ranges::any_of(trophy_rows, [](const TrophyRow& trophy) { return trophy.earned >= 0.0f; });
}

// Above the trophies: which are shown, their order, and how many the player has.
void TrophyHeader() {
    constexpr float y = 376.0f, size = 25.0f;
    const ImU32 ink = Rgb(0x3c237a);
    const std::string* const filters[] = {&trophy_labels.all, &trophy_labels.only_unlocked, &trophy_labels.only_locked};
    const float push = 1.0f - Ease(nudged), l = kListX + 22.0f - (nudge_way < 0 ? 8.0f * push : 0.0f),
                r = kListX + 322.0f + (nudge_way > 0 ? 8.0f * push : 0.0f);
    Shape({{l, y}, {l + 14, y - 10}, {l + 14, y + 10}}, ink);
    Shape({{r, y}, {r - 14, y + 10}, {r - 14, y - 10}}, ink);
    Text(filters[trophy_filter]->c_str(), kListX + 172.0f, y, size, ink, 0.5f, 250.0f);
    const std::string& order = trophy_order == SpartanTrophyRarity::MostEarned ? trophy_labels.order_common
                               : trophy_order == SpartanTrophyRarity::Rarest   ? trophy_labels.order_rare
                                                                               : trophy_labels.order_list;
    int have = 0, total = 0;
    for (const TrophyRow& trophy : trophy_rows) {
        if (trophy_grade && int(trophy.grade) != trophy_grade) continue;
        ++total;
        have += TrophyUnlocked(trophy.id) ? 1 : 0;
    }
    std::string middle = RarityKnown() ? order : "";
    if (trophy_grade) middle = GradeName(SpartanToast::Grade(trophy_grade)) + (middle.empty() ? "" : " / " + middle);
    if (middle.empty() && total) { // how far along, where nothing else is written
        constexpr float bar = 300.0f, x = kListX + 545.0f - bar * 0.5f;
        Box(x - 2, y - 9, bar + 4, 18, ink, 9.0f);
        Box(x, y - 7, bar, 14, Rgb(0xd7d5c8), 7.0f);
        if (have) Box(x, y - 7, std::max(14.0f, bar * float(have) / float(total)), 14, Rgb(0x74dd12), 7.0f);
    }
    Text(middle.c_str(), kListX + 545.0f, y, size, ink, 0.5f, 400.0f);
    Text(TrophyCounter(have, total).c_str(), kRight - 14.0f, y, size, ink, 1.0f, 260.0f);
}

void List(const Items& items, float dt) {
    const float top = ListTop(), height = ListHeight(), all = RowTop(items, int(items.size()));
    const float place = RowTop(items, row), first = items[size_t(row)].group.empty() ? place : place - kGroup;
    // The scroll keeps the chosen row in view, with the heading above it.
    const float aim = std::clamp(scroll, std::max(0.0f, place + kRow - height), std::min(std::max(0.0f, all - height), first));
    const float glide = bar_y < 0.0f ? 1.0f : 1.0f - std::exp(-dt * 28.0f);
    scroll += (aim - scroll) * glide;
    bar_y += (place - bar_y) * glide;
    if (std::abs(aim - scroll) < 0.5f) scroll = aim;
    if (std::abs(place - bar_y) < 0.5f) bar_y = place;
    if (page == Buttons) {
        Text(Tr("Keyboard"), kCellsX + kCellW * 0.5f, 376, 25.0f, Rgb(0x3c237a), 0.5f, kCellW);
        Text(Tr("Controller"), kCellsX + kCellStep + kCellW * 0.5f, 376, 25.0f, Rgb(0x3c237a), 0.5f, kCellW);
    }
    if (page == Trophies) TrophyHeader();
    dl->PushClipRect(At(kListX - 6, top), At(kListX + kListW + 2, top + height), true);
    for (int i = 0; i < int(items.size()); ++i) {
        const float at = top + RowTop(items, i) - scroll;
        const std::string& group = items[size_t(i)].group;
        if (group.empty()) {
            if (i) Box(kListX, at - 1, kListW, 2, Rgb(0x4c5552, 0.28f));
        } else if (at > top && at - kGroup < top + height) { // a heading: its name, and a line to the list's end
            const float mid = at - kGroup * 0.5f + 1.0f;
            Text(group.c_str(), kListX + 24.0f, mid, 25.0f, Rgb(0x3c237a), 0.0f, 600.0f);
            const float x = kListX + 24.0f + std::min(Width(group.c_str(), 25.0f), 600.0f) + 16.0f;
            Box(x, mid - 1.0f, kListX + kListW - 18.0f - x, 3, Rgb(0x3c237a, 0.45f));
        }
    }
    const float y = top + bar_y - scroll + 2, h = kRow - 4, l = kListX - 4, r = kListX + kListW;
    Shape({{l, y}, {r, y}, {r - 20, y + h / 2}, {r, y + h}, {l, y + h}, {l + 14, y + h / 2}}, Rgb(0x3c237a));
    if (flashed < 1.0f) Shape({{l, y}, {r, y}, {r - 20, y + h / 2}, {r, y + h}, {l, y + h}, {l + 14, y + h / 2}}, Rgb(0xb78cff, 0.75f * (1.0f - Ease(flashed))));
    for (int i = 0; i < int(items.size()); ++i) {
        const float at = top + RowTop(items, i) - scroll;
        const float seen = (std::min(at + kRow, top + height) - std::max(at, top)) / kRow; // a row cut by the list's edge fades
        if (seen <= 0.4f) continue;
        const float whole = fade;
        fade *= std::min(1.0f, (seen - 0.4f) / 0.58f);
        DrawItem(items[size_t(i)], at, i == row);
        fade = whole;
    }
    dl->PopClipRect();
    if (all > height) { // how far down the list is
        const float part = height * height / all;
        Box(kListX + kListW + 5, top, 6, height, Rgb(0x4c5552, 0.25f), 3.0f);
        Box(kListX + kListW + 5, top + (height - part) * (scroll / (all - height)), 6, part, Rgb(0x3c237a), 3.0f);
    }
}

// The eight JoJos over the option's frame, as in the launcher.
void Faces() {
    const float away = (1.0f - Ease(opened)) * 240.0f;
    if (const Picture* p = GetPicture("eyes"))
        Image(*p, At(1244.0f + p->x * 0.5f, 28.0f + p->y * 0.5f - away),
              At(1244.0f + (p->x + p->w) * 0.5f, 28.0f + (p->y + p->h) * 0.5f - away));
}

// Controls: the player's controller, or the keyboard and mouse, moving with the real ones. menu_art.html draws them (device=):
// a plain picture and one with everything pressed, of which only the pressed parts are shown. All places are in its units.
struct Device {
    float x, y, k;   // where its corner is on the stage, and the size of a unit there
    float pixels;    // the picture's pixels per unit
    ImVec2 P(float ux, float uy) const { return At(x + ux * k, y + uy * k); }
};
struct Cut { float x, top, bottom; }; // a part of a picture, from left to right: straight lines between these
void Part(const Device& d, const char* name, std::initializer_list<Cut> cuts, float mirrored = 0.0f, ImVec2 moved = {}) {
    const Picture* const p = GetPicture(name);
    if (!p) return;
    const ImTextureRef texture = p->Sized(p->w / d.pixels * d.k * u)->GetTexRef();
    const auto corner = [&](float ux, float uy, ImVec2& at, ImVec2& uv) {
        ux = std::clamp(mirrored > 0.0f ? mirrored - ux : ux, p->x / d.pixels, (p->x + p->w) / d.pixels);
        uy = std::clamp(uy, p->y / d.pixels, (p->y + p->h) / d.pixels);
        at = d.P(ux + moved.x, uy + moved.y);
        uv = ImVec2((ux * d.pixels - p->x) / p->w, (uy * d.pixels - p->y) / p->h);
    };
    for (const Cut* cut = cuts.begin(); cut + 1 < cuts.end(); ++cut) {
        ImVec2 at[4], uv[4];
        corner(cut[0].x, cut[0].top, at[0], uv[0]), corner(cut[1].x, cut[1].top, at[1], uv[1]);
        corner(cut[1].x, cut[1].bottom, at[2], uv[2]), corner(cut[0].x, cut[0].bottom, at[3], uv[3]);
        dl->AddImageQuad(texture, at[0], at[1], at[2], at[3], uv[0], uv[1], uv[2], uv[3], Rgb(0xffffff));
    }
}
void Whole(const Device& d, const char* name) {
    const Picture* const p = GetPicture(name);
    if (!p) return;
    const ImTextureRef texture = p->Sized(p->w / d.pixels * d.k * u)->GetTexRef();
    const int pieces = int(std::ceil(p->w / 256.0f)); // as Image
    for (int i = 0; i < pieces; ++i) {
        const float a = float(i) / float(pieces), b = float(i + 1) / float(pieces), y = p->y / d.pixels;
        dl->AddImage(texture, d.P((p->x + p->w * a) / d.pixels, y), d.P((p->x + p->w * b) / d.pixels, y + p->h / d.pixels), ImVec2(a, 0), ImVec2(b, 1), Rgb(0xffffff));
    }
}

float right_stick[2] = {}; // -1 to 1 (HandleEvent)
void Controller(float cx, float cy, float k) {
    const auto& s = SpartanSettings::Get();
    const bool xbox = Xbox();
    const char* const lit = xbox ? "device_xbox_lit" : "device_ps_lit";
    const float shake = row == vibration_row ? float(s.vibration) / 100.0f : 0.0f; // the Vibration row
    const float time = float(ImGui::GetTime());
    cx += std::sin(time * 71.0f) * 2.5f * shake;
    const Device d{cx - 280.0f * k, cy - 225.0f * k, k, 1.2f};
    const auto down = [](int button) { return pad_down[size_t(button)]; }; // the button itself, wherever its job went
    Whole(d, xbox ? "device_xbox" : "device_ps");
    GetPicture(lit), GetPicture("device_cap_lit"); // ready before the first press
    // The line between the trigger and the shoulder button before it is the latter's upper edge.
    const float end = xbox ? 146.0f : 132.0f;
    for (int side = 0; side < 2; ++side) {
        const float mirrored = side ? 560.0f : 0.0f;
        if (side ? r2_down : l2_down)
            Part(d, lit, {{80, 0, 99}, {82.75f, 0, 98.5f}, {89, 0, 78.5f}, {104, 0, 66}, {146, 0, 60}, {180, 0, 64}, {187.4f, 0, 71}, {192, 0, 85}}, mirrored);
        if (down(side ? SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER : SDL_GAMEPAD_BUTTON_LEFT_SHOULDER))
            Part(d, lit, {{73, 99, end}, {82.75f, 98.5f, end}, {89, 78.5f, end}, {104, 66, end}, {146, 60, 132}, {180, 64, 118}, {187.4f, 71, 118}, {192, 85, 118}, {201, 100, 118}}, mirrored);
        if (down(side ? SDL_GAMEPAD_BUTTON_START : SDL_GAMEPAD_BUTTON_BACK)) { // OPTIONS and SHARE
            if (xbox) Part(d, lit, {{227, 185, 216}, {257, 185, 216}}, mirrored);
            else Part(d, lit, {{168, 134, 165}, {186, 134, 165}}, mirrored);
        }
    }
    if (!xbox && down(SDL_GAMEPAD_BUTTON_TOUCHPAD)) Part(d, lit, {{189, 117, 211}, {371, 117, 211}});
    if (xbox && down(SDL_GAMEPAD_BUTTON_MISC1)) Part(d, lit, {{264, 218, 237}, {296, 218, 237}});
    // Four around a middle: each up to the lines between it and its neighbours.
    const auto four = [&](ImVec2 m, float half, float reach, const int (&buttons)[4], int chosen) { // up, right, down, left
        const auto on = [&](int i) { return i == chosen || down(buttons[i]); };
        if (on(0)) Part(d, lit, {{m.x - half, m.y - reach, m.y - half}, {m.x, m.y - reach, m.y}, {m.x + half, m.y - reach, m.y - half}});
        if (on(1)) Part(d, lit, {{m.x, m.y, m.y}, {m.x + half, m.y - half, m.y + half}, {m.x + reach, m.y - half, m.y + half}});
        if (on(2)) Part(d, lit, {{m.x - half, m.y + half, m.y + reach}, {m.x, m.y, m.y + reach}, {m.x + half, m.y + half, m.y + reach}});
        if (on(3)) Part(d, lit, {{m.x - reach, m.y - half, m.y + half}, {m.x - half, m.y - half, m.y + half}, {m.x, m.y, m.y}});
    };
    four(xbox ? ImVec2(206, 284) : ImVec2(112, 187), xbox ? 15.0f : 18.0f, xbox ? 38.0f : 48.0f,
         {SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT}, -1);
    const int confirm = row == confirm_row ? MenuSource(int(s.menu_confirm_swap != 0)) : -1; // the Confirm button row
    four(xbox ? ImVec2(422, 202) : ImVec2(448, 188), 23.0f, xbox ? 58.0f : 55.0f,
         {SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_WEST},
         confirm == SDL_GAMEPAD_BUTTON_SOUTH ? 2 : confirm == SDL_GAMEPAD_BUTTON_EAST ? 1 : confirm == SDL_GAMEPAD_BUTTON_WEST ? 3 : confirm == SDL_GAMEPAD_BUTTON_NORTH ? 0 : -1);
    const auto how_far = [](ImGuiKey less, ImGuiKey more) {
        return std::clamp(ImGui::GetKeyData(more)->AnalogValue - ImGui::GetKeyData(less)->AnalogValue, -1.0f, 1.0f);
    };
    const auto stick = [&](float sx, float sy, float x, float y, bool pressed) { // its top, 53 units wide on its own page
        const float size = xbox ? 46.0f / 53.0f : 1.0f;
        if (x * x + y * y < 0.04f) x = y = 0.0f; // at rest
        const Device top{d.x + (sx + x * 9.0f - 60.0f * size) * k, d.y + (sy + y * 9.0f - 60.0f * size) * k, k * size, 1.2f};
        Whole(top, pressed || x != 0.0f || y != 0.0f ? "device_cap_lit" : "device_cap");
    };
    stick(xbox ? 132.0f : 198.0f, xbox ? 202.0f : 268.0f, how_far(ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight),
          how_far(ImGuiKey_GamepadLStickUp, ImGuiKey_GamepadLStickDown), down(SDL_GAMEPAD_BUTTON_LEFT_STICK));
    stick(362.0f, xbox ? 282.0f : 268.0f, right_stick[0], right_stick[1], r3_down);
    for (int side = -1; side <= 1 && shake > 0.0f; side += 2) // it hums
        for (int i = 0; i < 3; ++i) {
            const float r = 34.0f + float(i) * 15.0f, a = side < 0 ? IM_PI : 0.0f, on = 0.5f + 0.5f * std::sin(time * 14.0f - float(i) * 1.4f);
            dl->PathArcTo(d.P(280.0f + float(side) * 252.0f, 300), r * k * u, a - 0.55f, a + 0.55f);
            dl->PathStroke(Rgb(0x3c237a, shake * (0.35f + 0.5f * on)), 5.0f * k * u);
        }
}

// The keyboard's keys, as menu_art.html's board() has them: how wide (in keys), and which; UNKNOWN is a gap.
struct BoardKey { float wide; SDL_Scancode code; };
#define K(name) SDL_SCANCODE_##name
constexpr BoardKey kGapKey{0.25f, K(UNKNOWN)};
const std::vector<BoardKey> kBoardKeys[] = {
    {{1, K(ESCAPE)}, {1, K(1)}, {1, K(2)}, {1, K(3)}, {1, K(4)}, {1, K(5)}, {1, K(6)}, {1, K(7)}, {1, K(8)}, {1, K(9)}, {1, K(0)}, {1, K(MINUS)},
     {1, K(EQUALS)}, {2, K(BACKSPACE)}, kGapKey, {1, K(INSERT)}, {1, K(HOME)}, {1, K(PAGEUP)}},
    {{1.5f, K(TAB)}, {1, K(Q)}, {1, K(W)}, {1, K(E)}, {1, K(R)}, {1, K(T)}, {1, K(Y)}, {1, K(U)}, {1, K(I)}, {1, K(O)}, {1, K(P)}, {1, K(LEFTBRACKET)},
     {1, K(RIGHTBRACKET)}, {1.5f, K(BACKSLASH)}, kGapKey, {1, K(DELETE)}, {1, K(END)}, {1, K(PAGEDOWN)}},
    {{1.75f, K(CAPSLOCK)}, {1, K(A)}, {1, K(S)}, {1, K(D)}, {1, K(F)}, {1, K(G)}, {1, K(H)}, {1, K(J)}, {1, K(K)}, {1, K(L)}, {1, K(SEMICOLON)},
     {1, K(APOSTROPHE)}, {2.25f, K(RETURN)}},
    {{2.25f, K(LSHIFT)}, {1, K(Z)}, {1, K(X)}, {1, K(C)}, {1, K(V)}, {1, K(B)}, {1, K(N)}, {1, K(M)}, {1, K(COMMA)}, {1, K(PERIOD)}, {1, K(SLASH)},
     {2.75f, K(RSHIFT)}, kGapKey, {1, K(UNKNOWN)}, {1, K(UP)}},
    {{1.25f, K(LCTRL)}, {1.25f, K(LGUI)}, {1.25f, K(LALT)}, {6.25f, K(SPACE)}, {1.25f, K(RALT)}, {1.25f, K(RGUI)}, {1.25f, K(APPLICATION)},
     {1.25f, K(RCTRL)}, kGapKey, {1, K(LEFT)}, {1, K(DOWN)}, {1, K(RIGHT)}},
};
#undef K
// What each key does with the layout and the player's own keys: 0 nothing, 1 something, 2 it moves the fighter.
struct KeysInUse {
    std::array<char, SDL_SCANCODE_COUNT> key{};
    bool mouse = false;
};
const KeysInUse& KeysNow() {
    static KeysInUse now;
    static unsigned version = 0;
    static int layout = -1;
    const unsigned newest = SpartanSettings::ButtonMapsVersion();
    if (newest == version && layout == SpartanSettings::Get().key_layout) return now;
    version = newest, layout = SpartanSettings::Get().key_layout;
    now = {};
    now.mouse = layout == KEY_LAYOUT_MOUSE;
    for (const auto& [button, name] : ReadBindings(SpartanSettings::GetButtonMaps().keys, true)) {
        const SDL_Scancode code = name == "Comma" ? SDL_SCANCODE_COMMA : name == "Equals" ? SDL_SCANCODE_EQUALS : SDL_GetScancodeFromName(name.c_str());
        if (code != SDL_SCANCODE_UNKNOWN) now.key[size_t(code)] = std::max(now.key[size_t(code)], char(button.starts_with("move_") ? 2 : 1));
        else now.mouse |= std::ranges::find(kMouseNames, name) != std::end(kMouseNames);
    }
    for (const auto& slot : MouseButtons::Parse(SpartanSettings::MouseButtonsText())) { // a side button that sends a key
        if (slot.source.empty() || slot.action.empty()) continue;
        const SDL_Scancode code = slot.source == "Comma" ? SDL_SCANCODE_COMMA : slot.source == "Equals" ? SDL_SCANCODE_EQUALS : SDL_GetScancodeFromName(slot.source.c_str());
        if (code != SDL_SCANCODE_UNKNOWN) now.key[size_t(code)] = std::max(now.key[size_t(code)], char(1));
        else now.mouse = true;
    }
    return now;
}
void KeyboardAndMouse(float cx, float cy, float height) {
    const KeysInUse& keys = KeysNow();
    constexpr float kBoardWide = 902.0f, kMouseWide = 242.0f, between = 34.0f;
    const float mk = keys.mouse ? std::min(0.75f, (height - 6.0f) / 352.0f) : 0.0f, mouse = keys.mouse ? kMouseWide * mk + between : 0.0f,
                bk = std::min({0.95f, (height - 16.0f) / 292.0f, (kListW - 10.0f - mouse) / kBoardWide}), left = cx - (kBoardWide * bk + mouse) * 0.5f;
    const Device board{left, cy - 146.0f * bk, bk, 1.8f};
    Whole(board, "device_board");
    for (int i = 0; i < 2 * int(std::size(kBoardKeys)); ++i) { // the pressed ones last: their glow lies over the others
        const int j = i % int(std::size(kBoardKeys));
        const bool last = i != j;
        float x = 32.0f;
        const float y = 34.0f + float(j) * 46.0f;
        for (const BoardKey& key : kBoardKeys[j]) {
            const float w = key.wide * 46.0f - 5.0f;
            const int use = key.code == SDL_SCANCODE_UNKNOWN ? 0 : keys.key[size_t(key.code)];
            const auto draw = [&](const char* name, float down) { Part(board, name, {{x - 2, y - 2, y + 43}, {x + w + 2, y - 2, y + 43}}, 0.0f, ImVec2(0, down)); };
            const bool pressed = key.code != SDL_SCANCODE_UNKNOWN && key_down[size_t(key.code)];
            if (pressed && last) { // lower, and it glows
                dl->AddRectFilled(board.P(x - 2, y - 2), board.P(x + w + 2, y + 43), Rgb(0x0b0716));
                draw("device_board_lit", 2.5f);
                dl->AddRect(board.P(x - 2.5f, y), board.P(x + w + 2.5f, y + 45.5f), Rgb(0xfff200), 9.0f * bk * u, 0, 3.5f * bk * u);
            } else if (use && !pressed && !last) {
                draw(use == 2 ? "device_board_lit" : "device_board_used", 0.0f);
            }
            x += key.wide * 46.0f;
        }
    }
    GetPicture("device_board_lit");
    if (!keys.mouse) return;
    const Device m{left + kBoardWide * bk + between, cy - 176.0f * mk, mk, 1.5f};
    Whole(m, "device_mouse");
    const char* const lit = "device_mouse_lit";
    GetPicture(lit);
    if (mouse_down[SDL_BUTTON_LEFT]) Part(m, lit, {{26, 0, 172}, {121, 0, 172}});
    if (mouse_down[SDL_BUTTON_RIGHT]) Part(m, lit, {{121, 0, 172}, {216, 0, 172}});
    if (mouse_down[SDL_BUTTON_X2]) Part(m, lit, {{26, 172.5f, 212.5f}, {62, 172.5f, 212.5f}}); // forward
    if (mouse_down[SDL_BUTTON_X1]) Part(m, lit, {{26, 212.5f, 258}, {66, 212.5f, 258}});       // back
    const bool wheel = mouse_down[SDL_BUTTON_MIDDLE] || SDL_GetTicks() - wheel_turned < 160;
    if (wheel || mouse_down[SDL_BUTTON_LEFT] || mouse_down[SDL_BUTTON_RIGHT]) Part(m, wheel ? lit : "device_mouse", {{103, 80, 114}, {105, 71.8f, 122.2f}, {108, 67.5f, 126.5f}, {112, 64.4f, 129.6f}, {121, 62, 132}, {130, 64.4f, 129.6f}, {134, 67.5f, 126.5f}, {137, 71.8f, 122.2f}, {139, 80, 114}});
}
// The picture shows what the chosen option is about; on the first one, what the player uses.
void Devices(float cx, float cy, float height) {
    const bool pad = row == vibration_row || row == confirm_row || (row == 0 && last_input_pad);
    if (pad) Controller(cx, cy, std::min(0.62f, (height - 6.0f) / 450.0f));
    else KeyboardAndMouse(cx, cy, height);
}

// Sound: the room from above, with the speakers the setting uses.
void Speakers(float cx, float cy, float ry) {
    const auto& s = SpartanSettings::Get();
    static int device = 0;
    static double asked = -10.0;
    if (ImGui::GetTime() - asked > 2.0) { // it can be plugged in or out
        asked = ImGui::GetTime();
        SDL_AudioSpec spec{};
        device = SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr) ? spec.channels : 0;
    }
    const int mode = s.audio_channels; // as output_channels in src/runtime_audio.c
    const int count = mode == 1 ? 2 : mode == 2 ? 6 : mode == 3 || device <= 0 || device >= 8 ? 8 : device >= 6 ? 6 : 2;
    const float loud = std::clamp(float(s.master_volume) / 100.0f, 0.0f, 2.0f), time = float(ImGui::GetTime()), rx = 350.0f;
    static constexpr struct { float degrees; int from; } places[] = {{-38, 2}, {38, 2}, {0, 6}, {19, 6}, {-98, 6}, {98, 6}, {-146, 8}, {146, 8}};
    for (int i = 0; i < 8; ++i) {
        const float a = places[i].degrees * IM_PI / 180.0f, x = cx + std::sin(a) * rx, y = cy - std::cos(a) * ry;
        const bool on = count >= places[i].from, low = i == 3; // the deep one is a wide box
        const float w = low ? 58.0f : 46.0f, h = low ? 50.0f : 62.0f;
        if (on && loud > 0.0f) {
            const float to = std::atan2(cy - y, cx - x);
            for (int wave = 0; wave < 3; ++wave) {
                const float t = std::fmod(time * 0.8f + float(wave) / 3.0f + float(i) * 0.13f, 1.0f);
                dl->PathArcTo(At(x, y), (40.0f + t * (24.0f + 26.0f * loud)) * u, to - 0.5f, to + 0.5f);
                dl->PathStroke(Rgb(0x3c237a, (1.0f - t) * std::min(1.0f, 0.3f + 0.5f * loud)), 4.0f * u);
            }
        }
        const float dim = on ? 1.0f : 0.2f;
        Box(x - w / 2, y - h / 2, w, h, Rgb(0x0b0716, dim), 8.0f);
        if (!on) Box(x - w / 2 + 3, y - h / 2 + 3, w - 6, h - 6, Rgb(0xd7d5c8), 6.0f);
        else Box(x - w / 2 + 4, y - h / 2 + 4, w - 8, h - 8, Rgb(0x3c237a), 5.0f);
        const ImU32 cone = on ? Rgb(0xfff200) : Rgb(0x0b0716, dim);
        dl->AddCircleFilled(At(x, y + (low ? 0.0f : 9.0f)), (low ? 15.0f : 13.0f) * u, cone);
        if (!low) dl->AddCircleFilled(At(x, y - 16), 5.5f * u, cone);
    }
    dl->AddCircleFilled(At(cx, cy + 8), 34.0f * u, Rgb(0x0b0716)); // the player
    dl->AddCircleFilled(At(cx, cy + 8), 29.0f * u, Rgb(0xfff588));
    Star(cx, cy - 7, Rgb(0x3c237a));
}

// Extras: every trophy at a glance, those still to earn dimmed.
void TrophyWall(float top, float height) {
    const int n = int(trophy_rows.size());
    if (!n) return;
    const int across = (n + 2) / 3;
    const float step = std::min({62.0f, (height - 28.0f) / 3.0f, kListW / float(across)}), size = step - 8.0f;
    if (step < 40.0f) return;
    const float left = kListX + (kListW - float(across) * step) * 0.5f + 4.0f, y0 = top + (height - step * 3.0f) * 0.5f + 4.0f;
    for (int i = 0; i < n; ++i) {
        const TrophyRow& trophy = trophy_rows[size_t(i)];
        const int line = i / across;
        const float short_line = line == 2 ? float(across * 3 - n) * step * 0.5f : 0.0f; // the last line, in the middle
        const float x = left + float(i % across) * step + short_line, y = y0 + float(line) * step;
        const bool got = TrophyUnlocked(trophy.id);
        Box(x, y, size, size, Tint(Ink::Grade(trophy.grade), got ? 1.0f : 0.3f), 4.0f);
        Box(x + 3, y + 3, size - 6, size - 6, Rgb(0x232121, got ? 1.0f : 0.55f), 2.0f);
        if (trophy.tex)
            dl->AddImage(trophy.Sized((size - 6) * u)->GetTexRef(), At(x + 3, y + 3), At(x + size - 3, y + size - 3), ImVec2(0, 0), ImVec2(1, 1), Rgb(0xffffff, got ? 1.0f : 0.25f));
    }
}

// Mods and Friends, while their lists are short: how it goes, in three steps.
void ThreeSteps(float top, float height, std::initializer_list<const char*> steps) {
    constexpr float w = 326.0f, h = 132.0f, gap = 26.0f;
    if (height < h + 30.0f) return;
    float x = kListX;
    const float y = top + (height - h) * 0.5f;
    int number = 0;
    for (const char* step : steps) {
        Box(x, y, w, h, Rgb(0x3c237a), 12.0f);
        Box(x + 3, y + 3, w - 6, h - 6, Rgb(0xefeee6), 9.0f);
        dl->AddCircleFilled(At(x + 48, y + h / 2), 27.0f * u, Rgb(0x3c237a));
        Text(std::to_string(++number).c_str(), x + 48, y + h / 2, 34.0f, Rgb(0xfff200), 0.5f);
        const char* text = Tr(step);
        const float high = Paragraph(text, 0, 0, w - 106, 28.0f, 0, false);
#ifdef SPARTAN_OVERLAY_PREVIEW
        if (high > h - 12.0f) std::printf("Too long for its step: %s\n", text);
#endif
        Paragraph(text, x + 90, y + (h - high) * 0.5f, w - 106, 28.0f, Rgb(0x111111));
        x += w;
        if (number < int(steps.size())) Shape({{x + 6, y + h / 2 - 12}, {x + 21, y + h / 2}, {x + 6, y + h / 2 + 12}}, Rgb(0x3c237a));
        x += gap;
    }
}

// Below the page's last row.
void Below(const Items& items) {
    const float top = ListTop() + RowTop(items, int(items.size())), height = 906.0f - top, mid = top + height * 0.5f;
    if (page == Controls && height > 150.0f) Devices(kListX + kListW * 0.5f, mid + 1.0f, height);
    else if (page == Sound && height > 280.0f) Speakers(kListX + kListW * 0.5f, mid + 4.0f, height * 0.5f - 62.0f);
    else if (page == Extras) TrophyWall(top, height);
    else if (page == Mods) ThreeSteps(top, height, {"Open the mods folder", "Put the mod's .cpk file in it", "Start the game again"});
    else if (page == Friends) ThreeSteps(top, height, {"Add a friend", "They add you too", "Invite them to your room"});
}

struct Shown { // a prompt on the yellow strip
    Prompt prompt;
    const char* text;
    float x = 0.0f, w = 0.0f;
};
// The strip's prompts for the chosen option, placed from its right end; returns its left end.
float PlacePrompts(const Item& item, bool can_restart, std::vector<Shown>& prompts) {
    prompts.clear();
    if (can_restart) prompts.push_back({Restart, Tr("Restart now")});
    if (page == Trophies) {
        if (RarityKnown()) prompts.push_back({Order, Tr("Order")});
        prompts.push_back({Grade, Tr("Grade")});
    } else if (item.reset) prompts.push_back({Reset, Tr(item.reset_action ? item.reset_action : "Reset")});
    if (page == Trophies) {} // left and right change what is shown; there is nothing to confirm
    else if (item.action) prompts.push_back({Confirm, Tr(item.action)});
    else if (item.change) prompts.push_back({Confirm, Tr("Change")});
    else if (item.press) prompts.push_back({Confirm, Tr("Select")});
    prompts.push_back({Back, Tr(page < RootCount || alone ? "Close" : "Back")});
    float right = 1770.0f;
    for (size_t i = prompts.size(); i--;) {
        Shown& p = prompts[i];
        p.w = PromptWidth(p.prompt) + 10.0f + Width(p.text, 30.0f);
        p.x = right - p.w;
        right = p.x - 34.0f;
    }
    return right + 34.0f - 118.0f;
}

// Begins a window over the whole picture, with the 1920 x 1080 stage in its middle; ImGui::End() ends it.
void Stage(const char* name) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 size = viewport->Size;
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::Begin(name, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBackground |
                                            ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar(3);
    dl = ImGui::GetWindowDrawList();
    const bool game_letters = GameLettersFit();
    face = game_letters ? letter_font : ImGui::GetFont();
    cap = game_letters ? 20.0f / SpartanGameFont::Em : 0.73f;
    grow = game_letters ? 1.0f : 1.14f;
    u = std::min(size.x / 1920.0f, size.y / 1080.0f);
    ox = viewport->Pos.x + (size.x - 1920.0f * u) * 0.5f;
    oy = viewport->Pos.y + (size.y - 1080.0f * u) * 0.5f;
}

void Draw() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 size = viewport->Size;
    Stage("##eoh_menu");
    requested_tab = -1; // the other menu's
    const float stage_x = ox;

    static void (*const make[PageCount])(Items&) = {GamePage, PracticePage, PictureItems, ControlsPage, SoundPage, ExtrasPage,
                                                    ButtonsPage, ModsPage, CheatsPage, SpeedPage, AdvancedPage, TrophiesPage, NoticesPage, FriendsPage, MouseButtonsPage};
    Items items;
    const auto refresh = [&] {
        items.clear();
        make[page](items);
        row = std::clamp(row, 0, int(items.size()) - 1);
    };
    refresh();
    std::vector<Shown> prompts;
    int changes = RestartsWaiting();
    bool can_restart = changes && page != Trophies && std::getenv("SPARTAN_RESTART_COMMAND");
    PlacePrompts(items[size_t(row)], can_restart, prompts);

    // ---- input: at most one thing happens in a frame ----
    const ImVec2 mouse((io.MousePos.x - ox) / u, (io.MousePos.y - oy) / u);
    const bool moved = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f, click = io.MouseClicked[0];
    const auto over = [&](float x, float y, float w, float h) {
        return mouse.x >= x && mouse.x < x + w && mouse.y >= y && mouse.y < y + h;
    };
    static int held = -1; // the row whose slider bar the mouse holds
    if (!io.MouseDown[0]) held = -1;
    bool leave = false;
    leave_after = false;
    using SpartanMenuSound::Cue;
    if (name_entry.active && page == Friends && menu_open) { // the presses go to NameEvent; the mouse to the strip
        for (const Shown& p : prompts) {
            if (!click || !over(p.x - 8, 970, p.w + 16, 58)) continue;
            if (p.prompt == Confirm) SendName();
            else if (p.prompt == Back) name_entry.active = false;
            break;
        }
    } else if (!BindWaiting() && menu_open) {
        const int count = int(items.size());
        const int turn = Pressed({ImGuiKey_E, ImGuiKey_PageDown, ImGuiKey_GamepadR1}, false) ? 1
                         : Pressed({ImGuiKey_Q, ImGuiKey_PageUp, ImGuiKey_GamepadL1}, false) ? -1 : 0;
        int tab = turn ? (kParent[page] + turn + RootCount) % RootCount : -1;
        const int move = Pressed({ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown}, true) ? 1
                         : Pressed({ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp}, true)     ? -1
                                                                                                                   : 0;
        int step = Pressed({ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight}, true) ? 1
                   : Pressed({ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft}, true)  ? -1
                                                                                                                : 0;
        bool confirm = Pressed({ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Space, ImGuiKey_GamepadFaceDown}, false);
        bool reset = Pressed({ImGuiKey_R, ImGuiKey_GamepadFaceUp}, false);
        bool restart = Pressed({ImGuiKey_F5, ImGuiKey_GamepadFaceLeft}, false);
        bool order = page == Trophies && RarityKnown() && Pressed({ImGuiKey_Tab, ImGuiKey_GamepadFaceUp}, false);
        bool grade = page == Trophies && Pressed({ImGuiKey_G, ImGuiKey_GamepadFaceLeft}, false);
        // On release: the game must not see the button that closed the menu still held.
        bool back = Released({ImGuiKey_Escape, ImGuiKey_Backspace, ImGuiKey_GamepadFaceRight});

        const int was = row;
        if (move) row = (row + move + count) % count;
        else if (io.MouseWheel != 0.0f) row = std::clamp(row + (io.MouseWheel < 0.0f ? 1 : -1), 0, count - 1);
        else if ((moved || click) && held < 0 && over(kListX, ListTop(), kListW, ListHeight())) {
            const float y = mouse.y - ListTop() + scroll;
            int at = 0;
            while (at < count && y >= RowTop(items, at) + kRow) ++at;
            if (at < count && y >= RowTop(items, at)) { // not on a heading
                row = at;
                const Item& item = items[size_t(at)];
                if (click && !item.cells[0].empty()) {
                    if (mouse.x >= kCellsX) {
                        column = mouse.x < kCellsX + kCellStep ? 0 : 1;
                        confirm = true;
                    }
                } else if (click && item.slide && mouse.x >= kBarX - 6 && mouse.x <= kBarX + kBarW + 6) {
                    held = at;
                } else if (click && item.change && !item.trophy) {
                    if (mouse.x >= kValueX) step = mouse.x < kValueX + kValueW * 0.5f ? -1 : 1;
                } else if (click) {
                    confirm = true;
                }
            }
        }
        if (row != was) {
            unlock_armed_until = 0.0;
            Play(Cue::Move);
        }
        if (click && page == Trophies && over(kListX, 356, 344, 40)) step = mouse.x < kListX + 172.0f ? -1 : 1;
        int pick = -1;
        if (click) {
            for (const Chip& c : chips)
                if (over(c.x, c.y, c.w, chip_h)) pick = c.choice;
            for (const Shown& p : prompts) {
                if (!over(p.x - 8, 970, p.w + 16, 58)) continue;
                confirm |= p.prompt == Confirm;
                reset |= p.prompt == Reset;
                restart |= p.prompt == Restart;
                back |= p.prompt == Back;
                order |= p.prompt == Order;
                grade |= p.prompt == Grade;
            }
            for (int i = 0; i < RootCount; ++i)
                if (over(kTabX + float(i) * kTabStep, 268, kTabW, 46)) tab = i;
        }

        const Item item = items[size_t(row)]; // a copy: the page is made anew below
        const auto state = [&](const Item& now) {
            return now.value + '/' + std::to_string(column) + '/' + std::to_string(trophy_filter * 100 + trophy_grade * 10 + trophy_order);
        };
        const std::string before = state(item);
        int way = 0;
        bool acted = false;
        if (tab >= 0) {
            Go(tab);
            Play(Cue::Tab);
        } else if (back) {
            if (page < RootCount || alone) {
                leave = true; // SetOpen plays the sound
            } else {
                Go(kParent[page], parent_row);
                Play(Cue::Back);
            }
        } else if (order || grade) {
            if (order) trophy_order = (trophy_order + 1) % 3;
            else NextGradeFilter();
            row = 0;
            bar_y = -1.0f;
            scroll = 0.0f;
            acted = true;
        } else if (held == row && item.slide) {
            item.slide(std::clamp((mouse.x - kBarX) / kBarW, 0.0f, 1.0f));
            acted = true;
        } else if (pick >= 0 && pick < int(item.choices.size())) {
            if (item.pick) item.pick(pick);
            else item.change(pick - item.chosen);
            way = pick > item.chosen ? 1 : -1;
            acted = true;
        } else if (step && item.change) {
            item.change(step);
            way = step;
            acted = true;
        } else if (confirm && item.press) {
            refused = false;
            item.press();
            flashed = 0.0f;
            Play(refused ? Cue::Refuse : Cue::Confirm);
        } else if (confirm && item.change && page != Trophies) {
            item.change(1);
            way = 1;
            acted = true;
        } else if (reset && item.reset) {
            item.reset();
            acted = true;
        } else if (restart && can_restart) {
            if (ImGui::GetTime() < restart_armed_until) { // as the other menu's "Apply and restart"
                SpartanSettings::Get().restart_unconfirmed = true;
                SpartanSettings::Save();
                runtime_restart();
            }
            restart_armed_until = ImGui::GetTime() + 4.0;
            Play(Cue::Confirm);
        }
        if (acted) {
            refresh();
            if (state(items[size_t(row)]) != before) {
                nudged = 0.0f;
                nudge_way = way;
                Play(Cue::Change);
            }
        }
    }

    // ---- the picture, from what the settings are now ----
    refresh();
    changes = RestartsWaiting();
    can_restart = changes && page != Trophies && std::getenv("SPARTAN_RESTART_COMMAND");
    const float strip = PlacePrompts(items[size_t(row)], can_restart, prompts);
    const float dt = std::min(io.DeltaTime, 0.05f);
    const auto run = [dt](float& clock, float seconds) { clock = std::min(clock + dt / seconds, 1.0f); };
    if (closing) {
        opened = std::max(opened - dt / 0.14f, 0.0f);
        if (opened <= 0.0f) closing = false;
    } else {
        run(opened, 0.24f);
    }
    run(shifted, 0.2f);
    run(nudged, 0.16f);
    run(flashed, 0.25f);
    run(picked, 0.14f);
    if (items[size_t(row)].name != picked_name) { // another row, or another page
        const bool first = picked_name.empty();
        picked_name = items[size_t(row)].name;
        if (opened >= 1.0f && !first) picked = 0.0f;
    }
    const float ease = Ease(opened);
    fade = std::min(1.0f, opened * 2.0f);
    Backdrop(viewport->Pos, ImVec2(viewport->Pos.x + size.x, viewport->Pos.y + size.y));
    Heading();
    Faces();
    fade = ease;
    ox = stage_x - (1.0f - ease) * 220.0f * u;
    Frame(112, 236, 1112, 706);
    Tabs(dt);
    Paper(134, 336, 1068, 584);
    { // a new page comes in from the side it lies on
        const float in = Ease(shifted), stay = ox;
        dl->PushClipRect(At(141, 343), At(1195, 913), true);
        ox += float(shift_way) * (1.0f - in) * 90.0f * u;
        fade = ease * in;
        List(items, dt);
        Below(items);
        fade = ease;
        ox = stay;
        dl->PopClipRect();
    }
    ox = stage_x + (1.0f - ease) * 220.0f * u;
    Side(items[size_t(row)]);
    Shape({{strip, 970}, {1799, 970}, {1799, 961}, {1852, 999}, {1799, 1037}, {1799, 1028}, {strip, 1028}}, Rgb(0xfff588), Rgb(0x0b0716), 5.0f);
    for (const auto& [x, w, lean] : {std::array{18.0f, 13.0f, 9.0f}, {44.0f, 9.0f, -5.0f}, {66.0f, 9.0f, -7.0f}})
        Shape({{strip + x, 971}, {strip + x + w, 971}, {strip + x + w + lean, 1027}, {strip + x + lean, 1027}}, Rgb(0x0b0716));
    for (const Shown& p : prompts) {
        PromptIcon(p.prompt, p.x, 999);
        Text(p.text, p.x + PromptWidth(p.prompt) + 10, 999, 30.0f, Rgb(0x111111));
    }
    ox = stage_x;
    if (changes) {
        const bool armed = ImGui::GetTime() < restart_armed_until;
        const std::string text = armed          ? Tr("Unsaved progress will be lost. Press again to restart.")
                                 : changes == 1 ? Tr("1 change needs a restart")
                                                : std::to_string(changes) + Tr(" changes need a restart");
        Text(text.c_str(), 118, 999, 27.0f, armed ? Rgb(0xfff588) : Rgb(0xffffff), 0.0f, strip - 150.0f, true);
    }
    ImGui::End();
    if (leave || leave_after) SetOpen(false);
}

// Photo Mode's buttons, along the bottom. Never in a saved picture: those are taken before the overlay is drawn.
void DrawPhotoHelp() {
    Stage("##eoh_photo");
    fade = 1.0f;
    struct Help {
        const char *key, *pad, *xbox, *what;
        int face; // the controller's own picture for it (Prompt), or -1
    };
    static constexpr Help helps[] = {
        {"W A S D", "L", "LS", "Move", -1},          {"Mouse", "R", "RS", "Look", -1},
        {"Q  E", "L2  R2", "LT  RT", "Down and up", -1}, {"Wheel", "L1  R1", "LB  RB", "Zoom", -1},
        {"Z  C", "", "", "Tilt", -2},                {"Space", "", "", "Next moment", 0},
        {"R", "", "", "Start again", -3},            {"Enter", "", "", "Save picture", 2},
        {"H", "", "", "Hide this", 3},               {"Esc", "", "", "Leave", 1},
    };
    constexpr float left = 96.0f, top = 926.0f, cell = 345.6f, line = 56.0f;
    const float right = left + 5 * cell;
    Shape({{left - 26, top - 12}, {right + 26, top - 12}, {right + 46, top + line}, {right + 26, top + line * 2 + 12}, {left - 26, top + line * 2 + 12},
           {left - 46, top + line}}, Rgb(0x0b0716, 0.72f));
    for (size_t i = 0; i < std::size(helps); ++i) {
        const Help& help = helps[i];
        const float x = left + float(i % 5) * cell, y = top + line * (0.5f + float(i / 5));
        float w = 40.0f;
        if (last_input_pad && help.face >= 0) {
            FaceIcon(help.face, x, y);
        } else if (last_input_pad && help.face < -1) { // the direction buttons
            const ImVec2 c = At(x + 20, y);
            const float k = 6.5f * u, arm = 19.0f * u;
            const ImU32 on = Rgb(0xffffff), off = Rgb(0x6d6874);
            dl->AddRectFilled(ImVec2(c.x - arm, c.y - k), ImVec2(c.x + arm, c.y + k), help.face == -2 ? on : off, 2.0f * u);
            dl->AddRectFilled(ImVec2(c.x - k, c.y - arm), ImVec2(c.x + k, c.y + arm), off, 2.0f * u);
            if (help.face == -3) dl->AddRectFilled(ImVec2(c.x - k, c.y + k), ImVec2(c.x + k, c.y + arm), on, 2.0f * u);
        } else {
            const char* const key = !last_input_pad ? help.key : Xbox() ? help.xbox : help.pad;
            w = std::max(40.0f, Width(key, 22.0f) + 20.0f);
            Box(x, y - 19, w, 38, Rgb(0xeeeeee), 9.0f);
            Box(x + 2, y - 17, w - 4, 34, Rgb(0x29262c), 7.0f);
            Text(key, x + w * 0.5f, y, 22.0f, Rgb(0xffffff), 0.5f);
        }
        Text(Tr(help.what), x + w + 12, y, 26.0f, Rgb(0xffffff), 0.0f, cell - w - 26.0f, true);
    }
    ImGui::End();
}

// "Damage numbers": what the last hit took, the combo and the best one of this fight (src/eoh_damage.h counts, on the
// game's thread). At the right edge, between the comic picture the game shows for abilities (down to 528 of 1080)
// and the opponents' pictures (from 816). Once the combo is over its numbers stay, paler, until the next one.
std::atomic<int> damage_last{-1}, damage_total{0}, damage_hits{0}, damage_best{0}, damage_running{0};
bool DamageShown() { return SpartanSettings::Get().eoh_damage_display && damage_last.load() >= 0; }
void DrawDamage() {
    Stage("##eoh_damage");
    fade = 1.0f;
    const std::pair<const char*, int> rows[] = {
        {"Damage", damage_last}, {"Combo", damage_total}, {"Hits", damage_hits}, {"Best combo", damage_best}};
    constexpr float left = 1496.0f, right = 1800.0f, top = 580.0f, line = 46.0f;
    const float low = top + line * float(std::size(rows));
    Shape({{left - 14, top - 12}, {right + 26, top - 12}, {right + 14, low + 12}, {left - 26, low + 12}}, Rgb(0x0b0716, 0.72f));
    float y = top + line * 0.5f;
    for (const auto& [name, number] : rows) {
        const bool combo = &name == &rows[1].first, over = !damage_running && &name != &rows[3].first;
        const float ink = over ? 0.55f : 1.0f;
        Text(Tr(name), left, y, 26.0f, Rgb(0xffffff, ink), 0.0f, 190.0f, true);
        Text(std::to_string(std::max(0, number)).c_str(), right, y, combo ? 36.0f : 28.0f, Rgb(combo ? 0xfff588 : 0xffffff, ink), 1.0f, 104.0f, true);
        y += line;
    }
    ImGui::End();
}

// "Button display": the last presses, the newest on the left with a line under it while it is held (src/eoh_buttons.h
// keeps the list, on the game's thread). At the bottom, between the player's health (up to 850 of 1920) and the
// opponents' names (from 1480), the one stretch the game leaves free. As many as fit.
std::mutex buttons_mutex;
std::array<EohHeld, EOH_BUTTON_ROWS> button_rows;
int button_count = 0;
bool button_held = false;
void SetButtons(const EohHeld* rows, int count, bool held) {
    std::scoped_lock lock{buttons_mutex};
    button_count = std::clamp(count, 0, int(button_rows.size()));
    std::copy_n(rows, button_count, button_rows.begin());
    button_held = held;
}
bool ButtonsShown() {
    std::scoped_lock lock{buttons_mutex};
    return button_count > 0 && SpartanSettings::Get().eoh_button_display;
}
// An arrow of `size` around x, y: 0 up, then clockwise in eighths.
void WayArrow(float x, float y, int way, float size, ImU32 color) {
    const float a = float(way) * IM_PI / 4.0f, c = std::cos(a), s = std::sin(a);
    static constexpr float shape[][2] = {{0, -1}, {0.85f, -0.05f}, {0.3f, -0.05f}, {0.3f, 0.95f}, {-0.3f, 0.95f}, {-0.3f, -0.05f}, {-0.85f, -0.05f}};
    ImVec2 p[std::size(shape)];
    for (size_t i = 0; i < std::size(shape); ++i)
        p[i] = At(x + (shape[i][0] * c - shape[i][1] * s) * size, y + (shape[i][0] * s + shape[i][1] * c) * size);
    dl->AddConcavePolyFilled(p, int(std::size(shape)), color);
}
// A dark plate with a light edge. An edge of its own, not a dark box on a light one: older presses are see-through.
void Plate(float x, float y, float w, float h, float round) {
    dl->AddRectFilled(At(x + 1, y + 1), At(x + w - 1, y + h - 1), Rgb(0x29262c), (round - 1) * u);
    dl->AddRect(At(x + 1, y + 1), At(x + w - 1, y + h - 1), Rgb(0xeeeeee), (round - 1) * u, 0, 2.0f * u);
}
// One thing held, at x and centred on y; `draw` false only measures. Returns its width.
float KeyCap(const char* text, float x, float y, bool draw) {
    const float w = std::max(40.0f, Width(text, 22.0f) + 20.0f);
    if (draw) {
        Plate(x, y - 20, w, 40, 9.0f);
        Text(text, x + w * 0.5f, y, 22.0f, Rgb(0xffffff), 0.5f);
    }
    return w;
}
float HeldKey(int source, float x, float y, bool draw) {
    constexpr int mouse = 0x10000; // runtime_pad.c, in the order of kMouseNames
    const ButtonPictures::Label label = ButtonPictures::FromSource(
        source >= mouse ? (source - mouse < int(std::size(kMouseNames)) ? kMouseNames[source - mouse] : "") : KeyName(SDL_Scancode(source)));
    using Label = ButtonPictures::Label;
    if (label.kind == Label::Arrow) {
        if (draw) {
            KeyCap("", x, y, true);
            WayArrow(x + 20, y, label.value * 2, 11.0f, Rgb(0xffffff));
        }
        return 40.0f;
    }
    if (label.kind != Label::Mouse) return KeyCap(label.text.c_str(), x, y, draw);
    if (draw) { // a mouse with the part in use yellow
        const ImU32 edge = Rgb(0xeeeeee), lit = Rgb(0xfff588);
        const int part = label.value;
        const bool side = part == Label::Back || part == Label::Forward, wheel = part == Label::WheelUp || part == Label::WheelDown;
        Plate(x + 7, y - 20, 26, 40, 13.0f);
        if (part == Label::LeftButton) dl->AddRectFilled(At(x + 9, y - 18), At(x + 19, y - 2), lit, 11.0f * u, ImDrawFlags_RoundCornersTopLeft);
        if (part == Label::RightButton) dl->AddRectFilled(At(x + 21, y - 18), At(x + 31, y - 2), lit, 11.0f * u, ImDrawFlags_RoundCornersTopRight);
        Box(x + 9, y - 2, 22, 2, edge);
        if (part == Label::Middle || wheel) Box(x + 17, y - 14, 6, 10, lit, 3.0f);
        else Box(x + 19, y - 18, 2, 16, edge);
        if (wheel) WayArrow(x + 20, y + 9, part == Label::WheelUp ? 0 : 4, 7.0f, lit);
        if (side) Box(x + 2, part == Label::Forward ? y - 13 : y + 1, 9, 12, lit, 3.0f);
    }
    return 40.0f;
}
float HeldButton(u32 bit, float x, float y, bool draw) {
    static constexpr std::pair<u32, int> faces[] = {{0x4000, 0}, {0x2000, 1}, {0x8000, 2}, {0x1000, 3}};
    for (const auto& [button, face] : faces) {
        if (bit != button) continue;
        if (draw) {
            dl->AddCircleFilled(At(x + 20, y), 19.5f * u, Rgb(0x29262c));
            dl->AddCircle(At(x + 20, y), 19.5f * u, Rgb(0xeeeeee), 0, 2.0f * u);
            FaceIcon(face, x, y, true);
        }
        return 40.0f;
    }
    static constexpr std::pair<u32, int> ways[] = {{0x10, 0}, {0x20, 1}, {0x40, 2}, {0x80, 3}};
    for (const auto& [button, way] : ways) {
        if (bit != button) continue;
        if (draw) { // the direction buttons, one of them lit
            for (int i = 0; i < 4; ++i) {
                const float dx = i == 1 ? 13.0f : i == 3 ? -13.0f : 0.0f, dy = i == 2 ? 13.0f : i == 0 ? -13.0f : 0.0f;
                Box(x + 20 + dx - 6.5f, y + dy - 6.5f, 13, 13, Rgb(i == way ? 0xffffff : 0x6d6874), 2.0f);
            }
            Box(x + 13.5f, y - 6.5f, 13, 13, Rgb(0x6d6874));
        }
        return 40.0f;
    }
    if (bit == 0x100000) { // the touchpad, as the game's own picture of it
        if (draw) Plate(x, y - 17, 56, 34, 6.0f);
        return 56.0f;
    }
    static constexpr std::tuple<u32, const char*, const char*> names[] = {
        {0x400, "L1", "LB"}, {0x800, "R1", "RB"}, {0x100, "L2", "LT"}, {0x200, "R2", "RT"}, {0x2, "L3", "LS"}, {0x4, "R3", "RS"}};
    for (const auto& [button, name, xbox] : names)
        if (bit == button) return KeyCap(Xbox() ? xbox : name, x, y, draw);
    return 0.0f;
}
// A press: the way of the stick, then all that was held, with a plus between.
float HeldRow(const EohHeld& held, float x, float y, bool draw) {
    static constexpr u32 order[] = {0x400, 0x800, 0x100, 0x200, 0x2, 0x4, 0x10, 0x20, 0x40, 0x80, 0x1000, 0x2000, 0x4000, 0x8000, 0x100000};
    const float from = x;
    if (held.way) {
        if (draw) WayArrow(x + 15, y, held.way - 1, 15.0f, Rgb(0xffffff));
        x += 42.0f;
    }
    bool first = true;
    const auto plus = [&] {
        if (!first) {
            if (draw) {
                Box(x + 6, y - 1.5f, 13, 3, Rgb(0xffffff));
                Box(x + 11, y - 6.5f, 3, 13, Rgb(0xffffff));
            }
            x += 25.0f;
        }
        first = false;
    };
    for (int i = 0; i < std::min<int>(held.keys, EOH_HELD_KEYS); ++i) plus(), x += HeldKey(held.key[i], x, y, draw);
    for (const u32 bit : order)
        if (held.buttons & bit) plus(), x += HeldButton(bit, x, y, draw);
    return x - from;
}
void DrawButtons() {
    std::scoped_lock lock{buttons_mutex};
    Stage("##eoh_buttons");
    fade = 1.0f;
    constexpr float left = 896.0f, most = 1450.0f, y = 990.0f, gap = 40.0f;
    float x = left, right = left;
    int fits = 0;
    for (; fits < button_count; ++fits) {
        const float w = HeldRow(button_rows[fits], 0, 0, false);
        if (fits && x + w > most) break;
        right = x + w, x += w + gap;
    }
    Shape({{left - 16, y - 36}, {right + 28, y - 36}, {right + 16, y + 36}, {left - 28, y + 36}}, Rgb(0x0b0716, 0.72f));
    x = left;
    for (int i = 0; i < fits; ++i) {
        fade = i ? std::max(0.45f, 0.85f - 0.1f * float(i)) : 1.0f;
        const float w = HeldRow(button_rows[i], x, y, true);
        if (!i && button_held) Box(x, y + 25, w, 4, Rgb(0xfff588), 2.0f);
        fade = 1.0f;
        if (i + 1 < fits) Box(x + w + gap * 0.5f - 1, y - 18, 2, 36, Rgb(0xffffff, 0.25f));
        x += w + gap;
    }
    ImGui::End();
}

// Before each frame (render thread, imgui_mutex held): the font, and the pictures asked for.
void Update() {
    LoadLetters();
    if (menu_open || closing) {
        MakePicture("ribbon_top");
        MakePicture("ribbon_low");
        MakePicture("eyes");
        MakePicture(std::string("head_") + kPageNames[page]);
    }
    for (const std::string& name : wanted) MakePicture(name);
    wanted.clear();
}

} // namespace EohMenu
