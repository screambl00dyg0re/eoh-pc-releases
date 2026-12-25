// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: user settings changed at run time from the in-game menu (spartanport_overlay.h) and kept
// in spartanport.ini (SPARTAN_CONFIG overrides the path). Environment variables override the file at
// start. Readers load the atomics every frame; writers are the menu and Load().

#pragma once

#include "../../src/cheat_hook.h"

#include <atomic>
#include <cstdint>
#include <utility>
#include <vector>
#include <string>
#include <string_view>

namespace SpartanSettings {

/// Speaker layout the game's 7.1 audio is mixed down to (src/runtime_audio.c): the playback
/// device's own, stereo, 5.1 or 7.1. spartanport.ini and SPARTAN_AUDIO_CHANNELS name them as below.
enum AudioChannels : int { AudioChannelsAuto = 0, AudioStereo, Audio51, Audio71, AudioChannelsCount };
inline constexpr std::string_view AudioChannelKeys[AudioChannelsCount] = {"auto", "stereo", "5.1", "7.1"};
/// A layout key (also "2.0", "6" and "8"); anything else is automatic.
inline int ParseAudioChannels(std::string_view value) {
    for (int c = 0; c < AudioChannelsCount; ++c) {
        if (value == AudioChannelKeys[c]) return c;
    }
    if (value == "2.0" || value == "2") return AudioStereo;
    if (value == "6") return Audio51;
    if (value == "8") return Audio71;
    return AudioChannelsAuto;
}
inline constexpr int MasterVolumeMin = 0, MasterVolumeMax = 200, MasterVolumeDefault = 100;

enum Upscaler : int { UpscalerOff = 0, UpscalerFsr3 = 1, UpscalerFsr4 = 2, UpscalerFsr411 = 3,
                      UpscalerTaa = 4, UpscalerCount };
/// FSR 4 v07 or FSR 4.1.1: the same inputs, settings and placement in the frame.
inline bool IsFsr4(int upscaler) {
    return upscaler == UpscalerFsr4 || upscaler == UpscalerFsr411;
}
/// Eyes of Heaven's anti-aliasing (vk_dlss.h runs each one on the game's finished 3D frame, before
/// its HUD): off, NVIDIA DLSS, AMD FSR 3.1, AMD FSR 4 (the open INT8 model; any graphics card with
/// 8-bit dot products), SMAA, FXAA. DLSS and FSR rebuild the window size when the game renders
/// below it and use earlier frames (temporal); SMAA and FXAA work on each frame alone (spatial).
enum EohAa : int { EohAaOff = 0, EohAaDlss = 1, EohAaFsr3 = 2, EohAaFsr4 = 3, EohAaSmaa = 4, EohAaFxaa = 5,
                   EohAaCount };
inline constexpr const char* EohAaKeys[EohAaCount] = {"off", "dlss", "fsr3", "fsr4", "smaa", "fxaa"};
inline constexpr const char* EohAaLabels[EohAaCount] = {"Off", "NVIDIA DLSS", "AMD FSR 3.1", "AMD FSR 4", "SMAA",
                                                        "FXAA"};
inline bool IsEohFsr(int aa) {
    return aa == EohAaFsr3 || aa == EohAaFsr4;
}
inline bool IsEohSpatial(int aa) {
    return aa == EohAaSmaa || aa == EohAaFxaa;
}
// Ultra Quality (FSR 1's 1.3x) is appended: saved preset numbers keep their meaning.
enum Preset : int { NativeAA = 0, Quality, Balanced, Performance, UltraPerformance, UltraQuality, PresetCount };
enum DebugView : int { DebugNone = 0, DebugReactive = 1, DebugMotion = 2, DebugViewCount };

/// Live output resolutions: the upscaler's output and the UI host targets.
inline constexpr int OutputWidths[] = {1280, 1920, 2560, 3840};
inline constexpr int OutputHeights[] = {720, 1080, 1440, 2160};
inline constexpr int OutputCount = 4;
inline constexpr int OutputDefault = 1; ///< 1920x1080, the game's own size

/// Texture Quality steps: their labels, and the extra mip LOD bias each one adds.
inline constexpr int TextureQualityCount = 4;
inline constexpr const char* TextureQualityNames[TextureQualityCount] = {"High", "Medium", "Low", "Very Low"};
inline constexpr const char* TextureQualityNamesPt[TextureQualityCount] = {"Alto", "Médio", "Baixo", "Muito Baixo"};
inline float TextureLodBias(int quality) {
    return quality > 0 && quality < TextureQualityCount ? float(quality) : 0.0f;
}

/// Eyes of Heaven's motion blur choices (Values::eoh_motion_blur).
enum EohMotionBlur : int { EohBlurFull = 0, EohBlurReduced = 1, EohBlurOff = 2, EohBlurCount = 3 };

/// The languages with files on the game's disc: the ini's code, the name in the language, the console's
/// number for it. The first stands for Windows' language (EohGameLanguage).
struct EohLanguage {
    const char *key, *name;
    int console;
};
inline constexpr EohLanguage EohGameLanguages[] = {
    {"", "Automatic", 0}, {"en", "English", 1}, {"fr", "Français", 2}, {"es", "Español", 3}, {"it", "Italiano", 5}};
inline constexpr int EohGameLanguageCount = 5;

inline constexpr int EohRenderSizeNative = 2; ///< index into EohRenderSizes: the game's own 1920x1080

struct Values {
    std::atomic<int> upscaler{UpscalerOff};
    std::atomic<int> preset{NativeAA};
    /// Frame generation (frame_generation_policy.h Mode): off, fsr in spartanport.ini.
    std::atomic<int> frame_generation{0};
    /// Legacy ini key, normalized to one generated frame per real frame (2x).
    std::atomic<int> frame_generation_frames{1};
    std::atomic<bool> sharpen{true};
    std::atomic<float> sharpness{0.3f};
    std::atomic<bool> jitter{true};
    std::atomic<bool> reactive{false};
    std::atomic<bool> object_motion{true};
    std::atomic<float> reactive_scale{1.0f};
    std::atomic<float> reactive_threshold{0.2f};
    std::atomic<float> reactive_max{0.9f};
    std::atomic<int> debug_view{DebugNone};
    std::atomic<bool> show_fps{false};
    /// Performance overlay (spartanport_perf_stats.h): items shown, font size and background opacity
    /// in percent, corner (0 top left, 1 top right, 2 bottom left, 3 bottom right), layout
    /// (0 one line, 1 one item per line). menu_tab: the menu's last tab.
    std::atomic<unsigned> overlay_items{7};
    std::atomic<int> overlay_scale{100}, overlay_corner{1}, overlay_opacity{50}, overlay_layout{0};
    std::atomic<int> menu_tab{0};
    /// The size of the menu and the port's other windows (trophies, notices) in percent of the size
    /// that follows the screen height, 75 to 150 (ini key menu_size). Live.
    std::atomic<int> menu_size{100};
    /// The menu's and the trophies' language chosen in the game (SpartanUi::Languages index), -1 for
    /// the launcher's (SPARTAN_UI_LANGUAGE).
    std::atomic<int> ui_language{-1};
    /// The game's own text (ini key eoh_game_language: en, fr, es or it; empty for Windows' language):
    /// an EohGameLanguages index, 0 for Windows'. Read once at start by the game, so a change applies on
    /// the next launch; startup_eoh_game_language is this launch's. Voices are Japanese in all of them.
    std::atomic<int> eoh_game_language{0};
    int startup_eoh_game_language = 1;
    /// Whether the game stops while the menu or the trophy list is open (SpartanOverlay::GamePaused).
    std::atomic<bool> pause_game{true};
    /// Eyes of Heaven at 60 FPS (src/probe.c eoh_frame_interval, ini key eoh_60fps): read once at
    /// start, so a change applies on the next launch. SPARTAN_EOH_FRAME_INTERVAL overrides it.
    std::atomic<bool> eoh_60fps{false};
    /// Eyes of Heaven at 60 FPS: menus, tips and result screens at twice their pace (ini key
    /// eoh_fast_menus, SPARTAN_EOH_FAST_MENUS). Off: the original pace. Live: src/probe.c reads the
    /// byte every frame (spartanportgpu_eoh_fast_menus_flag). Cutscenes, voices and fights keep theirs.
    std::atomic<bool> eoh_fast_menus{false};
    /// Eyes of Heaven online: refuse rooms with a 30 FPS player instead of playing them at 30 (ini key
    /// eoh_online_60_only, SPARTAN_EOH_ONLINE_60_ONLY; off by default). Live: src/probe.c eoh_mode_decide.
    std::atomic<bool> eoh_online_60_only{false};
    /// Set by the loader for Eyes of Heaven only: this launch's rate (1 60 FPS, 0 30 FPS; -1 not
    /// Eyes of Heaven, the menu row is hidden) and whether SPARTAN_EOH_FRAME_INTERVAL chose it.
    std::atomic<int> eoh_60fps_applied{-1};
    std::atomic<bool> eoh_60fps_forced{false};
    /// Eyes of Heaven's draw size (src/probe.c eoh_render_size, ini key eoh_render_size): an index
    /// into EohRenderSizes, read once at start. SPARTAN_EOH_RENDER_SIZE overrides it.
    std::atomic<int> eoh_render_size{EohRenderSizeNative};
    /// Set by the loader for Eyes of Heaven only: this launch's draw size (0x0 until then, the menu
    /// row is hidden) and whether SPARTAN_EOH_RENDER_SIZE chose it.
    std::atomic<int> eoh_render_width_applied{0}, eoh_render_height_applied{0};
    std::atomic<bool> eoh_render_size_forced{false};
    /// Eyes of Heaven's motion blur (ini key eoh_motion_blur, SPARTAN_EOH_MOTION_BLUR), read once at
    /// start: shaders take it when they are built (video_core/renderer_vulkan/vk_eoh_motion.h) and
    /// the loader when it patches the game (src/probe.c eoh_motion_blur_60fps).
    std::atomic<int> eoh_motion_blur{EohBlurFull};
    int startup_eoh_motion_blur = EohBlurFull;
    /// Options > Cheats, Eyes of Heaven (src/probe.c eoh_cheats_frame): team 0's Heart Heat gauge
    /// stays full (ini key eoh_full_gauge, SPARTAN_EOH_FULL_GAUGE). Live: the loader reads the byte
    /// every frame. eoh_cheats_supported: set by the loader when the game's code matched.
    std::atomic<bool> eoh_full_gauge{false};
    /// Test only, not in the menu or the ini (removed from Options > Cheats 2026-12-02 for the beta):
    /// Morioh Town's stage finish (Situation Finish, the hands) on any finishing blow, with
    /// SPARTAN_EOH_SITUATION_TEST=1. Live (src/probe.c eoh_situation_test). It can also fire on a
    /// DHA's first hit.
    std::atomic<bool> eoh_always_finish{false};
    /// Options > General, Eyes of Heaven: the start-up logos are skipped as if a button were held, each
    /// going straight to its fade-out (ini eoh_skip_logos, SPARTAN_EOH_SKIP_LOGOS). Live
    /// (src/probe.c eoh_skip_logos).
    std::atomic<bool> eoh_skip_logos{false};
    /// The options menu's own sounds (spartanport_menu_sound.h; ini eoh_menu_sounds). Live.
    std::atomic<bool> eoh_menu_sounds{true};
    /// Options > General, Eyes of Heaven: what the player is doing shows on their Discord profile
    /// (ini eoh_discord, SPARTAN_EOH_DISCORD; on by default). Live (src/probe.c eoh_presence_*).
    std::atomic<bool> eoh_discord{true};
    /// Options > Cheats, Eyes of Heaven (src/probe.c eoh_cheats_frame), live: health stays full for the
    /// player's team (team 0) / for the other team (practice), and every ability gauge of team 0 stays
    /// full (cooldowns). ini eoh_health_team, eoh_health_other, eoh_abilities_ready.
    std::atomic<bool> eoh_health_team{false};
    std::atomic<bool> eoh_health_other{false};
    std::atomic<bool> eoh_abilities_ready{false};
    /// Options > Cheats, Eyes of Heaven, live (2026-12-14): the other team's Heart Heat gauge stays full,
    /// and what the other team's computer-controlled fighters do: 0 play, 1 stand still, 2 guard,
    /// 3 keep jumping (EOH_DUMMY_* in src/eoh_cpu_still.h; read there as one byte).
    /// ini eoh_full_gauge_other, eoh_cpu_still.
    /// eoh_partner_still: the same for the player's computer partner, who only fights (0) or stands still (1).
    std::atomic<bool> eoh_full_gauge_other{false};
    std::atomic<int> eoh_cpu_still{0};
    std::atomic<int> eoh_partner_still{0};
    /// Options > Cheats, Eyes of Heaven, live: what your hits and combos take, on screen in offline fights
    /// (src/eoh_damage.h, EohMenu::DrawDamage). ini eoh_damage_display.
    std::atomic<bool> eoh_damage_display{false};
    /// Practice, Eyes of Heaven, live: the buttons pressed last, on screen in offline fights (src/eoh_buttons.h,
    /// EohMenu::DrawButtons). ini eoh_button_display.
    std::atomic<bool> eoh_button_display{false};
    /// Options > Cheats, Eyes of Heaven, one-shot buttons (not saved in the ini): each press adds one;
    /// src/probe.c (eoh_save_cheats_frame) acts on the game thread: +1,000,000 gold, or the game's own
    /// unlock-everything routine. eoh_gold_now: the gold the save holds (-1 while no save is loaded).
    std::atomic<unsigned> eoh_gold_presses{0};
    std::atomic<unsigned> eoh_unlock_presses{0};
    std::atomic<int> eoh_gold_now{-1};
    std::atomic<bool> eoh_cheats_supported{false};
    std::atomic<float> red_orb_multiplier{1.0f};
    std::atomic<bool> red_orbs_supported{false};
    /// Damage and orb pickup multipliers (src/damage_hook.h, src/orb_hook.h), 0.1x to 100x.
    /// The game's code reads these floats directly.
    std::atomic<float> damage_dealt{1.0f}, damage_taken{1.0f};
    std::atomic<float> green_orb_multiplier{1.0f}, blue_orb_multiplier{1.0f}, gold_orb_multiplier{1.0f};
    std::atomic<bool> damage_supported{false}, orb_pickup_supported{false};
    std::atomic<bool> cheats[SPARTAN_CHEAT_COUNT]{};
    std::atomic<uint32_t> cheats_supported{0};
    /// Damage hook (src/actor_hook.h): enemy health bar, off by default.
    std::atomic<bool> enemy_health_bar{false};
    std::atomic<bool> actor_watch_supported{false};
    /// QTE prompts answered in the game's own checks (src/qte_hook.h), off by default. Live.
    std::atomic<bool> auto_qte{false};
    std::atomic<bool> qte_supported{false};
    /// Options > Graphics (src/graphics_hook.h): the game's bloom and motion blur, on by default.
    /// The hooks read these bytes every frame. graphics_supported: bit per SPARTAN_GRAPHICS_* id.
    std::atomic<bool> bloom{true};
    /// The one motion blur setting (ini key motion_blur, SPARTAN_MOTION_BLUR): read by the game hook
    /// and by the renderer, which also skips the blur's draws when it is off (spartanport_motion_blur.h).
    std::atomic<bool> motion_blur{true};
    std::atomic<bool> shadows{true};
    std::atomic<uint32_t> graphics_supported{0};
    /// Options > Graphics > Texture Quality: 0 High (the game's own) .. TextureQualityCount - 1.
    /// Each step reads mipmapped textures one mip level smaller (texture_cache.cpp). Live.
    std::atomic<int> texture_quality{0};
    // Graphics (spartanport_graphics.h). Live: applied on the next frame.
    /// SpartanGraphics::Borderless (full screen) until the player chooses (Save writes every key, so a saved choice stays).
    std::atomic<int> display_mode{1};
    std::atomic<bool> vsync{true};
    /// NVIDIA DLSS (vk_dlss.h). Streamline loads at startup when this is on (startup_dlss);
    /// switching it off is live. dlss_status: what this launch found (DlssStatus).
    std::atomic<bool> dlss{false};
    bool startup_dlss = false;
    /// Eyes of Heaven: the anti-aliasing chosen (EohAa, ini key antialiasing). `dlss` follows it
    /// (an older ini's dlss=1 means DLSS). A change applies on restart; Off is live.
    std::atomic<int> eoh_aa{EohAaOff};
    int startup_eoh_aa = EohAaOff;
    /// What ran last (menu): the EohAa, or EohAaOff.
    std::atomic<int> eoh_aa_running{EohAaOff};
    enum DlssStatus : int { DlssNotLoaded, DlssReady, DlssMissingFiles, DlssUnsupported };
    std::atomic<int> dlss_status{DlssNotLoaded};
    /// What DLSS ran last (menu): sl::DLSSMode (6 DLAA), render and output size.
    std::atomic<int> dlss_mode{0}, dlss_render_width{0}, dlss_render_height{0}, dlss_output_width{0},
        dlss_output_height{0};
    std::atomic<int> monitor{-1};
    std::atomic<bool> hdr{false};
    int startup_monitor = -1;
    bool startup_hdr = false;
    std::vector<int> monitors; ///< SDL indices, populated before the guest starts
    std::atomic<int> fps_limit{0};
    std::atomic<bool> async_shaders{true};
    std::atomic<bool> fsr1{false};
    std::atomic<bool> rcas{true};
    std::atomic<int> rcas_strength{75};
    /// The game's depth of field (spartanport_depth_of_field.h); off keeps the whole picture sharp. Live.
    std::atomic<bool> depth_of_field{true};
    /// Set by the presenter: sharpening ran on the last frame (it needs FSR 1 when the game's
    /// image is smaller than the window).
    std::atomic<bool> rcas_applied{false};
    /// Set by the presenter: the game's image and the window it is shown in, in pixels.
    std::atomic<int> image_width{0}, image_height{0}, window_width{0}, window_height{0};
    std::atomic<int> frames_queued{1};
    /// Controller vibration strength in percent; 0 turns it off (runtime_pad.c). Live.
    std::atomic<int> vibration{100};
    /// Menu confirmation button: 0 Cross confirms, Circle cancels (default); 1 Circle confirms, Cross cancels. Live.
    std::atomic<int> menu_confirm_swap{0};
    bool menu_confirm_swap_explicit{false};
    std::atomic<int> glyph_style{0}; ///< PlayStation, Xbox, Nintendo, keyboard, legacy automatic
    int startup_glyph_style = 0;
    /// Master volume of the game's audio in percent, 0 to 200: above 100 boosts the mix behind a
    /// soft limiter (src/runtime_audio.c). Live.
    std::atomic<int> master_volume{MasterVolumeDefault};
    /// Speaker layout of the game's 7.1 audio (AudioChannels). Read when the game opens its
    /// audio ports, so a change applies from the next start.
    std::atomic<int> audio_channels{AudioChannelsAuto};
    /// Mouse movement in px that counts as one step of a stick prompt (runtime_pad.c). Live.
    std::atomic<int> mouse_prompt_distance{48};
    /// Keep the mouse in the game window while the game has it (window.cpp). Live.
    std::atomic<bool> mouse_lock{true};
    /// Eyes of Heaven's ready-made keyboard layout (KEY_LAYOUT_..., src/pad_defaults.h; ini key_layout): the mouse one
    /// for new players; a file that has a key_map but no key_layout is an older player's and stays classic. Live.
    std::atomic<int> key_layout{1};
    /// The mouse layout's camera speed in percent, 20 to 300. Live.
    std::atomic<int> mouse_camera_speed{150};
    /// L2 aim with the mouse (runtime_pad.c): 0 relative (follows movement), 1 absolute. Live.
    std::atomic<int> mouse_aim_style{0};
    /// L2 aim sensitivity in percent, 10 to 200: lower needs more mouse for the same stick. Live.
    std::atomic<int> mouse_aim_sensitivity{100};
    // Startup: run.py turns them into patches and environment variables; "Apply and restart".
    std::atomic<int> render_resolution{0};
    std::atomic<int> engine_fps{120};
    std::atomic<bool> deferred_readback{true};
    std::atomic<bool> stale_readback{true};
    /// SpartanGraphics::Anisotropies; the samplers read startup_anisotropy.
    std::atomic<int> anisotropy{16};
    int startup_anisotropy = 16;
    /// Set before an "Apply and restart"; cleared once the new launch shows the game. run.py
    /// restores the previous startup options when a launch never cleared it.
    std::atomic<bool> restart_unconfirmed{false};
    int startup_render_resolution = 0;
    /// The engine rate this launch really runs at (run.py's SPARTAN_ENGINE_FPS): 60 when the frame
    /// rate patch does not apply to this game build.
    std::atomic<int> applied_engine_fps{120};
    /// The game's maximum frame rate, read every frame (src/probe.c finds it): as a float and
    /// rounded. Null when this eboot.bin's code does not match. engine_fps is written there live.
    std::atomic<float*> engine_fps_global{nullptr};
    std::atomic<int32_t*> engine_fps_int_global{nullptr};
    /// The engine rate goes to 60 while a QTE prompt is up (spartanport.ini auto_safe_fps). Live.
    std::atomic<bool> auto_safe_fps{true};
    /// Temporary cap of the engine rate, 0 for none (runtime_pad.c sets 60 during a QTE). Never in
    /// the ini: engine_fps keeps the player's rate. qte_type: the prompt's type, for the log.
    std::atomic<int> engine_fps_cap{0};
    std::atomic<int> engine_fps_cap_qte_type{-1};
    /// For the log: the prompt kinds counting when the cap started (src/qte_hook.h SPARTAN_QTE_KIND_*
    /// bits), and those still counting after 20 s (0 once logged).
    std::atomic<unsigned> engine_fps_cap_kinds{0}, engine_fps_cap_held{0};
    /// The script global inPowerUpMenu (src/probe.c finds it): non-zero while the upgrade menu is
    /// open. Texture Quality adds no LOD bias then. Null when this eboot.bin's code does not match.
    std::atomic<int32_t*> power_up_menu_global{nullptr};
    bool startup_deferred_readback = true, startup_stale_readback = true;
    // FSR 4 checks (menu): the provider's auto exposure, the jitter sign it is given.
    std::atomic<bool> fsr4_auto_exposure{true};
    std::atomic<bool> fsr4_invert_jitter{false};
    std::atomic<int> active_render_width{1920}, active_render_height{1080};
    std::atomic<int> output_res{OutputDefault}; ///< index into OutputWidths
    /// Live resolution and preset changes (run.sh): 0 off by default (startup patch, fastest
    /// on the Steam Deck and older GPUs), -1 auto (strong discrete GPUs), 1 on. On restart.
    std::atomic<int> live_resolution{0};
    /// Why FSR 4 cannot run (assets, device features), or null. Set by the renderer.
    std::atomic<const char*> fsr4_problem{nullptr};
    std::atomic<bool> fsr4_supported{false}, fsr411_supported{false};
    /// Why frame generation stopped or cannot run, or null; its rates for the Insert menu
    /// ("FSR FG 2x, 60 -> 120 fps"), or null.
    std::atomic<const char*> fg_problem{nullptr};
    std::atomic<const char*> fg_status{nullptr};
    /// Frame generation running: the game's frames per second (the overlay shows both), else 0.
    std::atomic<float> fg_game_fps{0.0f};

    /// Startup settings for the explicit SPARTAN_RENDER_RES compatibility patch only.
    int startup_preset = NativeAA;
    int startup_upscaler = UpscalerOff;
    int startup_frame_generation = 0;
    bool startup_object_motion = true;
    int startup_output_res = OutputDefault;
    int startup_live_resolution = 0;
};

Values& Get();

/// Controls > Button mapping: the controller and keyboard maps in the SPARTAN_PAD_MAP /
/// SPARTAN_KEY_MAP form ("cross=b,circle=a"), only the buttons moved from their defaults (ini keys
/// pad_map and key_map; the environment variables override them). Live: src/runtime_pad.c rebuilds
/// its maps when ButtonMapsVersion() changes.
struct ButtonMaps {
    std::string pad, keys;
    std::string mouse; ///< the list of extra mouse buttons (spartanport_mouse_buttons.h); empty: the layout's own
};
ButtonMaps GetButtonMaps();
void SetButtonMaps(const ButtonMaps& maps);
/// The keyboard layout in use as SPARTAN_KEY_MAP text; the player's own ButtonMaps::keys go on top.
const char* KeyLayoutMap();
/// The list of extra mouse buttons in use, and the layout's own.
std::string MouseButtonsText();
const char* MouseButtonsDefault();
/// The keyboard's whole map: the layout, the player's keys, then the mouse buttons as second keys.
std::string WholeKeyMap();
unsigned ButtonMapsVersion();

/// Eyes of Heaven mods: the mods folder and the archives this launch loaded, one name per line
/// (reported by src/probe.c through spartanportgpu_eoh_mods_report; empty dir: not reported).
void EohMods(std::string& dir, std::string& loaded);

/// Eyes of Heaven draw sizes of the menu, smallest first. EohRenderSizeNative is the game's own.
struct EohRenderSize {
    const char* key;   ///< ini value
    const char* label; ///< menu text
    int width, height;
};
inline constexpr EohRenderSize EohRenderSizes[] = {
    {"1280x720", "1280x720", 1280, 720},  // 44% of the pixels of 1920x1080, for slow graphics cards
    {"1600x900", "1600x900", 1600, 900},  // 69%
    {"native", "1920x1080 (original)", 1920, 1080},
    {"2560x1440", "2560x1440", 2560, 1440},
    {"3840x2160", "3840x2160 (4K)", 3840, 2160},
    {"5120x2880", "5120x2880 (5K)", 5120, 2880}, // 2x a 1440p screen: full supersampling there
};
inline constexpr int EohRenderSizeCount = int(sizeof(EohRenderSizes) / sizeof(*EohRenderSizes));
static_assert(EohRenderSizes[EohRenderSizeNative].width == 1920 && EohRenderSizes[EohRenderSizeNative].height == 1080);
/// Whether FSR 1 enlarges the picture to the window: when Eyes of Heaven draws below its own 1920x1080 (or fsr1 is on).
inline bool Fsr1Runs(const Values& v) {
    const int height = v.eoh_render_height_applied;
    return v.fsr1 || (height > 0 && height < 1080);
}

/// Reads the file, then the environment overrides. Called once at start.
void Load();
/// The console's number for the game language chosen now (Windows' when none is).
int EohGameLanguage();
/// The menu's language while the player has not chosen one (SpartanUi::Languages index): the launcher's
/// (SPARTAN_UI_LANGUAGE) or, without it, the one the game runs in.
int DefaultUiLanguage();
/// Checks the loaded choice before the first frame; unsupported FSR 4 uses FSR 3.1.
void ConfigureUpscalerSupport(bool fsr4, bool fsr411, const char* fsr411_problem = nullptr);
/// Startup-patched scene dimensions cannot change until run.sh prepares a new image.
bool FixedRenderSession();
int RenderPreset();
bool ResolutionNeedsRestart();
/// A startup graphics option differs from the one this launch started with.
bool GraphicsNeedRestart();
/// The player's engine rate: engine_fps, up to what this launch's patch allows.
int EngineFpsChosen();
/// The engine rate in effect: EngineFpsChosen(), up to the QTE cap while auto_safe_fps is on.
int EngineFpsNow();
/// Present thread, every vblank: writes EngineFpsNow() into the game once the game has set its
/// own rate (a frame rate patch applied), when they differ.
void SyncEngineFps();
/// R3 + L1 + R1 / F9: the rate after EngineFpsChosen() (saved); 0 when this launch cannot change it.
int CycleEngineFps();
/// Writes the file (menu changes).
void Save();

/// Render resolution divisor of a preset (1.0 native, 1.5 quality, ...).
float PresetScale(int preset);
const char* PresetName(int preset);
/// The game's render size for a preset at an output size (tests/upscale_render_sizes.txt, the
/// launcher's upscale_render_size): even, never the game's 1920x1080 nor the output size.
std::pair<int, int> UpscaleRenderSize(int preset, int width, int height);
const char* UpscalerName(int upscaler);

} // namespace SpartanSettings
