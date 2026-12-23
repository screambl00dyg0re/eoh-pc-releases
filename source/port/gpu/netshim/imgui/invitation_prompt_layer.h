// spartanport: shadPS4 shows a received session invitation as an on-screen Accept/Decline box
// (standing in for the PS4 system UI). Here Push() keeps it for the port's own box
// (spartanport_net_invite.cpp, spartanportnet_invite_arrived/answer). Same interface as shadPS4 src/imgui.
#pragma once
#include <string>
#include "common/types.h"

namespace ImGui::InvitationPrompt {
void Push(s32 user_id, std::string invitation_id, std::string session_id, std::string from_npid);
void Dismiss(const std::string& invitation_id);
void Register();
void Unregister();
} // namespace ImGui::InvitationPrompt
