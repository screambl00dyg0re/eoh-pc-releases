// SPDX-License-Identifier: GPL-2.0-or-later
#include "spartanport_mouse_buttons.h"
#include "spartanport_settings.h"
#include "spartanport_orbs.h"
#include "spartanport_graphics.h"
#include "spartanport_ui_language.h"
#include "../spartanportgpu.h"
#include "../../src/graphics_hook.h"
#include "../../src/pad_defaults.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <numeric>
#include <string>
#include <string_view>
#include <vector>

namespace SpartanSettings {

namespace {

constexpr const char* GlyphStyles[] = {"off", "xbox", "nintendo", "keyboard", "auto"};

const char* Path() {
    const char* env = std::getenv("SPARTAN_CONFIG");
    return env && env[0] ? env : "spartanport.ini";
}

float Clamp(float v, float lo, float hi) {
    return std::clamp(v, lo, hi);
}

bool EqualsIgnoreCase(std::string_view a, std::string_view b) {
    const size_t start = a.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) return b.empty();
    const size_t end = a.find_last_not_of(" \t\r\n");
    a = a.substr(start, end - start + 1);
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

std::mutex button_maps_mutex;
ButtonMaps button_maps;
std::atomic<unsigned> button_maps_version{1};

void Set(Values& v, const std::string& key, const std::string& value) {
    if (key == "pad_map" || key == "key_map" || key == "mouse_buttons") {
        std::scoped_lock lock{button_maps_mutex};
        (key == "pad_map" ? button_maps.pad : key == "key_map" ? button_maps.keys : button_maps.mouse) = value;
        ++button_maps_version;
        return;
    }
    const float f = float(std::atof(value.c_str()));
    const int i = std::atoi(value.c_str());
    static const char* const overlay_keys[] = {"overlay_fps", "overlay_frametime", "overlay_upscaler",
                                               "overlay_gpu", "overlay_cpu", "overlay_ram", "overlay_vram"};
    for (unsigned item = 0; item < 7; ++item) {
        if (key == overlay_keys[item]) {
            const unsigned bit = 1u << item;
            v.overlay_items = i ? (v.overlay_items | bit) : (v.overlay_items & ~bit);
            return;
        }
    }
    if (key == "monitor") {
        v.monitor = SpartanGraphics::ParseMonitor(value);
    } else if (key == "hdr") {
        v.hdr = i != 0;
    } else if (key == "overlay_scale") {
        v.overlay_scale = std::clamp(i, 50, 300);
        return;
    }
    if (key == "overlay_corner") {
        v.overlay_corner = i >= 0 && i <= 3 ? i : 1;
        return;
    }
    if (key == "overlay_opacity") {
        v.overlay_opacity = std::clamp(i, 0, 100);
        return;
    }
    if (key == "overlay_layout") {
        v.overlay_layout = i == 1 ? 1 : 0;
        return;
    }
    if (key == "menu_tab") {
        v.menu_tab = i >= 0 && i <= 5 ? i : 0; // Eyes of Heaven has six tabs, the other menu five
        return;
    }
    if (key == "menu_size") {
        v.menu_size = std::clamp(i, 75, 150);
        return;
    }
    if (key == "ui_language") {
        // A code ("pt"); empty or unknown: the launcher's language.
        const int index = SpartanUi::FindLanguage(value);
        v.ui_language = value.empty() || (index == 0 && value != "en") ? -1 : index;
        return;
    }
    if (key == "eoh_game_language") { // unknown: Windows'
        v.eoh_game_language = 0;
        for (int l = 1; l < EohGameLanguageCount; ++l)
            if (value == EohGameLanguages[l].key) v.eoh_game_language = l;
        return;
    }
    const char* cheat_keys[] = {"cheat_health", "cheat_magic", "cheat_item", "cheat_rage", "cheat_orbs",
                                "cheat_very_hard", "cheat_double_jumps"};
    for (unsigned cheat = 0; cheat < SPARTAN_CHEAT_COUNT; ++cheat) {
        if (key == cheat_keys[cheat]) {
            v.cheats[cheat] = i != 0;
            return;
        }
    }
    if (key == "upscaler") {
        v.upscaler = UpscalerOff;
        for (int u = 0; u < UpscalerCount; ++u) {
            if (value == UpscalerName(u)) {
                v.upscaler = u;
            }
        }
    } else if (key == "preset") {
        v.preset = std::clamp(i, 0, PresetCount - 1);
    } else if (key == "frame_generation") {
        if (value != "fsr" && value != "off") {
            std::printf("FG: invalid frame_generation=%s, off\n", value.c_str());
        }
        v.frame_generation = value == "fsr" ? 1 : 0;
    } else if (key == "frame_generation_frames") {
        v.frame_generation_frames = 1;
    } else if (key == "sharpen") {
        v.sharpen = i != 0;
    } else if (key == "sharpness") {
        v.sharpness = Clamp(f, 0.0f, 2.0f);
    } else if (key == "jitter") {
        v.jitter = i != 0;
    } else if (key == "reactive") {
        v.reactive = i != 0;
    } else if (key == "object_motion") {
        v.object_motion = i != 0;
    } else if (key == "reactive_scale") {
        v.reactive_scale = Clamp(f, 0.0f, 16.0f);
    } else if (key == "reactive_threshold") {
        v.reactive_threshold = Clamp(f, 0.0f, 1.0f);
    } else if (key == "reactive_max") {
        v.reactive_max = Clamp(f, 0.0f, 1.0f);
    } else if (key == "debug_view") {
        v.debug_view = std::clamp(i, 0, DebugViewCount - 1);
    } else if (key == "show_fps") {
        v.show_fps = i != 0;
    } else if (key == "display_mode") {
        v.display_mode = SpartanGraphics::ParseDisplayMode(value);
    } else if (key == "vsync") {
        v.vsync = i != 0;
    } else if (key == "dlss") {
        // An older ini's on/off; a later antialiasing= line (Save writes it after) wins.
        v.dlss = i != 0;
        if (v.dlss) {
            v.eoh_aa = EohAaDlss;
        } else if (v.eoh_aa == EohAaDlss) {
            v.eoh_aa = EohAaOff;
        }
    } else if (key == "antialiasing") {
        for (int a = 0; a < EohAaCount; ++a) {
            if (value == EohAaKeys[a]) v.eoh_aa = a;
        }
        v.dlss = v.eoh_aa == EohAaDlss;
    } else if (key == "fps_limit") {
        v.fps_limit = SpartanGraphics::ParseFpsLimit(i);
    } else if (key == "async_shaders") {
        v.async_shaders = i != 0;
    } else if (key == "fsr1") {
        // FSR 1 left the launcher and the in-game menu: a value saved by an older version has no
        // control left to turn it off, so it stays off.
        v.fsr1 = false;
    } else if (key == "rcas") {
        v.rcas = i != 0;
    } else if (key == "depth_of_field") {
        v.depth_of_field = i != 0;
    } else if (key == "rcas_strength") {
        v.rcas_strength = SpartanGraphics::ParseRcasStrength(value.empty() ? -1 : i);
    } else if (key == "frames_queued") {
        v.frames_queued = SpartanGraphics::ParseFramesQueued(value.empty() ? -1 : i);
    } else if (key == "render_resolution") {
        v.render_resolution = SpartanGraphics::ParseResolution(value);
    } else if (key == "engine_fps") {
        v.engine_fps = SpartanGraphics::ParseEngineFps(i);
    } else if (key == "auto_safe_fps") {
        v.auto_safe_fps = value.empty() || i != 0;
    } else if (key == "deferred_readback") {
        v.deferred_readback = i != 0;
    } else if (key == "stale_readback") {
        v.stale_readback = i != 0;
    } else if (key == "anisotropy") {
        v.anisotropy = SpartanGraphics::ParseAnisotropy(i);
    } else if (key == "glyph_style") {
        v.glyph_style = 0;
        for (int style = 0; style < 5; ++style) if (value == GlyphStyles[style]) v.glyph_style = style;
    } else if (key == "vibration") {
        v.vibration = value.empty() ? 100 : std::clamp(i, 0, 100);
    } else if (key == "menu_confirm_swap") {
        v.menu_confirm_swap = (i != 0 || EqualsIgnoreCase(value, "1") ||
                               EqualsIgnoreCase(value, "circle") || EqualsIgnoreCase(value, "swapped") ||
                               EqualsIgnoreCase(value, "true") || EqualsIgnoreCase(value, "yes") ||
                               EqualsIgnoreCase(value, "on")) ? 1 : 0;
        v.menu_confirm_swap_explicit = true;
    } else if (key == "menu_confirm") {
        if (!v.menu_confirm_swap_explicit) {
            v.menu_confirm_swap = (EqualsIgnoreCase(value, "circle") || EqualsIgnoreCase(value, "swapped") ||
                                   EqualsIgnoreCase(value, "1") || EqualsIgnoreCase(value, "true") ||
                                   EqualsIgnoreCase(value, "yes") || EqualsIgnoreCase(value, "on") ||
                                   i == 1) ? 1 : 0;
        }
    } else if (key == "master_volume") {
        v.master_volume = value.empty() ? MasterVolumeDefault : std::clamp(i, MasterVolumeMin, MasterVolumeMax);
    } else if (key == "audio_channels") {
        v.audio_channels = ParseAudioChannels(value);
    } else if (key == "mouse_prompt_distance") {
        v.mouse_prompt_distance = value.empty() ? 48 : std::clamp(i, 16, 200);
    } else if (key == "mouse_lock") {
        v.mouse_lock = value.empty() || i != 0;
    } else if (key == "key_layout") {
        for (int layout = 0; layout < KEY_LAYOUT_COUNT; ++layout) {
            if (value == key_layout_names[layout]) v.key_layout = layout;
        }
    } else if (key == "mouse_camera_speed") {
        v.mouse_camera_speed = value.empty() ? 150 : std::clamp(i, 20, 300);
    } else if (key == "mouse_aim_style") {
        v.mouse_aim_style = std::clamp(i, 0, 1);
    } else if (key == "mouse_aim_sensitivity") {
        v.mouse_aim_sensitivity = value.empty() ? 100 : std::clamp(i, 10, 200);
    } else if (key == "restart_unconfirmed") {
        v.restart_unconfirmed = i != 0;
    } else if (key == "enemy_health_bar") {
        v.enemy_health_bar = i != 0;
    } else if (key == "auto_qte") {
        v.auto_qte = i != 0;
    } else if (key == "bloom") {
        v.bloom = i != 0;
    } else if (key == "motion_blur") {
        v.motion_blur = i != 0;
    } else if (key == "shadows") {
        v.shadows = i != 0;
    } else if (key == "texture_quality") {
        v.texture_quality = std::clamp(i, 0, TextureQualityCount - 1);
    } else if (key == "pause_game") {
        v.pause_game = i != 0;
    } else if (key == "eoh_60fps") {
        v.eoh_60fps = i != 0;
    } else if (key == "eoh_fast_menus") {
        v.eoh_fast_menus = i != 0;
    } else if (key == "eoh_online_60_only") {
        v.eoh_online_60_only = i != 0;
    } else if (key == "eoh_full_gauge") {
        v.eoh_full_gauge = i != 0;
    } else if (key == "eoh_always_finish") {  // test only: set by SPARTAN_EOH_SITUATION_TEST, never saved
        v.eoh_always_finish = i != 0;
    } else if (key == "eoh_skip_logos") {
        v.eoh_skip_logos = i != 0;
    } else if (key == "eoh_menu_sounds") {
        v.eoh_menu_sounds = i != 0;
    } else if (key == "eoh_discord") {
        v.eoh_discord = i != 0;
    } else if (key == "eoh_health_team") {
        v.eoh_health_team = i != 0;
    } else if (key == "eoh_health_other") {
        v.eoh_health_other = i != 0;
    } else if (key == "eoh_abilities_ready") {
        v.eoh_abilities_ready = i != 0;
    } else if (key == "eoh_full_gauge_other") {
        v.eoh_full_gauge_other = i != 0;
    } else if (key == "eoh_cpu_still") {
        v.eoh_cpu_still = std::clamp(i, 0, 3);
    } else if (key == "eoh_partner_still") {
        v.eoh_partner_still = std::clamp(i, 0, 1);
    } else if (key == "eoh_damage_display") {
        v.eoh_damage_display = i != 0;
    } else if (key == "eoh_button_display") {
        v.eoh_button_display = i != 0;
    } else if (key == "eoh_motion_blur") {
        v.eoh_motion_blur = std::clamp(i, 0, int(EohBlurCount) - 1);
    } else if (key == "eoh_render_size") {
        v.eoh_render_size = EohRenderSizeNative;
        for (int n = 0; n < EohRenderSizeCount; ++n) {
            if (value == EohRenderSizes[n].key) v.eoh_render_size = n;
        }
    } else if (key == "red_orb_multiplier") {
        v.red_orb_multiplier = SpartanOrbs::ClampMultiplier(f);
    } else if (key == "damage_dealt") {
        v.damage_dealt = SpartanOrbs::ClampMultiplier(f);
    } else if (key == "damage_taken") {
        v.damage_taken = SpartanOrbs::ClampMultiplier(f);
    } else if (key == "green_orb_multiplier") {
        v.green_orb_multiplier = SpartanOrbs::ClampMultiplier(f);
    } else if (key == "blue_orb_multiplier") {
        v.blue_orb_multiplier = SpartanOrbs::ClampMultiplier(f);
    } else if (key == "gold_orb_multiplier") {
        v.gold_orb_multiplier = SpartanOrbs::ClampMultiplier(f);
    } else if (key == "fsr4_auto_exposure") {
        v.fsr4_auto_exposure = i != 0;
    } else if (key == "fsr4_invert_jitter") {
        v.fsr4_invert_jitter = i != 0;
    } else if (key == "live_resolution") {
        v.live_resolution = value == "auto" ? -1 : std::clamp(i, 0, 1);
    } else if (key == "output_res") {
        for (int r = 0; r < OutputCount; ++r) {
            if (value == std::to_string(OutputWidths[r]) + "x" + std::to_string(OutputHeights[r])) {
                v.output_res = r;
            }
        }
    }
}

} // namespace

Values& Get() {
    static Values values;
    return values;
}

int EohGameLanguage() {
    if (const char* env = std::getenv("SPARTAN_LANGUAGE"); env && env[0]) return std::atoi(env); // runtime_services.c too
    const int chosen = Get().eoh_game_language;
    if (chosen > 0 && chosen < EohGameLanguageCount) return EohGameLanguages[chosen].console;
#ifdef _WIN32
    switch (PRIMARYLANGID(GetUserDefaultUILanguage())) {
    case LANG_FRENCH: return 2;
    case LANG_SPANISH: return 3;
    case LANG_ITALIAN: return 5;
    default: break;
    }
#endif
    return 1;
}

int DefaultUiLanguage() {
    if (const char* env = std::getenv("SPARTAN_UI_LANGUAGE"); env && env[0]) return SpartanUi::FindLanguage(env);
    for (const EohLanguage& language : EohGameLanguages)
        if (language.console && language.console == Get().startup_eoh_game_language) return SpartanUi::FindLanguage(language.key);
    return 0;
}

void Load() {
    auto& v = Get();
    v.menu_confirm_swap = 0;
    v.menu_confirm_swap_explicit = false;
    if (FILE* file = std::fopen(Path(), "r")) {
        char line[2048]; // pad_map / key_map lines can be long
        bool has_map = false, has_layout = false;
        while (std::fgets(line, sizeof(line), file)) {
            std::string text{line};
            text.erase(text.find_last_not_of(" \t\r\n") + 1);
            const auto eq = text.find('=');
            if (text.empty() || text[0] == '#' || eq == std::string::npos) {
                continue;
            }
            has_map |= text.starts_with("key_map=");
            has_layout |= text.starts_with("key_layout=");
            Set(v, text.substr(0, eq), text.substr(eq + 1));
        }
        std::fclose(file);
        if (has_map && !has_layout) v.key_layout = KEY_LAYOUT_CLASSIC; // saved before there were layouts
        std::printf("Settings: %s\n", Path());
    }
    // Environment overrides (scripts, A/B tests).
    if (const char* env = std::getenv("SPARTAN_UPSCALER")) {
        v.upscaler = UpscalerOff;
        for (int u = 0; u < UpscalerCount; ++u) {
            if (std::strcmp(env, UpscalerName(u)) == 0) v.upscaler = u;
        }
    }
    const std::pair<const char*, const char*> env_keys[] = {
        {"SPARTAN_FSR_SHARPNESS", "sharpness"},        {"SPARTAN_JITTER", "jitter"},
        {"SPARTAN_REACTIVE", "reactive"},              {"SPARTAN_REACTIVE_SCALE", "reactive_scale"},
        {"SPARTAN_REACTIVE_THRESHOLD", "reactive_threshold"}, {"SPARTAN_REACTIVE_MAX", "reactive_max"},
        {"SPARTAN_UPSCALE_PRESET", "preset"},            {"SPARTAN_OBJECT_MOTION", "object_motion"},
        {"SPARTAN_ASYNC_SHADERS", "async_shaders"},      {"SPARTAN_DEFERRED_READBACK", "deferred_readback"},
        {"SPARTAN_STALE_READBACK", "stale_readback"},     {"SPARTAN_FSR1", "fsr1"},
        {"SPARTAN_RCAS", "rcas"},                        {"SPARTAN_FRAMES_AHEAD", "frames_queued"},
        {"SPARTAN_ANISOTROPY", "anisotropy"},            {"SPARTAN_VIBRATION", "vibration"},
        {"SPARTAN_AUDIO_VOLUME", "master_volume"},       {"SPARTAN_AUDIO_CHANNELS", "audio_channels"},
        {"SPARTAN_MOUSE_PROMPT_DISTANCE", "mouse_prompt_distance"}, {"SPARTAN_MOUSE_LOCK", "mouse_lock"},
        {"SPARTAN_MOUSE_AIM_STYLE", "mouse_aim_style"}, {"SPARTAN_MOUSE_AIM_SENSITIVITY", "mouse_aim_sensitivity"},
        {"SPARTAN_AUTO_QTE", "auto_qte"},                {"SPARTAN_MOTION_BLUR", "motion_blur"},
        {"SPARTAN_DEPTH_OF_FIELD", "depth_of_field"},
        {"SPARTAN_MONITOR", "monitor"}, {"SPARTAN_HDR", "hdr"}, {"SPARTAN_DISPLAY_MODE", "display_mode"},
        {"SPARTAN_GLYPH_STYLE", "glyph_style"},     {"SPARTAN_AUTO_SAFE_FPS", "auto_safe_fps"},
        {"SPARTAN_EOH_AA", "antialiasing"},          {"SPARTAN_EOH_FAST_MENUS", "eoh_fast_menus"},
        {"SPARTAN_EOH_MOTION_BLUR", "eoh_motion_blur"}, {"SPARTAN_EOH_ONLINE_60_ONLY", "eoh_online_60_only"},
        {"SPARTAN_EOH_FULL_GAUGE", "eoh_full_gauge"},
        {"SPARTAN_EOH_SITUATION_TEST", "eoh_always_finish"}, {"SPARTAN_EOH_SKIP_LOGOS", "eoh_skip_logos"},
        {"SPARTAN_EOH_DISCORD", "eoh_discord"},
        {"SPARTAN_EOH_HEALTH_TEAM", "eoh_health_team"},
        {"SPARTAN_EOH_HEALTH_OTHER", "eoh_health_other"},
        {"SPARTAN_EOH_ABILITIES_READY", "eoh_abilities_ready"},
        {"SPARTAN_EOH_FULL_GAUGE_OTHER", "eoh_full_gauge_other"}, {"SPARTAN_EOH_CPU_STILL", "eoh_cpu_still"},
        {"SPARTAN_EOH_DAMAGE_DISPLAY", "eoh_damage_display"}, {"SPARTAN_EOH_BUTTON_DISPLAY", "eoh_button_display"},
        {"SPARTAN_EOH_PARTNER_STILL", "eoh_partner_still"},
        {"SPARTAN_PAD_MAP", "pad_map"},              {"SPARTAN_KEY_MAP", "key_map"},
        {"SPARTAN_MOUSE_BUTTONS", "mouse_buttons"},
        {"SPARTAN_KEY_LAYOUT", "key_layout"},        {"SPARTAN_MOUSE_CAMERA_SPEED", "mouse_camera_speed"},
    };
    for (const auto& [env, key] : env_keys) {
        if (const char* value = std::getenv(env); value && value[0]) {
            Set(v, key, value);
        }
    }
    // Menu confirm button environment overrides: primary SPARTAN_MENU_CONFIRM_SWAP takes
    // precedence over alias SPARTAN_MENU_CONFIRM.
    if (const char* env = std::getenv("SPARTAN_MENU_CONFIRM_SWAP"); env && env[0]) {
        v.menu_confirm_swap_explicit = false;
        Set(v, "menu_confirm_swap", env);
    } else if (const char* env = std::getenv("SPARTAN_MENU_CONFIRM"); env && env[0]) {
        v.menu_confirm_swap_explicit = false;
        Set(v, "menu_confirm", env);
    }
    v.startup_preset = v.preset;
    v.startup_upscaler = v.upscaler;
    v.startup_frame_generation = v.frame_generation;
    v.startup_object_motion = v.object_motion;
    v.startup_output_res = v.output_res;
    v.startup_live_resolution = v.live_resolution;
    v.startup_render_resolution = v.render_resolution;
    v.startup_dlss = v.dlss;
    v.startup_eoh_aa = v.eoh_aa;
    v.startup_monitor = v.monitor;
    v.startup_hdr = v.hdr;
    v.startup_glyph_style = v.glyph_style;
    const char* applied = std::getenv("SPARTAN_ENGINE_FPS");
    v.applied_engine_fps = applied && applied[0] ? SpartanGraphics::ParseEngineFps(std::atoi(applied))
                                                 : v.engine_fps.load();
    v.startup_deferred_readback = v.deferred_readback;
    v.startup_stale_readback = v.stale_readback;
    v.startup_anisotropy = v.anisotropy;
    v.startup_eoh_motion_blur = v.eoh_motion_blur;
    v.startup_eoh_game_language = EohGameLanguage();
}

// "update,repeat": the prompt kinds of a bit set, in src/qte_hook.h's SPARTAN_QTE_KIND_* order.
static std::string QteKinds(unsigned kinds) {
    static constexpr const char* names[] = {"update", "timed", "repeat", "charged", "circle"};
    std::string text;
    for (unsigned k = 0; k < std::size(names); ++k) {
        if (kinds >> k & 1) text += (text.empty() ? "" : ",") + std::string(names[k]);
    }
    return text;
}

int EngineFpsChosen() {
    const auto& v = Get();
    return std::min(v.engine_fps.load(), v.applied_engine_fps.load());
}

int EngineFpsNow() {
    const auto& v = Get();
    const int cap = v.auto_safe_fps ? v.engine_fps_cap.load() : 0;
    return cap > 0 ? std::min(EngineFpsChosen(), cap) : EngineFpsChosen();
}

void SyncEngineFps() {
    auto& v = Get();
    volatile float* fps = v.engine_fps_global.load();
    volatile int32_t* rounded = v.engine_fps_int_global.load();
    // 0 until the game's setter ran; 60 when no frame rate patch applied (nothing to change).
    if (!fps || !rounded || *fps <= 0.0f || v.applied_engine_fps <= 60) {
        return;
    }
    const int chosen = EngineFpsChosen(), now = EngineFpsNow();
    const float value = now == 60 ? 59.94f : float(now); // 59.94: the game's own constant
    // The QTE cap lowers the rate: one line when it starts, one if it lasts 20 s, one when it ends.
    static bool capped = false; // this thread only
    const bool capping = now < chosen;
    if (const unsigned held = v.engine_fps_cap_held.exchange(0); held && capped && capping) {
        std::printf("Engine FPS: QTE cap held 20 s, kinds: %s\n", QteKinds(held).c_str());
    }
    if (*fps == value && capping == capped) {
        return;
    }
    // The game's frame timing reads both every frame (rounded: int(fps + 0.5), as its setter).
    *fps = value;
    *rounded = int32_t(value + 0.5f);
    if (capping && !capped) {
        const int type = v.engine_fps_cap_qte_type;
        std::string kinds = QteKinds(v.engine_fps_cap_kinds);
        if (!kinds.empty()) kinds = ", kinds: " + kinds;
        if (type >= 0) kinds += ", prompt type " + std::to_string(type);
        std::printf("Engine FPS: %d during a QTE (was %d)%s\n", now, chosen, kinds.c_str());
    } else if (capped && !capping) {
        std::printf("Engine FPS: back to %d after the QTE\n", now);
    } else if (!capping) {
        std::printf("Engine FPS: %d\n", now);
    }
    capped = capping;
}

int CycleEngineFps() {
    auto& v = Get();
    if (!v.engine_fps_global || v.applied_engine_fps <= 60) {
        return 0;
    }
    // From the player's rate, not the QTE cap: the cap never reaches engine_fps.
    v.engine_fps = SpartanGraphics::NextEngineFps(EngineFpsChosen(), v.applied_engine_fps);
    Save();
    return v.engine_fps;
}

bool GraphicsNeedRestart() {
    const auto& v = Get();
    return v.render_resolution != v.startup_render_resolution ||
           v.monitor != v.startup_monitor || v.hdr != v.startup_hdr ||
           v.deferred_readback != v.startup_deferred_readback ||
           v.stale_readback != v.startup_stale_readback ||
           v.anisotropy != v.startup_anisotropy || v.glyph_style != v.startup_glyph_style ||
           // The launcher patches the render size of the preset (or none without an upscaler).
           v.preset != v.startup_preset ||
           (v.upscaler == UpscalerOff) != (v.startup_upscaler == UpscalerOff) ||
           (v.upscaler == UpscalerTaa) != (v.startup_upscaler == UpscalerTaa);
}

void ConfigureUpscalerSupport(bool fsr4, bool fsr411, const char* fsr411_problem) {
    auto& v = Get();
    v.fsr4_supported = fsr4;
    v.fsr411_supported = fsr411;
    const int requested = v.upscaler;
    if ((requested == UpscalerFsr4 && !v.fsr4_supported) ||
        (requested == UpscalerFsr411 && !v.fsr411_supported)) {
        static std::string problem;
        problem = requested == UpscalerFsr411 && fsr411_problem ? fsr411_problem :
            "GPU does not support the selected FSR 4 shaders; using FSR 3.1";
        v.fsr4_problem = problem.c_str();
        std::printf("Upscaler: %s unavailable: %s; falling back to FSR 3.1 before the first frame\n",
                    UpscalerName(requested), v.fsr4_problem.load());
        v.upscaler = UpscalerFsr3;
    }
}

bool FixedRenderSession() {
    const char* size = std::getenv("SPARTAN_RENDER_RES");
    return size && size[0];
}

int RenderPreset() {
    const auto& v = Get();
    return FixedRenderSession() ? v.startup_preset :
        v.upscaler == UpscalerTaa ? NativeAA : v.preset.load();
}

bool ResolutionNeedsRestart() {
    const auto& v = Get();
    // TAA needs the live path (native guest targets): run.sh selects it on restart.
    return FixedRenderSession() &&
        (v.preset != v.startup_preset || v.output_res != v.startup_output_res ||
         (v.upscaler == UpscalerOff) != (v.startup_upscaler == UpscalerOff) ||
         (v.upscaler == UpscalerTaa) != (v.startup_upscaler == UpscalerTaa));
}

void Save() {
    static std::mutex mutex; // the menu and the pad thread (CycleEngineFps)
    std::scoped_lock lock{mutex};
    const auto& v = Get();
    // The first save of a launch keeps the file as it was at start in spartanport.ini.bak, so a
    // bad change can be undone by hand (rename it back).
    static bool backed_up = false;
    if (!backed_up) {
        backed_up = true;
        std::error_code error;
        const std::filesystem::path path(Path()); // read as fopen reads it
        if (std::filesystem::exists(path, error)) {
            std::filesystem::path backup = path;
            backup += ".bak";
            std::filesystem::copy_file(path, backup, std::filesystem::copy_options::overwrite_existing, error);
        }
    }
    FILE* file = std::fopen(Path(), "w");
    if (!file) {
        std::printf("Settings: cannot write %s\n", Path());
        return;
    }
    std::fprintf(file,
                 "# spartanport settings (in-game menu: F1 / R3+L2)\n"
                 "upscaler=%s\npreset=%d\nsharpen=%d\nsharpness=%.2f\njitter=%d\n"
                 "reactive=%d\nobject_motion=%d\nreactive_scale=%.2f\nreactive_threshold=%.2f\nreactive_max=%.2f\n"
                 "debug_view=%d\nshow_fps=%d\nfsr4_auto_exposure=%d\nfsr4_invert_jitter=%d\n",
                 UpscalerName(v.upscaler), v.preset.load(), int(v.sharpen.load()),
                 v.sharpness.load(), int(v.jitter.load()), int(v.reactive.load()),
                 int(v.object_motion.load()),
                 v.reactive_scale.load(), v.reactive_threshold.load(), v.reactive_max.load(),
                 v.debug_view.load(), int(v.show_fps.load()),
                 int(v.fsr4_auto_exposure.load()), int(v.fsr4_invert_jitter.load()));
    std::fprintf(file, "frame_generation=%s\nframe_generation_frames=%d\n",
                 v.frame_generation == 1 ? "fsr" : "off",
                 v.frame_generation_frames.load());
    std::fprintf(file, "output_res=%dx%d\n", OutputWidths[v.output_res], OutputHeights[v.output_res]);
    std::fprintf(file, "red_orb_multiplier=%.3f\n", v.red_orb_multiplier.load());
    std::fprintf(file, "damage_dealt=%.3f\n", v.damage_dealt.load());
    std::fprintf(file, "damage_taken=%.3f\n", v.damage_taken.load());
    std::fprintf(file, "green_orb_multiplier=%.3f\n", v.green_orb_multiplier.load());
    std::fprintf(file, "blue_orb_multiplier=%.3f\n", v.blue_orb_multiplier.load());
    std::fprintf(file, "gold_orb_multiplier=%.3f\n", v.gold_orb_multiplier.load());
    std::fprintf(file, "cheat_health=%d\ncheat_magic=%d\ncheat_item=%d\ncheat_rage=%d\ncheat_orbs=%d\n"
                       "cheat_very_hard=%d\ncheat_double_jumps=%d\n",
                 int(v.cheats[0].load()), int(v.cheats[1].load()), int(v.cheats[2].load()),
                 int(v.cheats[3].load()), int(v.cheats[4].load()),
                 int(v.cheats[5].load()), int(v.cheats[6].load()));
    const int language = v.ui_language;
    std::fprintf(file, "ui_language=%s\n",
                 language >= 0 && language < SpartanUi::LanguageCount ? SpartanUi::Languages[language].code.data() : "");
    std::fprintf(file, "eoh_game_language=%s\n",
                 EohGameLanguages[std::clamp(v.eoh_game_language.load(), 0, EohGameLanguageCount - 1)].key);
    std::fprintf(file, "enemy_health_bar=%d\n", int(v.enemy_health_bar.load()));
    std::fprintf(file, "auto_qte=%d\n", int(v.auto_qte.load()));
    std::fprintf(file, "bloom=%d\n", int(v.bloom.load()));
    std::fprintf(file, "motion_blur=%d\n", int(v.motion_blur.load()));
    std::fprintf(file, "texture_quality=%d\n", v.texture_quality.load());
    std::fprintf(file, "shadows=%d\n", int(v.shadows.load()));
    std::fprintf(file, "pause_game=%d\n", int(v.pause_game.load()));
    std::fprintf(file, "eoh_60fps=%d\n", int(v.eoh_60fps.load()));
    std::fprintf(file, "eoh_fast_menus=%d\n", int(v.eoh_fast_menus.load()));
    std::fprintf(file, "eoh_online_60_only=%d\n", int(v.eoh_online_60_only.load()));
    std::fprintf(file, "eoh_motion_blur=%d\n", v.eoh_motion_blur.load());
    std::fprintf(file, "eoh_full_gauge=%d\n", int(v.eoh_full_gauge.load()));
    std::fprintf(file, "eoh_skip_logos=%d\n", int(v.eoh_skip_logos.load()));
    std::fprintf(file, "eoh_menu_sounds=%d\n", int(v.eoh_menu_sounds.load()));
    std::fprintf(file, "eoh_discord=%d\n", int(v.eoh_discord.load()));
    std::fprintf(file, "eoh_health_team=%d\n", int(v.eoh_health_team.load()));
    std::fprintf(file, "eoh_health_other=%d\n", int(v.eoh_health_other.load()));
    std::fprintf(file, "eoh_full_gauge_other=%d\neoh_cpu_still=%d\n", int(v.eoh_full_gauge_other.load()),
                 int(v.eoh_cpu_still.load()));
    std::fprintf(file, "eoh_partner_still=%d\n", int(v.eoh_partner_still.load()));
    std::fprintf(file, "eoh_damage_display=%d\n", int(v.eoh_damage_display.load()));
    std::fprintf(file, "eoh_button_display=%d\n", int(v.eoh_button_display.load()));
    std::fprintf(file, "eoh_abilities_ready=%d\n", int(v.eoh_abilities_ready.load()));
    std::fprintf(file, "eoh_render_size=%s\n",
                 EohRenderSizes[std::clamp(v.eoh_render_size.load(), 0, EohRenderSizeCount - 1)].key);
    std::fprintf(file,
                 "overlay_fps=%d\noverlay_frametime=%d\noverlay_upscaler=%d\noverlay_gpu=%d\n"
                 "overlay_cpu=%d\noverlay_ram=%d\noverlay_vram=%d\noverlay_scale=%d\noverlay_corner=%d\n"
                 "overlay_opacity=%d\noverlay_layout=%d\nmenu_tab=%d\nmenu_size=%d\n",
                 int(v.overlay_items >> 0 & 1), int(v.overlay_items >> 1 & 1), int(v.overlay_items >> 2 & 1),
                 int(v.overlay_items >> 3 & 1), int(v.overlay_items >> 4 & 1), int(v.overlay_items >> 5 & 1),
                 int(v.overlay_items >> 6 & 1), v.overlay_scale.load(), v.overlay_corner.load(),
                 v.overlay_opacity.load(), v.overlay_layout.load(), v.menu_tab.load(), v.menu_size.load());
    const std::vector<std::string> resolution_names = SpartanGraphics::ResolutionNames();
    std::fprintf(file,
                 "display_mode=%s\nvsync=%d\nfps_limit=%d\nasync_shaders=%d\n"
                 "fsr1=%d\nrcas=%d\nrcas_strength=%d\nframes_queued=%d\n"
                 "render_resolution=%s\nengine_fps=%d\ndeferred_readback=%d\nstale_readback=%d\n"
                 "restart_unconfirmed=%d\n",
                 SpartanGraphics::DisplayModeKeys[std::clamp(v.display_mode.load(), 0, 2)].data(),
                 int(v.vsync.load()), v.fps_limit.load(), int(v.async_shaders.load()),
                 int(v.fsr1.load()), int(v.rcas.load()), v.rcas_strength.load(), v.frames_queued.load(),
                 resolution_names[std::clamp(v.render_resolution.load(), 0, int(resolution_names.size()) - 1)].c_str(),
                 v.engine_fps.load(), int(v.deferred_readback.load()), int(v.stale_readback.load()),
                 int(v.restart_unconfirmed.load()));
    std::fprintf(file, "auto_safe_fps=%d\n", int(v.auto_safe_fps.load()));
    std::fprintf(file, "dlss=%d\n", int(v.dlss.load()));
    std::fprintf(file, "antialiasing=%s\n", EohAaKeys[std::clamp(v.eoh_aa.load(), 0, EohAaCount - 1)]);
    std::fprintf(file, "anisotropy=%d\nvibration=%d\nmenu_confirm_swap=%d\nmouse_prompt_distance=%d\nmouse_lock=%d\nmouse_aim_style=%d\n"
                       "mouse_aim_sensitivity=%d\n",
                 v.anisotropy.load(), v.vibration.load(), v.menu_confirm_swap.load(), v.mouse_prompt_distance.load(), int(v.mouse_lock.load()),
                 v.mouse_aim_style.load(), v.mouse_aim_sensitivity.load());
    std::fprintf(file, "depth_of_field=%d\n", int(v.depth_of_field.load()));
    std::fprintf(file, "master_volume=%d\naudio_channels=%s\n", v.master_volume.load(),
                 AudioChannelKeys[std::clamp(v.audio_channels.load(), 0, AudioChannelsCount - 1)].data());
    // Read by run.sh at start.
    std::fprintf(file, "live_resolution=%s\n", v.live_resolution < 0 ? "auto"
                                                  : v.live_resolution ? "1" : "0");
    std::fprintf(file, "monitor=%s\nhdr=%d\n", v.monitor < 0 ? "" : std::to_string(v.monitor.load()).c_str(),
                 int(v.hdr.load()));
    std::fprintf(file, "glyph_style=%s\n", GlyphStyles[std::clamp(v.glyph_style.load(), 0, 4)]);
    const ButtonMaps maps = GetButtonMaps();
    std::fprintf(file, "key_layout=%s\nmouse_camera_speed=%d\n",
                 key_layout_names[std::clamp(v.key_layout.load(), 0, KEY_LAYOUT_COUNT - 1)], v.mouse_camera_speed.load());
    std::fprintf(file, "pad_map=%s\nkey_map=%s\nmouse_buttons=%s\n", maps.pad.c_str(), maps.keys.c_str(), maps.mouse.c_str());
    std::fclose(file);
}

ButtonMaps GetButtonMaps() {
    std::scoped_lock lock{button_maps_mutex};
    return button_maps;
}

void SetButtonMaps(const ButtonMaps& maps) {
    std::scoped_lock lock{button_maps_mutex};
    button_maps = maps;
    ++button_maps_version;
}

const char* KeyLayoutMap() {
    return key_layouts[std::clamp(Get().key_layout.load(std::memory_order_relaxed), 0, KEY_LAYOUT_COUNT - 1)];
}

const char* MouseButtonsDefault() {
    return mouse_buttons_defaults[std::clamp(Get().key_layout.load(std::memory_order_relaxed), 0, KEY_LAYOUT_COUNT - 1)];
}

std::string MouseButtonsText() {
    const ButtonMaps maps = GetButtonMaps();
    return maps.mouse.empty() ? MouseButtonsDefault() : maps.mouse;
}

std::string WholeKeyMap() {
    std::string map = KeyLayoutMap();
    for (const std::string& more : {GetButtonMaps().keys, MouseButtons::KeyMap(MouseButtons::Parse(MouseButtonsText()))}) {
        if (!map.empty() && !more.empty()) map += ',';
        map += more;
    }
    return map;
}

unsigned ButtonMapsVersion() {
    return button_maps_version.load(std::memory_order_acquire);
}

float PresetScale(int preset) {
    static constexpr float scales[PresetCount] = {1.0f, 1.5f, 1.7f, 2.0f, 3.0f, 1.3f};
    return scales[std::clamp(preset, 0, PresetCount - 1)];
}

std::pair<int, int> UpscaleRenderSize(int preset, int width, int height) {
    const double scale = PresetScale(preset);
    const auto even = [](double value) { return int(std::round(value / 2.0) * 2.0); };
    const int w = std::clamp(even(width / scale), 640, 7680), h = std::clamp(even(height / scale), 360, 4320);
    if ((w == width && h == height) || (w == 1920 && h == 1080)) return {w - 2, h - 2};
    return {w, h};
}

const char* PresetName(int preset) {
    static constexpr const char* names[PresetCount] = {"Native AA", "Quality", "Balanced",
                                                       "Performance", "Ultra Performance",
                                                       "Ultra Quality"};
    return names[std::clamp(preset, 0, PresetCount - 1)];
}

const char* UpscalerName(int upscaler) {
    static constexpr const char* names[UpscalerCount] = {"off", "fsr3", "fsr4", "fsr411", "taa"};
    return names[std::clamp(upscaler, 0, UpscalerCount - 1)];
}

} // namespace SpartanSettings

extern "C" int spartanportgpu_enemy_health_bar(int toggle) {
    auto& v = SpartanSettings::Get();
    if (!v.actor_watch_supported.load()) return 2;
    if (toggle) {
        v.enemy_health_bar = !v.enemy_health_bar.load();
        SpartanSettings::Save();
    }
    return v.enemy_health_bar.load();
}

/// Options > Graphics (src/graphics_hook.h): the byte each hook reads, by SPARTAN_GRAPHICS_* id.
static std::atomic<bool>* GraphicsToggle(unsigned id) {
    auto& v = SpartanSettings::Get();
    return id == SPARTAN_GRAPHICS_BLOOM ? &v.bloom
         : id == SPARTAN_GRAPHICS_MOTION_BLUR ? &v.motion_blur
         : id == SPARTAN_GRAPHICS_SHADOWS ? &v.shadows : nullptr;
}

extern "C" uintptr_t spartanport_graphics_flag(unsigned id) {
    static_assert(sizeof(std::atomic<bool>) == 1 && std::atomic<bool>::is_always_lock_free);
    return reinterpret_cast<uintptr_t>(GraphicsToggle(id));
}

extern "C" void spartanport_graphics_status(unsigned id) {
    if (GraphicsToggle(id)) SpartanSettings::Get().graphics_supported.fetch_or(1u << id);
}

extern "C" void spartanportgpu_engine_fps_cap(int fps) {
    SpartanSettings::Get().engine_fps_cap.store(fps > 0 ? fps : 0, std::memory_order_relaxed);
}

extern "C" void spartanportgpu_engine_fps_cap_qte(unsigned kinds, int type) {
    auto& v = SpartanSettings::Get();
    v.engine_fps_cap_kinds.store(kinds, std::memory_order_relaxed);
    v.engine_fps_cap_qte_type.store(type, std::memory_order_relaxed);
}

extern "C" void spartanportgpu_engine_fps_cap_held(unsigned kinds) {
    SpartanSettings::Get().engine_fps_cap_held.store(kinds, std::memory_order_relaxed);
}

extern "C" int spartanportgpu_menu_confirm_swap(void) {
    return SpartanSettings::Get().menu_confirm_swap.load(std::memory_order_relaxed);
}

extern "C" unsigned spartanportgpu_button_maps_version(void) {
    return SpartanSettings::ButtonMapsVersion();
}

extern "C" void spartanportgpu_button_maps(char* pad, size_t pad_size, char* keys, size_t keys_size) {
    const SpartanSettings::ButtonMaps maps = SpartanSettings::GetButtonMaps();
    std::snprintf(pad, pad_size, "%s", maps.pad.c_str());
    std::snprintf(keys, keys_size, "%s", SpartanSettings::WholeKeyMap().c_str());
}

extern "C" int spartanportgpu_mouse_camera(void) {
    const auto& v = SpartanSettings::Get();
    return v.key_layout.load(std::memory_order_relaxed) == KEY_LAYOUT_MOUSE
               ? v.mouse_camera_speed.load(std::memory_order_relaxed) : 0;
}

extern "C" int spartanportgpu_eoh_game_language(void) {
    return SpartanSettings::Get().startup_eoh_game_language;
}

extern "C" int spartanportgpu_eoh_60fps(void) {
    return SpartanSettings::Get().eoh_60fps ? 1 : 0;
}

// This launch's motion blur choice (SpartanSettings::EohMotionBlur), for the loader.
extern "C" int spartanportgpu_eoh_motion_blur(void) {
    return SpartanSettings::Get().startup_eoh_motion_blur;
}

extern "C" const volatile unsigned char* spartanportgpu_eoh_full_gauge_flag(void) {
    static_assert(sizeof(std::atomic<bool>) == 1, "the loader reads one byte");
    return reinterpret_cast<const volatile unsigned char*>(&SpartanSettings::Get().eoh_full_gauge);
}

extern "C" const volatile unsigned char* spartanportgpu_eoh_always_finish_flag(void) {
    return reinterpret_cast<const volatile unsigned char*>(&SpartanSettings::Get().eoh_always_finish);
}

extern "C" const volatile unsigned char* spartanportgpu_eoh_skip_logos_flag(void) {
    return reinterpret_cast<const volatile unsigned char*>(&SpartanSettings::Get().eoh_skip_logos);
}

// Eyes of Heaven mods: the folder and the archives this launch loaded (src/probe.c eoh_mods_install).
static std::mutex eoh_mods_mutex;
static std::string eoh_mods_dir, eoh_mods_loaded;
extern "C" void spartanportgpu_eoh_mods_report(const char* dir, const char* loaded) {
    std::lock_guard lock(eoh_mods_mutex);
    eoh_mods_dir = dir ? dir : "";
    eoh_mods_loaded = loaded ? loaded : "";
}
void SpartanSettings::EohMods(std::string& dir, std::string& loaded) {
    std::lock_guard lock(eoh_mods_mutex);
    dir = eoh_mods_dir, loaded = eoh_mods_loaded;
}

extern "C" const volatile unsigned char* spartanportgpu_eoh_health_team_flag(void) {
    return reinterpret_cast<const volatile unsigned char*>(&SpartanSettings::Get().eoh_health_team);
}

extern "C" const volatile unsigned char* spartanportgpu_eoh_health_other_flag(void) {
    return reinterpret_cast<const volatile unsigned char*>(&SpartanSettings::Get().eoh_health_other);
}

extern "C" const volatile unsigned char* spartanportgpu_eoh_full_gauge_other_flag(void) {
    return reinterpret_cast<const volatile unsigned char*>(&SpartanSettings::Get().eoh_full_gauge_other);
}

extern "C" const volatile unsigned char* spartanportgpu_eoh_cpu_still_flag(void) {
    return reinterpret_cast<const volatile unsigned char*>(&SpartanSettings::Get().eoh_cpu_still);
}

extern "C" const volatile unsigned char* spartanportgpu_eoh_partner_still_flag(void) {
    return reinterpret_cast<const volatile unsigned char*>(&SpartanSettings::Get().eoh_partner_still);
}

extern "C" const volatile unsigned char* spartanportgpu_eoh_damage_display_flag(void) {
    return reinterpret_cast<const volatile unsigned char*>(&SpartanSettings::Get().eoh_damage_display);
}

extern "C" const volatile unsigned char* spartanportgpu_eoh_button_display_flag(void) {
    return reinterpret_cast<const volatile unsigned char*>(&SpartanSettings::Get().eoh_button_display);
}

extern "C" const volatile unsigned char* spartanportgpu_eoh_abilities_ready_flag(void) {
    return reinterpret_cast<const volatile unsigned char*>(&SpartanSettings::Get().eoh_abilities_ready);
}

extern "C" int spartanportgpu_eoh_online_60_only(void) {
    return SpartanSettings::Get().eoh_online_60_only ? 1 : 0;
}
extern "C" unsigned spartanportgpu_eoh_gold_presses(void) { return SpartanSettings::Get().eoh_gold_presses.load(); }
extern "C" unsigned spartanportgpu_eoh_unlock_presses(void) { return SpartanSettings::Get().eoh_unlock_presses.load(); }
extern "C" void spartanportgpu_eoh_gold_shown(int gold) { SpartanSettings::Get().eoh_gold_now.store(gold); }

extern "C" const volatile unsigned char* spartanportgpu_eoh_discord_flag(void) {
    return reinterpret_cast<const volatile unsigned char*>(&SpartanSettings::Get().eoh_discord);
}

extern "C" void spartanportgpu_eoh_cheats_status(int supported) {
    SpartanSettings::Get().eoh_cheats_supported = supported != 0;
}

extern "C" const volatile unsigned char* spartanportgpu_eoh_fast_menus_flag(void) {
    static_assert(sizeof(std::atomic<bool>) == 1, "the loader reads one byte");
    return reinterpret_cast<const volatile unsigned char*>(&SpartanSettings::Get().eoh_fast_menus);
}

extern "C" int spartanportgpu_eoh_render_size(int* width, int* height) {
    const int n = std::clamp(SpartanSettings::Get().eoh_render_size.load(), 0, SpartanSettings::EohRenderSizeCount - 1);
    *width = SpartanSettings::EohRenderSizes[n].width;
    *height = SpartanSettings::EohRenderSizes[n].height;
    return n != SpartanSettings::EohRenderSizeNative;
}

extern "C" void spartanportgpu_eoh_render_size_status(int width, int height, int forced) {
    auto& v = SpartanSettings::Get();
    v.eoh_render_size_forced = forced != 0;
    v.eoh_render_width_applied = width;
    v.eoh_render_height_applied = height;
}

extern "C" void spartanportgpu_eoh_60fps_status(int applied, int forced) {
    auto& v = SpartanSettings::Get();
    v.eoh_60fps_forced = forced != 0;
    v.eoh_60fps_applied = applied ? 1 : 0;
}

extern "C" uint64_t spartanportgpu_native_setting(unsigned function) {
    auto& v = SpartanSettings::Get();
    const unsigned group = function & ~0xfu, index = function & 0xfu;
    const auto text = [](const char* value) { return reinterpret_cast<uint64_t>(value); };
    if ((function >= 0xfa4 && function <= 0xfaf) || (function >= 0xfb1 && function <= 0xfbd)) {
        if (function == 0xfb7) {
            v.glyph_style = 0;
            v.vibration = 100;
            v.mouse_aim_sensitivity = 100;
            v.mouse_aim_style = 0;
            v.mouse_prompt_distance = 48;
            v.mouse_lock = true;
            SpartanSettings::Save();
            return 0;
        }
        const unsigned row = function >= 0xfb8 ? function - 0xfb8 : function >= 0xfb1 ? function - 0xfb1
                           : function >= 0xfaa ? function - 0xfaa : function - 0xfa4;
        const int direction = function >= 0xfb8 ? 0 : function >= 0xfb1 ? 1 : function >= 0xfaa ? -1 : 0;
        if (direction) {
            if (row == 0) v.glyph_style = ((v.glyph_style < 4 ? v.glyph_style.load() : 0) + direction + 4) % 4;
            else if (row == 1) v.vibration = std::clamp(v.vibration + direction * 5, 0, 100);
            else if (row == 2) v.mouse_aim_sensitivity = std::clamp(v.mouse_aim_sensitivity + direction * 5, 10, 200);
            else if (row == 3) v.mouse_aim_style = !v.mouse_aim_style;
            else if (row == 4) v.mouse_prompt_distance = std::clamp(v.mouse_prompt_distance + direction * 4, 16, 200);
            else if (row == 5) v.mouse_lock = !v.mouse_lock;
            SpartanSettings::Save();
        }
        const char* language = std::getenv("SPARTAN_LANGUAGE");
        const bool pt = language && (std::strcmp(language, "7") == 0 || std::strcmp(language, "17") == 0
                                    || std::strncmp(language, "pt", 2) == 0 || std::strcmp(language, "br") == 0);
        std::string value;
        if (row == 0) {
            const char* names[] = {"PlayStation", "Xbox", "Nintendo", "Keyboard", pt ? "Automático" : "Automatic"};
            value = names[std::clamp(v.glyph_style.load(), 0, 4)];
        } else if (row == 1) value = std::to_string(v.vibration.load()) + "%";
        else if (row == 2) value = std::to_string(v.mouse_aim_sensitivity.load()) + "%";
        else if (row == 3) value = v.mouse_aim_style ? (pt ? "Absoluto" : "Absolute") : (pt ? "Relativo" : "Relative");
        else if (row == 4) value = std::to_string(v.mouse_prompt_distance.load()) + " px";
        else value = v.mouse_lock ? (pt ? "Ligado" : "On") : (pt ? "Desligado" : "Off");
        static thread_local std::string labels[6];
        const bool selected = direction || function >= 0xfb8;
        labels[row] = std::string(selected ? "[ArrowSelectionL]" : "[ArrowSpacer]") + value
                    + (selected ? "[ArrowSelectionR]" : "[ArrowSpacer]");
        return text(labels[row].c_str());
    }
    // Display menu, Upscaler (row 0) and Quality preset (row 1): value 0xf61/0xf62, left 0xf63/0xf64,
    // right 0xf65/0xf66, selected 0xf67/0xf68. Applied by Apply and Restart (GraphicsNeedRestart).
    if (function >= 0xf61 && function <= 0xf68) {
        using namespace SpartanSettings;
        const unsigned row = (function - 0xf61) % 2;
        const int direction = function >= 0xf67 ? 0 : function >= 0xf65 ? 1 : function >= 0xf63 ? -1 : 0;
        const char* language = std::getenv("SPARTAN_LANGUAGE");
        const bool pt = language && (std::strcmp(language, "7") == 0 || std::strcmp(language, "17") == 0
                                    || std::strncmp(language, "pt", 2) == 0 || std::strcmp(language, "br") == 0);
        const auto cycle = [&](const std::vector<int>& values, int current) {
            const auto found = std::find(values.begin(), values.end(), current);
            const int pos = found == values.end() ? 0 : int(found - values.begin());
            return values[(pos + direction + int(values.size())) % values.size()];
        };
        // The launcher's order (options.rs UPSCALERS, PRESETS).
#ifdef _WIN32
        const std::vector<int> upscalers{UpscalerOff, UpscalerFsr3, UpscalerFsr4, UpscalerFsr411, UpscalerTaa};
#else
        const std::vector<int> upscalers{UpscalerOff, UpscalerFsr3, UpscalerFsr4, UpscalerTaa};
#endif
        const std::vector<int> presets{NativeAA, UltraQuality, Quality, Balanced, Performance, UltraPerformance};
        if (direction) {
            if (row == 0) v.upscaler = cycle(upscalers, v.upscaler);
            else v.preset = cycle(presets, v.preset);
            SpartanSettings::Save();
        }
        std::string value;
        if (row == 0) {
            const int u = v.upscaler;
            value = u == UpscalerOff ? (pt ? "Desligado" : "Off") : u == UpscalerFsr3 ? "FSR 3.1"
                  : u == UpscalerFsr4 ? "FSR 4" : u == UpscalerFsr411 ? "FSR 4.1" : u == UpscalerTaa ? "TAA" : UpscalerName(u);
            if ((u == UpscalerFsr4 && !v.fsr4_supported) || (u == UpscalerFsr411 && !v.fsr411_supported)) value += pt ? " (indisponível)" : " (unavailable)";
        } else {
            // The name only: the row has no room for the render size (the Insert menu shows it).
            // The launcher's Portuguese names (spartanport_lang.py), in Preset order.
            static constexpr const char* br[PresetCount] = {"AA nativo", "Qualidade", "Equilibrado",
                                                            "Desempenho", "Desempenho máximo",
                                                            "Qualidade ultra"};
            value = pt ? br[std::clamp(v.preset.load(), 0, PresetCount - 1)] : PresetName(v.preset);
        }
        const bool selected = function >= 0xf63;
        static thread_local std::string labels[2];
        labels[row] = std::string(selected ? "[ArrowSelectionL]" : "[ArrowSpacer]") + value
                    + (selected ? "[ArrowSelectionR]" : "[ArrowSpacer]");
        return text(labels[row].c_str());
    }
    // Display menu, Frame Generation: value 0xf69, left 0xf6a, right 0xf6b, selected 0xf6c. One row
    // for mode and frame count (the hook has no four more ids in a row for a second one).
    // AMD FSR applies at once.
    if (function >= 0xf69 && function <= 0xf6c) {
        const int direction = function == 0xf6a ? -1 : function == 0xf6b ? 1 : 0;
        const char* language = std::getenv("SPARTAN_LANGUAGE");
        const bool pt = language && (std::strcmp(language, "7") == 0 || std::strcmp(language, "17") == 0
                                    || std::strncmp(language, "pt", 2) == 0 || std::strcmp(language, "br") == 0);
        static constexpr std::pair<int, int> choices[] = {{0, 1}, {1, 1}};
        constexpr int count = int(std::size(choices));
        int pos = 0;
        for (int i = 0; i < count; ++i) {
            if (choices[i].first == v.frame_generation) {
                pos = i;
            }
        }
        if (direction) {
            pos = (pos + direction + count) % count;
            v.frame_generation = choices[pos].first;
            v.frame_generation_frames = choices[pos].second;
            SpartanSettings::Save();
        }
        const auto [mode, frames] = choices[pos];
        std::string value = mode == 0 ? (pt ? "Desligado" : "Off") : "AMD FSR 2x";
        const bool selected = function != 0xf69;
        static thread_local std::string label;
        label = std::string(selected ? "[ArrowSelectionL]" : "[ArrowSpacer]") + value
              + (selected ? "[ArrowSelectionR]" : "[ArrowSpacer]");
        return text(label.c_str());
    }
    if (function >= 0xfc0 && function <= 0xff7) {
        const bool restart = std::getenv("SPARTAN_RESTART_COMMAND") &&
                             std::getenv("SPARTAN_RESTART_COMMAND")[0] && SpartanSettings::GraphicsNeedRestart();
        if (function == 0xfc9) return restart;
        if (function == 0xfcb) {
            if (!restart) return 0;
            v.restart_unconfirmed = true;
            SpartanSettings::Save();
            return 1;
        }
        if (index >= 8) return 0;
        const char* language = std::getenv("SPARTAN_LANGUAGE");
        const bool pt = language && (std::strcmp(language, "7") == 0 || std::strcmp(language, "17") == 0
                                    || std::strncmp(language, "pt", 2) == 0 || std::strcmp(language, "br") == 0);
        const int direction = group == 0xfd0 ? -1 : group == 0xfe0 ? 1 : 0;
        const auto names = SpartanGraphics::ResolutionNames();
        const auto aspect = [](const std::string& name) {
            const auto [w, h] = SpartanGraphics::ResolutionSize(name);
            const char* labels[] = {"16:9", "16:10", "21:9", "32:9", "4:3"};
            const double ratios[] = {16.0/9, 1.6, 2.37, 32.0/9, 4.0/3};
            for (unsigned i = 0; i < 5; ++i) if (std::abs(double(w)/h - ratios[i]) < 0.05)
                return std::string(labels[i]);
            const int divisor = std::gcd(w, h);
            return std::to_string(w/divisor) + ":" + std::to_string(h/divisor);
        };
        const auto pixels = [&](int i) {
            const auto [w, h] = SpartanGraphics::ResolutionSize(names[i]);
            return int64_t(w) * h;
        };
        int resolution = std::clamp(v.render_resolution.load(), 0, int(names.size()) - 1);
        const bool engine_supported = v.engine_fps_global && v.engine_fps_int_global && v.applied_engine_fps > 60;
        if (direction && (index != 3 || engine_supported)) {
            const auto cycle = [&](const auto& values, int current) {
                const auto found = std::find(values.begin(), values.end(), current);
                const int pos = found == values.end() ? 0 : int(found - values.begin());
                return values[(pos + direction + int(values.size())) % values.size()];
            };
            if (index <= 1) {
                std::vector<std::string> aspects;
                for (const char* a : {"16:9", "16:10", "21:9", "32:9", "4:3"}) aspects.emplace_back(a);
                for (const auto& name : names) {
                    const auto a = aspect(name);
                    if (std::find(aspects.begin(), aspects.end(), a) == aspects.end()) aspects.push_back(a);
                }
                auto desired = aspect(names[resolution]);
                if (index == 1) {
                    const int current = int(std::find(aspects.begin(), aspects.end(), desired) - aspects.begin());
                    desired = aspects[(current + direction + int(aspects.size())) % aspects.size()];
                }
                std::vector<int> choices;
                for (unsigned i = 0; i < names.size(); ++i) if (aspect(names[i]) == desired) choices.push_back(int(i));
                std::stable_sort(choices.begin(), choices.end(), [&](int a, int b) {
                    return a == 0 ? b != 0 : b == 0 ? false : pixels(a) < pixels(b);
                });
                if (!choices.empty()) resolution = index == 0 ? cycle(choices, resolution)
                    : *std::min_element(choices.begin(), choices.end(), [&](int a, int b) {
                        return std::abs(pixels(a) - pixels(resolution)) < std::abs(pixels(b) - pixels(resolution));
                    });
                v.render_resolution = resolution;
            } else if (index == 2) v.fps_limit = cycle(SpartanGraphics::FpsLimits, v.fps_limit);
            else if (index == 3) {
                std::vector<int> rates;
                for (int rate : SpartanGraphics::EngineFps) if (rate <= v.applied_engine_fps) rates.push_back(rate);
                v.engine_fps = cycle(rates, v.engine_fps);
            } else if (index == 4) {
                std::vector<int> monitors{-1};
                monitors.insert(monitors.end(), v.monitors.begin(), v.monitors.end());
                v.monitor = cycle(monitors, v.monitor);
            } else if (index == 5) v.display_mode = (v.display_mode + direction + 3) % 3;
            else if (index == 6) v.vsync = !v.vsync;
            else if (index == 7) v.hdr = !v.hdr;
            SpartanSettings::Save();
        }
        std::string value;
        if (index == 0) value = names[resolution] == "native" ? "1920x1080" : names[resolution];
        else if (index == 1) value = aspect(names[resolution]);
        else if (index == 2) value = v.fps_limit ? std::to_string(v.fps_limit.load()) : pt ? "Sem limite" : "Unlimited";
        else if (index == 3) value = engine_supported ? std::to_string(v.engine_fps.load()) : "-";
        else if (index == 4) value = v.monitor < 0 ? (pt ? "Principal" : "Primary") : std::to_string(v.monitor + 1);
        else if (index == 5) {
            const int mode = std::clamp(v.display_mode.load(), 0, 2);
            const char* en[] = {"Windowed", "Borderless", "Fullscreen"};
            const char* br[] = {"Janela", "Sem bordas", "Tela cheia"};
            value = pt ? br[mode] : en[mode];
        } else value = (index == 6 ? v.vsync.load() : v.hdr.load()) ? (pt ? "Ligado" : "On") : (pt ? "Desligado" : "Off");
        const bool selected = group != 0xfc0 && (index != 3 || engine_supported);
        static thread_local std::string labels[8];
        labels[index] = std::string(selected ? "[ArrowSelectionL]" : "[ArrowSpacer]") + value
                      + (selected ? "[ArrowSelectionR]" : "[ArrowSpacer]");
        return text(labels[index].c_str());
    }
    if (function >= 0xf70 && function <= 0xfb0) {
        const char* language = std::getenv("SPARTAN_LANGUAGE");
        const bool portuguese = language && (std::strcmp(language, "7") == 0 || std::strcmp(language, "17") == 0
            || std::strcmp(language, "pt") == 0 || std::strcmp(language, "pt-BR") == 0
            || std::strcmp(language, "pt-br") == 0 || std::strcmp(language, "br") == 0);
        const auto label = [&](const char* en, const char* pt) { return text(portuguese ? pt : en); };
        const bool rcas_available = v.image_width > 0 && v.image_height > 0 && v.window_width > 0 && v.window_height > 0
            && SpartanGraphics::FsrPassRuns(SpartanSettings::Fsr1Runs(v), true, v.image_width, v.image_height, v.window_width, v.window_height);
        if (function == 0xfb0) {
            v.frames_queued = 1;
            v.async_shaders = true;
            v.rcas = true;
            v.rcas_strength = 75;
            v.anisotropy = 16;
            v.texture_quality = 0;
            v.shadows = true;
            v.motion_blur = true;
            v.bloom = true;
            v.eoh_motion_blur = SpartanSettings::EohBlurFull;
            SpartanSettings::Save();
            return 0;
        }
        // Rows 5..8 apply live (src/graphics_hook.h ids, offset by 5): Texture Quality steps and
        // stops at both ends (0xf85 toward High, 0xf95 toward Very Low); the others toggle.
        if (group == 0xf80 && index == 0xd) { // 0xf8d = 0xf88 + 5: prev step for Texture Quality
            const int quality = std::clamp(v.texture_quality.load() - 1, 0, SpartanSettings::TextureQualityCount - 1);
            v.texture_quality = quality;
            SpartanSettings::Save();
            return text(portuguese ? SpartanSettings::TextureQualityNamesPt[quality]
                                   : SpartanSettings::TextureQualityNames[quality]);
        }
        if (index >= 5 && index < 5 + SPARTAN_GRAPHICS_COUNT && group < 0xfa0) {
            const unsigned id = index - 5;
            if (id == SPARTAN_GRAPHICS_TEXTURE_QUALITY) {
                const int step = group == 0xf80 ? 1 : group == 0xf90 ? -1 : 0;
                const int quality = std::clamp(v.texture_quality.load() + step, 0,
                                               SpartanSettings::TextureQualityCount - 1);
                if (step) {
                    v.texture_quality = quality;
                    SpartanSettings::Save();
                }
                return text(portuguese ? SpartanSettings::TextureQualityNamesPt[quality]
                                       : SpartanSettings::TextureQualityNames[quality]);
            }
            auto* toggle = GraphicsToggle(id);
            if (!toggle || !(v.graphics_supported.load() & (1u << id))) return label("Unavailable", "Indisponível");
            if (group != 0xf70) {
                *toggle = !toggle->load();
                SpartanSettings::Save();
            }
            return toggle->load() ? label("On", "Ligado") : label("Off", "Desligado");
        }
        if (index >= 5 || group > 0xfa0) return 0;
        if (group == 0xfa0) return index == 3 ? std::clamp(v.rcas_strength.load(), 0, 100) : 0;
        if (index == 3 && (!v.rcas || !rcas_available))
            return text("-");
        if (group == 0xf80 || group == 0xf90) {
            if (index == 0) {
                const auto& values = SpartanGraphics::FramesQueued;
                const int current = SpartanGraphics::IndexOf(values, v.frames_queued.load(), 0);
                v.frames_queued = values[(current + (group == 0xf90 ? 1 : 2)) % values.size()];
            } else if (index == 1) {
                v.async_shaders = !v.async_shaders.load();
            } else if (index == 2) {
                v.rcas = !v.rcas.load();
            } else if (index == 4) {
                const auto& values = SpartanGraphics::Anisotropies;
                const int current = SpartanGraphics::IndexOf(values, v.anisotropy.load(), 0);
                v.anisotropy = values[(current + (group == 0xf90 ? 1 : 4)) % values.size()];
            } else {
                v.rcas_strength = std::clamp(v.rcas_strength.load() + (group == 0xf90 ? 5 : -5), 0, 100);
            }
            SpartanSettings::Save();
        }
        if (index == 0) {
            if (v.frames_queued == 0) return label("Unlimited", "Sem limite");
            return text(v.frames_queued == 2 ? "2" : "1");
        }
        if (index == 1 || index == 2) {
            const bool enabled = index == 1 ? v.async_shaders.load() : v.rcas.load();
            return enabled ? label("On", "Ligada") : label("Off", "Desligada");
        }
        if (index == 4) {
            static thread_local std::string anisotropy;
            anisotropy = v.anisotropy ? std::to_string(v.anisotropy.load()) + "x" : portuguese ? "Padrão do jogo" : "Game default";
            return text(anisotropy.c_str());
        }
        static thread_local char strength[8];
        std::snprintf(strength, sizeof(strength), "%d%%", v.rcas_strength.load());
        return text(strength);
    }
    if ((group == 0xf00 || group == 0xf10) && index == SPARTAN_CHEAT_COUNT) {
        if (!v.qte_supported.load()) return text("Unavailable");
        if (group == 0xf10) {
            v.auto_qte = !v.auto_qte.load();
            SpartanSettings::Save();
        }
        return text(v.auto_qte ? "On" : "Off");
    }
    if ((group == 0xf00 || group == 0xf10) && index < SPARTAN_CHEAT_COUNT) {
        if (!(v.cheats_supported.load() & (1u << index))) return text("Unavailable");
        if (group == 0xf10) {
            v.cheats[index] = !v.cheats[index].load();
            SpartanSettings::Save();
        }
        return text(v.cheats[index] ? "On" : "Off");
    }
    std::atomic<float>* const multipliers[] = {&v.red_orb_multiplier, &v.green_orb_multiplier,
        &v.blue_orb_multiplier, &v.gold_orb_multiplier, &v.damage_dealt, &v.damage_taken};
    if (function == 0xf60) {
        for (auto* value : multipliers) *value = 1.0f;
        SpartanSettings::Save();
        return 0;
    }
    if (group < 0xf20 || group > 0xf50 || index >= 6) return 0;
    const bool supported = index == 0 ? v.red_orbs_supported.load()
        : index < 4 ? v.orb_pickup_supported.load() : v.damage_supported.load();
    const bool blocked = index == 0 && (v.cheats_supported.load() & (1u << SPARTAN_CHEAT_ORBS))
        && v.cheats[SPARTAN_CHEAT_ORBS].load();
    if (!supported || blocked) return group == 0xf50 ? 0 : text(supported ? "Disabled" : "Unavailable");
    auto& setting = *multipliers[index];
    float value = SpartanOrbs::ClampMultiplier(setting.load());
    if (group == 0xf30 || group == 0xf40) {
        // Snap arbitrary GUI values onto the native control's grid in the requested direction.
        const double units = std::round(value * 100.0) / 10.0;
        const bool increase = group == 0xf40;
        const int step = (increase ? units < 20 : units <= 20) ? 1
            : (increase ? units < 100 : units <= 100) ? 5 : 10;
        const double next = increase ? std::floor(units / step + 0.00001) + 1
                                     : std::ceil(units / step - 0.00001) - 1;
        value = SpartanOrbs::ClampMultiplier(float(next * step / 10.0));
        setting = value;
        SpartanSettings::Save();
    }
    if (group == 0xf50) {
        const float position = value <= 2 ? (value - 0.1f) * 10
            : value <= 10 ? 19 + (value - 2) * 2 : 35 + value - 10;
        return static_cast<uint64_t>(std::lround(position * 100 / 125));
    }
    // Each row owns its buffer: assigning another row must not change an earlier label.
    static thread_local char labels[6][24];
    std::snprintf(labels[index], sizeof(labels[index]), "%.2fx", value);
    return text(labels[index]);
}
