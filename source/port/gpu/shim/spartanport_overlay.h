// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: in-game settings menu (Dear ImGui), drawn by the presenter into the swapchain image
// after the game frame, at display resolution. Insert (keyboard) or R3+L2 (gamepad) opens it;
// while it is open the game gets no pad/keyboard input. Settings live in spartanport_settings.h.

#pragma once

#include <string>
#include <vector>
#include "common/types.h"
#include "spartanport_png.h"
#include "video_core/renderer_vulkan/vk_common.h"

union SDL_Event;
struct SDL_Window;

namespace Vulkan {
class Instance;
}

namespace SpartanOverlay {

/// Present thread, once: the ImGui context and its Vulkan backend.
void Init(const Vulkan::Instance& instance, vk::Format format, u32 image_count);

/// Window thread, for every SDL event: true when the menu consumed it.
bool HandleEvent(const SDL_Event& event);
/// Turns SDL text input on while the menu edits a value (window thread, once per poll).
void UpdateTextInput(SDL_Window* window);

/// Start-up loading screen (pipeline cache warm-up): `total` 0 shows no count.
void SetLoading(bool active, u32 done, u32 total);
/// Background cache warm-up: a small corner note while the game runs; `total` 0 hides it.
void SetBackgroundLoading(u32 done, u32 total);
/// Saved shaders read into memory at start (any thread): a lower-right note; `total` 0 hides it.
void SetShaderPrefetch(u32 done, u32 total);
/// GPU thread, when shader translations start or finish: `pending` still running, `started`
/// new since the last call. A lower-right note shows while any run and 2 s after.
void NoteShaderCompiles(u32 pending, u32 started);

/// Whether anything is drawn this frame (menu open or FPS counter on).
bool Visible();

/// Any thread: a short message in the lower right corner (a saved screenshot).
void ShowNotice(const std::string& text, int milliseconds = 3000);

/// Any thread (R3 + L1 + R1, F9): the next engine frame rate (60, 100, 120, 144, 180, 240), said on screen.
void CycleEngineFps();

/// Present thread: draws into `view` (layout ColorAttachmentOptimal).
void Render(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2D extent);

/// The menu is open or a text entry is shown: the game's input is held neutral.
bool CapturesInput();

/// Photo Mode has the controls: it is on and neither the menu nor the trophy list is over it.
bool PhotoControls();

/// The menu or the trophy list is open and the player keeps the game stopped meanwhile
/// (SpartanSettings::pause_game): the present thread draws the last frame again for the overlay. Never online.
bool GamePaused();

/// Game threads, where they hand in a frame or a sound buffer: waits while GamePaused().
void WaitWhilePaused();
/// The game's sound thread: waits while Photo Mode holds the sound (a cutscene's voices stay with its picture).
void WaitForPhoto();

/// Window thread: the game's text dialog (sceImeDialog). Shown as a box on screen until
/// `active` is false; typing goes to the window (sdl_window), the box only displays it.
void SetTextEntry(bool active, const std::string& prompt, const std::string& text);

/// The game's save list: shown until the player chooses (arrows/D-pad, Enter/Cross) or
/// cancels (Esc/Circle). `pictures`: one per item (empty = none), drawn beside its text.
/// PollChoice: -1 while open, -2 cancelled, else the chosen index.
void BeginChoice(const std::string& title, const std::vector<std::string>& items,
                 std::vector<SpartanPng::Image> pictures, int focus,
                 const std::string& preview_label = {}, SpartanPng::Image preview = {});
int PollChoice();
/// Test runs: answers the open list as the player would (an item's index, or -2 to cancel).
void AnswerChoice(int index);

/// Game > Friends (online builds): the network library's friend functions. list: up to `most` names and kinds
/// (0 friend offline, 1 online, 2 asks to be a friend, 3 asked by this player, 4 played together); request: send
/// a request or accept one; remove: remove a friend, decline or cancel a request. Without them no Friends section.
struct FriendFunctions {
    int (*list)(char (*names)[17], int* kinds, int most) = nullptr;
    int (*request)(const char* name) = nullptr;
    int (*remove)(const char* name) = nullptr;
};
void SetFriends(const FriendFunctions& functions);

} // namespace SpartanOverlay
