// spartanport: see imgui/shadnet_notifications_layer.h.
#include <atomic>
#include <cstdio>
#include "imgui/shadnet_notifications_layer.h"

namespace ImGui::ShadNetNotify {
namespace {
std::atomic<void (*)(const char*, const char*)> g_screen_hook{nullptr};
}
void SetScreenHook(void (*hook)(const char* title, const char* detail)) {
    g_screen_hook.store(hook);
}
std::string ChangeNameSteps() {
    // The launcher asks for the name (Eyes of Heaven.exe, Your name) and keeps it in user\online-name.txt.
    return "To pick another name, close the game and choose Change next to Your name in the launcher.";
}
void Push(Kind kind, std::string title, std::string text) {
    static const char* names[] = {"friend request", "friend new", "friend lost", "online", "info", "warning",
                                  "online off"};
    std::fprintf(stderr, "Online: [%s] %s%s%s\n", names[int(kind)], title.c_str(), title.empty() ? "" : ": ",
                 text.c_str());
    std::fflush(stderr);
    // A friend request and a new friend show too: they are answered in the port's menu (Game > Friends, F1).
    // "X is online" and a lost friend stay in the log.
    auto* hook = g_screen_hook.load();
    if (!hook) {
        return;
    }
    switch (kind) {
    case Kind::FriendRequest:
        hook("Friend request", (text + ". To answer, open the port's menu (F1, or R3 + L2): Game > Friends.").c_str());
        break;
    case Kind::FriendNew:
        hook("New friend", text.c_str());
        break;
    case Kind::Off:
        hook("Online play is off", text.c_str()); // this exact title brings it back at the online menu
        break;
    case Kind::Info:
    case Kind::Warning:
        hook(title.empty() ? "Online" : title.c_str(), text.c_str());
        break;
    default:
        break;
    }
}
void Push(Kind kind, std::string text) {
    Push(kind, std::string{}, std::move(text));
}
} // namespace ImGui::ShadNetNotify
// Received invitations: spartanport_net_invite.cpp.
