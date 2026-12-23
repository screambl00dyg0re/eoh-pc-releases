// spartanport: shadPS4 shows shadNet events as on-screen toasts. Here they go to the log as "Online:" lines, and
// the ones for the player also go to the screen through the hook the game sets (spartanportnet_set_notice_hook):
//   Off      online play stays off for this session: titled "Online play is off", and the game shows it again
//            when the player opens the online menu (probe.c eoh_net_notice)
//   Info, Warning   titled "Online", or with the title given
//   FriendRequest, FriendNew   answered in the port's menu
// Each message says what happened and what to do (connection-messages-2026-12-17.md in the notes).
#pragma once
#include <string>

namespace ImGui::ShadNetNotify {
enum class Kind { FriendRequest, FriendNew, FriendLost, Online, Info, Warning, Off };
void Push(Kind kind, std::string text);
void Push(Kind kind, std::string title, std::string text);
void SetScreenHook(void (*hook)(const char* title, const char* detail));
// How to choose another online name, for the messages that ask for one (kept in one place for the launcher).
std::string ChangeNameSteps();
} // namespace ImGui::ShadNetNotify
