/* C interface of the GPU library (gpu/): shadPS4's Liverpool/Vulkan video core,
 * GnmDriver, VideoOut and kernel event queues, adapted to the native loader. */
#ifndef SPARTANGPU_H
#define SPARTANGPU_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    const char *title;          /* window title */
    const char *serial;         /* CUSA id, names the pipeline cache */
    const char *user_dir;       /* pipeline cache/logs directory */
    uint32_t sdk_version;       /* from the eboot's procparam */
    uint32_t psf_attributes;    /* param.sfo ATTRIBUTE */
    int32_t width, height;      /* initial window size */
    const char *game_dir;       /* game folder (/app0): shader code for the shader preparation */
} SpartanGpuConfig;
/* Registers kernel event queues (needed with or without graphics). */
void spartanportgpu_register_kernel(void);
/* Creates window, Vulkan device, presenter and GPU command processor. */
int spartanportgpu_init(const SpartanGpuConfig *config);
/* Names the game for the shadPS4 code without starting graphics (--cpu-only runs; online mode
 * needs the serial before the imports are bound). Does nothing once spartanportgpu_init ran. */
void spartanportgpu_set_game_info(const SpartanGpuConfig *config);
/* Unless SPARTAN_CACHE_FLUSH_ON_EXIT=0: waits at most two seconds for queued shader-cache
 * writes before window close, guest exit or restart skips destructors. */
void spartanportgpu_flush_cache(void);
/* Runs once, first, in spartanportgpu_flush_cache (window close, Exit to Desktop, restart):
 * online mode gives the router's port back there (2026-12-14). */
void spartanportgpu_set_exit_hook(void (*hook)(void));
/* Function for an imported NID ("NID#lib#mod"), or 0 when the GPU library does not provide it. */
uintptr_t spartanportgpu_resolve(const char *scoped_nid);
/* Called first by the loader's SIGSEGV handler: 1 when a GPU page-tracking fault was handled. */
int spartanportgpu_handle_fault(void *ucontext, void *address);
/* SPARTAN_WRITE_LOG=1: prints the logged GPU-side writes to guest memory near the fault. */
void spartanportgpu_dump_guest_writes(void *ucontext);
/* Keyboard text entry through the game window (IME dialog). begin returns 0 when
 * no window exists; poll returns 0 typing, 1 confirmed, 2 cancelled (UTF-8 text). */
int spartanportgpu_text_input_begin(const char *initial_utf8, const char *prompt_utf8);
int spartanportgpu_text_input_poll(char *out_utf8, uint64_t size);
/* A list for the player to choose from, drawn over the game (save list). images: a PNG path per
 * item drawn beside it (NULL array or entry: none). begin: 0 when no window exists.
 * poll: -1 while open, -2 cancelled, else the chosen index. */
int spartanportgpu_choice_begin(const char *title, const char *const *items, const char *const *images, int count, int focus);
int spartanportgpu_choice_poll(void);
/* Test runs: answers the open list as the player would (an item's index, or -2 to cancel). */
void spartanportgpu_choice_answer(int index);
/* Game > Friends in the menu (online builds): the network library's friend functions (spartanportnet_friends_list,
 * _friend_request, _friend_remove). Without them the menu has no Friends section. */
void spartanportgpu_set_friends(int (*list)(char (*names)[17], int *kinds, int most),
                                int (*request)(const char *name), int (*remove)(const char *name));
/* Confirmation with a separate preview of the new save; PNG data is decoded before returning. */
int spartanportgpu_choice_confirm(const char *title, const char *const *items, int count, int focus,
                                 const unsigned char *png, uint64_t size, const char *caption, const char *unavailable);
/* 1 while the in-game settings menu is open: the game's pad input is held neutral. */
int spartanportgpu_overlay_captures_input(void);
/* Game threads: returns once the game is no longer paused by the menu or the trophy list. */
void spartanportgpu_wait_while_paused(void);
/* Photo Mode (Eyes of Heaven, src/probe.c eoh_photo_frame, once a game frame). _report: what is possible now, one of
 * SPARTAN_PHOTO_*; every other value than READY also ends a running one. _wanted: 1 while the player has it on,
 * 2 when the menu is not over it either.
 * _presses: SPARTAN_PHOTO_NEXT / _RESET bits pressed since the last call. _ask: as the player's button would (tests).
 * _hold_sound: 1 keeps the game's sound waiting where it hands in a buffer. */
enum { SPARTAN_PHOTO_NONE=0, SPARTAN_PHOTO_READY=1, SPARTAN_PHOTO_NO_SCENE=2, SPARTAN_PHOTO_ONLINE=3 };
enum { SPARTAN_PHOTO_NEXT=1, SPARTAN_PHOTO_RESET=2, SPARTAN_PHOTO_PICTURE=4 };
void spartanportgpu_photo_report(int possible);
int spartanportgpu_photo_wanted(void);
unsigned spartanportgpu_photo_presses(void);
void spartanportgpu_photo_ask(int on, unsigned presses);
void spartanportgpu_photo_hold_sound(int on);
/* Controller vibration strength set in the menu, 0 (off) to 100 (the game's own). */
int spartanportgpu_vibration_percent(void);
/* Menu confirm button: 0 Cross confirms, Circle cancels; 1 Circle confirms, Cross cancels. */
int spartanportgpu_menu_confirm_swap(void);
/* Controls > Button mapping: a number that changes whenever the maps do, and the maps themselves in
 * the SPARTAN_PAD_MAP / SPARTAN_KEY_MAP form (only the moved buttons; empty: the defaults). */
unsigned spartanportgpu_button_maps_version(void);
void spartanportgpu_button_maps(char *pad, size_t pad_size, char *keys, size_t keys_size);
/* Eyes of Heaven: 1 when the menu's 60 FPS setting (spartanport.ini eoh_60fps) is on. Read once
 * at start by src/probe.c (eoh_frame_interval), after spartanportgpu_init. */
int spartanportgpu_eoh_60fps(void);
/* Eyes of Heaven: the console language this launch tells the game (spartanport.ini eoh_game_language, or
 * Windows' own when it is empty): 1 English, 2 French, 3 Spanish, 5 Italian. */
int spartanportgpu_eoh_game_language(void);
/* Eyes of Heaven: the byte of the menu's Fast menus setting (spartanport.ini eoh_fast_menus), 1 when
 * on. Live: src/probe.c reads it every frame at 60 FPS. */
const volatile unsigned char *spartanportgpu_eoh_fast_menus_flag(void);
/* This launch's motion blur choice: 0 Full, 1 Reduced, 2 Off (SpartanSettings::EohMotionBlur). */
int spartanportgpu_eoh_motion_blur(void);
/* Options > Cheats (Eyes of Heaven): the live "full HH gauge" byte, and whether the loader found the code. */
const volatile unsigned char *spartanportgpu_eoh_full_gauge_flag(void);
void spartanportgpu_eoh_cheats_status(int supported);
/* Eyes of Heaven live bytes: the stage finish test switch (SPARTAN_EOH_SITUATION_TEST) and Options > General "Skip start-up logos". */
const volatile unsigned char *spartanportgpu_eoh_always_finish_flag(void);
const volatile unsigned char *spartanportgpu_eoh_skip_logos_flag(void);
/* Eyes of Heaven: Options > General "Discord status" (live byte). */
const volatile unsigned char *spartanportgpu_eoh_discord_flag(void);
/* Eyes of Heaven cheats (live bytes): health for team 0 / the other team, team 0's abilities always ready. */
const volatile unsigned char *spartanportgpu_eoh_health_team_flag(void);
const volatile unsigned char *spartanportgpu_eoh_health_other_flag(void);
/* Options > Cheats (Eyes of Heaven), live bytes: the other team's HH gauge full; what its computer
 * fighters do (0 play, 1 stand still, 2 guard, 3 keep jumping). */
const volatile unsigned char *spartanportgpu_eoh_full_gauge_other_flag(void);
const volatile unsigned char *spartanportgpu_eoh_cpu_still_flag(void);
const volatile unsigned char *spartanportgpu_eoh_partner_still_flag(void);
const volatile unsigned char *spartanportgpu_eoh_abilities_ready_flag(void);
/* Options > Cheats, "Damage display" (live byte), and its numbers: what the last hit took, the combo's total and
 * hits, the best combo of this fight, and whether the combo is still going. `last` below 0: no fight, nothing is drawn. */
const volatile unsigned char *spartanportgpu_eoh_damage_display_flag(void);
void spartanportgpu_eoh_damage_shown(int last, int total, int hits, int best, int running);
/* Practice, "Button display" (live byte), and its list (src/eoh_buttons.h, EohHeld): `count` rows, the newest first;
 * `held`: the newest is still down. No rows: nothing is drawn. */
const volatile unsigned char *spartanportgpu_eoh_button_display_flag(void);
void spartanportgpu_eoh_buttons_shown(const void *rows, int count, int held);
/* Eyes of Heaven save cheats (Options > Cheats buttons): press counts, and the gold to show in the menu. */
unsigned spartanportgpu_eoh_gold_presses(void);
unsigned spartanportgpu_eoh_unlock_presses(void);
void spartanportgpu_eoh_gold_shown(int gold);
/* Eyes of Heaven mods (src/probe.c eoh_mods_install): the mods folder and the archives loaded in this
 * launch (file names, one per line). Shows Options > Game > Mods. */
void spartanportgpu_eoh_mods_report(const char *dir, const char *loaded);
/* Eyes of Heaven: what this launch runs at (1 60 FPS, 0 30 FPS) and whether
 * SPARTAN_EOH_FRAME_INTERVAL chose it rather than the menu. Shows the menu's 60 FPS row. */
void spartanportgpu_eoh_60fps_status(int applied, int forced);
/* Online: the port's own "hello" between copies (gpu/shadps4/core/net/p2p_transport.cpp). _set gives
 * this copy's (at most 64 bytes, sent 4 times a second to every copy seen sending the game's P2P
 * traffic); _heard copies the hellos heard in the last max_age_ms (entry_size bytes each, zero-filled)
 * and returns how many, and *peers gets how many copies were about in that time, hello or not. */
void spartanportgpu_net_hello_set(const void *data, int size);
int spartanportgpu_net_hello_heard(int max_age_ms, unsigned char *out, int entry_size, int max_entries, int *peers);
/* Online: 1 drops all the game's traffic from other copies (hellos still go both ways), so the game ends the room as a
 * lost connection; 0 lets it through again. Used to refuse a match (src/probe.c eoh_mode_refuse). */
void spartanportgpu_net_refuse(int on);
/* Bad-connection tests (src/probe.c SPARTAN_NET_TEST_TROUBLE): 1 = a pulled cable (no packet in or out); hold = what
 * this copy sends waits ms milliseconds, then goes out in order (a lag spike). */
void spartanportgpu_net_test_cut(int on);
void spartanportgpu_net_test_hold(int ms);
/* Loss bursts for total_ms: nothing in or out for bad_ms, then good_ms normal, again and again. */
void spartanportgpu_net_test_loss(int total_ms, int bad_ms, int good_ms);
/* Eyes of Heaven: "60 FPS only" online (ini eoh_online_60_only); live. */
int spartanportgpu_eoh_online_60_only(void);
/* Eyes of Heaven: the menu's draw size (spartanport.ini eoh_render_size); returns 0 for the game's
 * own 1920x1080. Read once at start by src/probe.c (eoh_render_size). */
int spartanportgpu_eoh_render_size(int *width, int *height);
/* Eyes of Heaven: the size this launch draws at and whether SPARTAN_EOH_RENDER_SIZE chose it
 * rather than the menu. Shows the menu's resolution row. */
void spartanportgpu_eoh_render_size_status(int width, int height, int forced);
/* Native Display menu: query (0) or toggle (1); returns 0 off, 1 on, 2 unsupported. */
int spartanportgpu_enemy_health_bar(int toggle);
/* Native Cheats: f00+i query/f10+i toggle (8 cheats); f20+i text/f30+i decrease/f40+i increase/
 * f50+i slider position (6 multipliers); f60 resets multipliers. Graphics Settings: f70+i query,
 * f80+i decrease/f90+i increase (5 controls), fa3 strength position, fb0 defaults. Live Graphics:
 * f75+i query, f85+i toggle or next step, f95 previous step (0 texture quality, 1 shadows,
 * 2 motion blur, 3 bloom; ids in src/graphics_hook.h).
 * Controls: fa4+i query/faa+i decrease/fb1+i increase/fb8+i selected query (6 controls),
 * fb7 restores only the port's controls defaults.
 * Display: fc0+i query/fd0+i decrease/fe0+i increase/ff0+i selected query (8 controls;
 * formatted text), fc9 restart available, fcb confirmed restart request (1 when saved).
 * Text results are stable pointers. */
uint64_t spartanportgpu_native_setting(unsigned function);
/* Master volume of the game's audio set in the menu, 0 to 200 percent (100: the game's own mix;
 * more is boosted behind a soft limiter). Read for every audio buffer. */
int spartanportgpu_audio_volume_percent(void);
/* Speaker layout for the game's 7.1 audio, set in the menu or spartanport.ini (audio_channels):
 * 0 automatic (the device's), 1 stereo, 2 5.1, 3 7.1. Read when an audio port is opened. */
int spartanportgpu_audio_channels(void);
/* SDL_InitSubSystem(SDL_INIT_AUDIO) for every caller in the process (runtime AudioOut, trophy sound),
 * one at a time: SDL's subsystem count is not thread-safe, and a second caller during the first's
 * driver setup gets true with no driver yet, so its streams fail and the game runs silent. */
int spartanportgpu_audio_init(void);
/* R3 + L1 + R1 (pad) or F9: the next engine frame rate (60, 100, 120, 144, 180, 240), applied live. */
void spartanportgpu_engine_fps_cycle(void);
/* The pad thread during a QTE (src/runtime_pad.c): caps the engine frame rate at fps, 0 for no cap.
 * Only stores it (no lock): the present thread applies it within a vblank, unless the menu's
 * auto_safe_fps is off, and engine_fps (saved) never changes. */
void spartanportgpu_engine_fps_cap(int fps);
/* For the log line of the next cap: the prompt kinds counting (SPARTAN_QTE_KIND_* bits, src/qte_hook.h)
 * and the prompt type (+0x10 of the QTE block) when the update counts, else -1. */
void spartanportgpu_engine_fps_cap_qte(unsigned kinds, int type);
/* The cap has been held 20 s: logged once, with the kinds still counting (a hook that also runs
 * outside prompts would keep the game at 60). */
void spartanportgpu_engine_fps_cap_held(unsigned kinds);
/* The video decoder handed the game a picture: a cutscene is on screen (the presenter draws
 * black bars outside its 16:9 picture when the render resolution is not 16:9). */
void spartanportgpu_movie_picture(void);
/* Mouse movement in px that counts as one step of a stick prompt, set in the menu. */
int spartanportgpu_mouse_prompt_distance(void);
/* The pause key (touchpad right) was pressed: it lets go of the mouse lock, or takes it back. */
void spartanportgpu_mouse_pause_key(void);
/* L2 aim with the mouse, set in the menu: 0 relative (follows movement), 1 absolute. */
int spartanportgpu_mouse_aim_style(void);
/* Eyes of Heaven's mouse camera: its speed in percent, 0 when the key layout has none. */
int spartanportgpu_mouse_camera(void);
/* L2 aim sensitivity in percent (10 to 200), set in the menu. */
int spartanportgpu_mouse_aim_sensitivity(void);
/* Frames the game has submitted for display so far (stall reports, src/runtime_thread.c). */
unsigned long long spartanportgpu_frames_submitted(void);
/* Number of symbols registered by the vendored libraries (diagnostics). */
unsigned spartanportgpu_symbol_count(void);
/* Yields of threads waiting for guest memory copies (CPU report, #209). */
unsigned long long spartanportgpu_copy_yields(void);
/* Rollback step R2: saves (0) or puts back (1) the compute rings' read positions (slot 0 to 15).
 * 0: the GPU did not get idle. */
int spartanportgpu_rewind_rings(int slot, int restore);
/* Rollback: frames submitted while this is on are neither drawn nor shown. */
void spartanportgpu_hide_frames(int on);
/* Trophy notice (any thread), in the theme chosen in the menu. id: the trophy's (-1: a plain notice),
 * title: its name, detail: its description (null or empty: none), png: its icon (PNG bytes; null: a
 * drawn medal). */
void spartanportgpu_toast_trophy(int id, const char *title, const char *detail, const unsigned char *png,
                                 uint64_t png_size);
void spartanportgpu_toast_icon(const char *text, const unsigned char *png, uint64_t png_size);
void spartanportgpu_toast(const char *text);
/* The port's own message (any thread), in the notice corner for 8 s: a small heading ("ONLINE"), a title and a line
 * under it; no trophy icon. */
void spartanportgpu_notice(const char *heading, const char *title, const char *detail);
/* The same for the given seconds (1-600); _clear fades out every such message now. */
void spartanportgpu_notice_for(const char *heading, const char *title, const char *detail, int seconds);
void spartanportgpu_notice_clear(void);
/* 1 while the player is in the online part of the game: the settings menu never pauses it there. */
void spartanportgpu_online(int on);
/* The in-game trophy list (F8 / R3+R2) and the notice labels, handed over once by the runtime.
 * labels: texts of the window and of the notice (null or empty: English). items: the trophies in
 * the order of the list (their strings and png stay valid). unlocked: four 32-bit words, bit
 * id % 32 of word id / 32 set for an unlocked trophy, read live. */
typedef struct {
    const char *heading, *notice, *status_unlocked, *status_locked;
    const char *filter_all, *filter_unlocked, *filter_locked;
    const char *counter; /* "{} of {} unlocked" */
    const char *hint;    /* the keys */
    const char *notifications;                        /* the second page: the notification options */
    const char *order_list, *order_common, *order_rare; /* the orders of the list */
    const char *rarity;                               /* "{}% of players" */
    const char *common, *rare, *very_rare, *ultra_rare; /* the rarity tiers */
    const char *hint_order, *hint_notifications;      /* the keys of the order and of the second page */
} SpartanGpuTrophyLabels;
typedef struct {
    int id;
    const char *name, *detail;
    const unsigned char *png;
    uint64_t png_size;
} SpartanGpuTrophyInfo;
void spartanportgpu_trophy_setup(const SpartanGpuTrophyLabels *labels, const SpartanGpuTrophyInfo *items, int count,
                          const volatile uint32_t *unlocked);
#ifdef __cplusplus
}
#endif
#endif
