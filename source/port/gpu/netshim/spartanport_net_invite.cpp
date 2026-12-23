// spartanport: session invitations (release checklist item 10). The game's "Invite a Friend" opens the
// PS4 InvitationDialog (runtime_services.c), which sends through NpHandler::SendSessionInvitation; a received
// invitation arrives as a shadNet push (np_handler_web_api.cpp) and is kept until the player answers it.
// Accepting posts the PS4 system event SESSION_INVITATION, which the game reads with
// sceSystemServiceReceiveEvent (runtime_services.c) and then joins the inviter's room by itself.
// The people offered in the invite list: shadNet friends, then the players met in rooms, which this file keeps
// in <user dir>/online-players.txt (np_matching2_internal.cpp reports every other room member).
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include "core/libraries/np/np_handler/np_handler.h"
#include "core/libraries/system/systemservice.h"
#include "imgui/invitation_prompt_layer.h"
#include "imgui/shadnet_notifications_layer.h"
#include "spartanport_players_met.h"
#include "../spartanportnet.h"

namespace {
struct Arrived {
    s32 user_id;
    std::string invitation_id, session_id, from;
    std::chrono::steady_clock::time_point at;
};
std::mutex g_mutex;
std::deque<Libraries::SystemService::OrbisSystemServiceEvent> g_events; // for sceSystemServiceReceiveEvent
std::deque<Arrived> g_arrived;                                           // invitations not answered yet
std::atomic<int> g_send_state{-2};                                       // -2 none, 0 sending, 1 sent, -1 failed, -3 unknown name
// An invitation not answered for this long is dropped: the room it was for has most likely ended.
constexpr auto kInviteKeep = std::chrono::minutes(15);

void Log(const std::string& text) {
    std::fprintf(stderr, "Online: %s\n", text.c_str());
    std::fflush(stderr);
}

// Players met: the newest first, at most kMetMost, each with the day ("2026-12-15") they last shared a room.
constexpr size_t kMetMost = 20;
std::mutex g_met_mutex;
std::vector<std::pair<std::string, std::string>> g_met;
std::string g_met_file; // empty until spartanportnet_start names the user folder

// A PSN online ID: 3 to 16 letters, digits, '-' or '_'.
bool ValidName(const std::string& name) {
    if (name.size() < 3 || name.size() > 16) return false;
    return std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

std::string Today() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char day[16];
    std::strftime(day, sizeof day, "%Y-%m-%d", &local);
    return day;
}

std::string OwnName() {
    const auto id = Libraries::Np::NpHandler::GetInstance().GetOnlineId(1);
    return std::string(id.data, strnlen(id.data, sizeof id.data));
}

// Called with g_met_mutex held.
void SaveMet() {
    if (g_met_file.empty()) return;
    std::ofstream out(g_met_file, std::ios::binary | std::ios::trunc);
    if (!out) return;
    out << "# Players met online, newest first (name, then the day of the last shared room). The invite list shows them.\n";
    for (const auto& [name, day] : g_met) out << name << '\t' << day << '\n';
}

void Answer(s32 user_id, std::string invitation_id, bool accept) {
    std::thread([user_id, invitation_id, accept] {
        auto& np = Libraries::Np::NpHandler::GetInstance();
        if (!accept) {
            np.DeclineSessionInvitation(user_id, invitation_id);
            Log("invitation " + invitation_id + " declined");
            return;
        }
        const bool ok = np.AcceptSessionInvitation(user_id, invitation_id);
        Log(ok ? "invitation " + invitation_id + " accepted: the game joins the session"
               : "invitation " + invitation_id + " could not be accepted (expired or gone)");
        if (!ok) {
            ImGui::ShadNetNotify::Push(ImGui::ShadNetNotify::Kind::Info,
                                       "That invitation has expired. Ask the player to invite you again.");
        }
    }).detach();
}
} // namespace

void SpartanNetPlayersLoad(const char* user_dir) {
    std::lock_guard lock(g_met_mutex);
    g_met_file = std::string(user_dir && *user_dir ? user_dir : ".") + "/online-players.txt";
    g_met.clear();
    std::ifstream in(g_met_file, std::ios::binary);
    std::string line;
    while (std::getline(in, line) && g_met.size() < kMetMost) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const size_t tab = line.find('\t');
        std::string name = line.substr(0, tab), day = tab == std::string::npos ? "" : line.substr(tab + 1);
        if (!ValidName(name)) continue;
        if (std::none_of(g_met.begin(), g_met.end(), [&](const auto& m) { return m.first == name; }))
            g_met.emplace_back(std::move(name), std::move(day));
    }
}

// Runs on the matching threads, inside their room handling: nothing here may wait on NpHandler (the player's own
// name is left out when the list is read instead).
void SpartanNetPlayerMet(const std::string& name) {
    if (!ValidName(name)) return;
    std::lock_guard lock(g_met_mutex);
    const std::string day = Today();
    const auto it = std::find_if(g_met.begin(), g_met.end(), [&](const auto& m) { return m.first == name; });
    if (it == g_met.begin() && it != g_met.end() && it->second == day) return; // nothing new to write
    if (it != g_met.end()) g_met.erase(it);
    else Log("met " + name + " (kept for the invite list)");
    g_met.insert(g_met.begin(), {name, day});
    if (g_met.size() > kMetMost) g_met.resize(kMetMost);
    SaveMet();
}

// Friends for the port's menu (Game > Friends): friends (online first), requests to this player, requests this
// player sent, then players met who are none of these. Blocked players are left out.
extern "C" int spartanportnet_friends_list(char (*names)[17], int* kinds, int most) {
    if (!names || !kinds || most <= 0) return 0;
    const auto state = Libraries::Np::NpHandler::GetInstance().GetFriendList(1);
    const std::string own = OwnName();
    int count = 0;
    const auto add = [&](const std::string& name, int kind) {
        if (count >= most || !ValidName(name) || name == own) return;
        if (std::find(state.blocked.begin(), state.blocked.end(), name) != state.blocked.end()) return;
        for (int i = 0; i < count; ++i) {
            if (name == names[i]) return;
        }
        std::snprintf(names[count], sizeof names[count], "%s", name.c_str());
        kinds[count++] = kind;
    };
    for (const auto& f : state.friends) {
        if (f.online) add(f.npid, 1);
    }
    for (const auto& f : state.friends) {
        if (!f.online) add(f.npid, 0);
    }
    for (const auto& n : state.requests_received) add(n, 2);
    for (const auto& n : state.requests_sent) add(n, 3);
    std::lock_guard lock(g_met_mutex);
    for (const auto& m : g_met) add(m.first, 4);
    return count;
}

// Sends a friend request, or accepts the one this player received from `name` (shadNet: both asked = friends).
extern "C" int spartanportnet_friend_request(const char* name) {
    if (!name || !ValidName(name)) return 0;
    const s32 r = Libraries::Np::NpHandler::GetInstance().SendFriendRequest(1, name);
    Log(std::string("friend request to ") + name + (r == 0 ? " sent" : " not sent (signed out)"));
    return r == 0;
}

// Removes a friend, or declines / cancels a request.
extern "C" int spartanportnet_friend_remove(const char* name) {
    if (!name || !ValidName(name)) return 0;
    const s32 r = Libraries::Np::NpHandler::GetInstance().RemoveFriend(1, name);
    Log(std::string("friend ") + name + (r == 0 ? " removed (or request declined)" : " not removed (signed out)"));
    return r == 0;
}

extern "C" int spartanportnet_invite_people(char (*names)[17], char (*notes)[64], int most) {
    if (!names || !notes || most <= 0) return 0;
    int count = 0;
    const std::string own = OwnName();
    const auto add = [&](const std::string& name, const std::string& note) {
        if (count >= most || !ValidName(name) || name == own) return;
        for (int i = 0; i < count; ++i) {
            if (name == names[i]) return;
        }
        std::snprintf(names[count], sizeof names[count], "%s", name.c_str());
        std::snprintf(notes[count], sizeof notes[count], "%s", note.c_str());
        ++count;
    };
    const auto friends = Libraries::Np::NpHandler::GetInstance().GetFriendList(1).friends;
    for (const bool online : {true, false}) {
        for (const auto& f : friends) {
            if (f.online == online) add(f.npid, online ? "Friend, online now" : "Friend, offline");
        }
    }
    std::lock_guard lock(g_met_mutex);
    for (const auto& [name, day] : g_met) {
        add(name, day.empty() ? "Played together" : "Played together on " + day);
    }
    return count;
}

namespace Libraries::SystemService {
void PushSystemServiceEvent(const OrbisSystemServiceEvent& event) {
    std::lock_guard lock(g_mutex);
    if (g_events.size() < 16) g_events.push_back(event);
}
} // namespace Libraries::SystemService

namespace ImGui::InvitationPrompt {
void Push(s32 user_id, std::string invitation_id, std::string session_id, std::string from_npid) {
    // Kept for the player's Accept/Decline box (src/probe.c eoh_invite_frame, which also answers it by itself in
    // tests: SPARTAN_NET_TEST_ACCEPT_INVITES).
    Log("invitation " + invitation_id + " from " + from_npid + " (session " + session_id + ")");
    std::lock_guard lock(g_mutex);
    for (auto& a : g_arrived) {
        if (a.invitation_id == invitation_id) return;
    }
    // A newer invitation from the same player replaces the older one (a host who sends again).
    g_arrived.erase(std::remove_if(g_arrived.begin(), g_arrived.end(),
                                   [&](const Arrived& a) { return a.from == from_npid; }),
                    g_arrived.end());
    g_arrived.push_back({user_id, std::move(invitation_id), std::move(session_id), std::move(from_npid),
                         std::chrono::steady_clock::now()});
    while (g_arrived.size() > 8) g_arrived.pop_front();
}
void Dismiss(const std::string& invitation_id) {
    std::lock_guard lock(g_mutex);
    for (auto it = g_arrived.begin(); it != g_arrived.end(); ++it) {
        if (it->invitation_id == invitation_id) {
            g_arrived.erase(it);
            return;
        }
    }
}
void Register() {}
void Unregister() {}
} // namespace ImGui::InvitationPrompt

extern "C" int spartanportnet_system_event(void* out) {
    if (!out) return 0;
    std::lock_guard lock(g_mutex);
    if (g_events.empty()) return 0;
    std::memcpy(out, &g_events.front(), sizeof(Libraries::SystemService::OrbisSystemServiceEvent));
    g_events.pop_front();
    return 1;
}

extern "C" int spartanportnet_system_event_count(void) {
    std::lock_guard lock(g_mutex);
    return static_cast<int>(g_events.size());
}

extern "C" int spartanportnet_invite_send_begin(const char* session_id, const char* const* names, int count,
                                                const char* message) {
    if (!session_id || !*session_id || !names || count <= 0 || g_send_state.load() == 0) return 0;
    std::vector<std::string> to;
    for (int i = 0; i < count; ++i) {
        if (names[i] && *names[i]) to.emplace_back(names[i]);
    }
    if (to.empty()) return 0;
    g_send_state = 0;
    std::thread([session = std::string(session_id), to, msg = std::string(message ? message : "")] {
        int status = 0;
        const bool ok = Libraries::Np::NpHandler::GetInstance().SendSessionInvitation(1, session, to, msg, &status);
        // HTTP 400 here: none of the names has an account on the server (a friend who was never online yet, or a
        // typing mistake; the owner's first invitation to a new player, 2026-12-19). Our request is otherwise fixed.
        const bool unknown = status == 400;
        std::string list;
        for (const auto& n : to) list += (list.empty() ? "" : ", ") + n;
        Log(ok ? "invitation sent to " + list : "invitation to " + list + (unknown ? " not sent: no such player on the server" : " could not be sent"));
        g_send_state = ok ? 1 : unknown ? -3 : -1;
    }).detach();
    return 1;
}

extern "C" int spartanportnet_invite_send_poll(void) {
    return g_send_state.load();
}

extern "C" int spartanportnet_invite_arrived(char* from, int from_size, char* invitation_id, int id_size) {
    std::lock_guard lock(g_mutex);
    const auto now = std::chrono::steady_clock::now();
    while (!g_arrived.empty() && now - g_arrived.front().at > kInviteKeep) {
        Log("invitation " + g_arrived.front().invitation_id + " from " + g_arrived.front().from +
            " dropped: not answered in 15 minutes");
        g_arrived.pop_front();
    }
    if (g_arrived.empty()) return 0;
    const auto& a = g_arrived.front();
    if (from && from_size > 0) std::snprintf(from, from_size, "%s", a.from.c_str());
    if (invitation_id && id_size > 0) std::snprintf(invitation_id, id_size, "%s", a.invitation_id.c_str());
    return 1;
}

extern "C" void spartanportnet_invite_answer(const char* invitation_id, int accept) {
    if (!invitation_id) return;
    s32 user_id = 1;
    {
        std::lock_guard lock(g_mutex);
        for (auto it = g_arrived.begin(); it != g_arrived.end(); ++it) {
            if (it->invitation_id == invitation_id) {
                user_id = it->user_id;
                g_arrived.erase(it);
                break;
            }
        }
    }
    Answer(user_id, invitation_id, accept != 0);
}
