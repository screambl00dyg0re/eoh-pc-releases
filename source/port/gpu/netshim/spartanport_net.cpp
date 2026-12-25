// spartanport: online mode. With SPARTAN_ONLINE=1 the runtime calls spartanportnet_start() before
// it resolves the game's imports; the network libraries (shadPS4's libSceNet, NetCtl, NpManager,
// NpMatching2, NpSignaling, NpCommon, Http, NpWebApi, NpAuth, NpScore, NpTus, NpUtility) then
// register into their own table, and runtime_resolve()
// asks spartanportnet_resolve() before its offline answers (runtime_services.c). Offline, nothing
// here runs.
//
// The player's shadNet account is kept in <user dir>/online.ini (name and a random password),
// created on the server the first time. SPARTAN_ONLINE_NAME picks the name; SPARTAN_ONLINE_ACCOUNT
// points at another account file (two copies on one PC need one each).
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>
#include <iterator>
#include "common/elf_info.h"
#include "common/singleton.h"
#include "core/emulator_settings.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/libs.h"
#include "core/libraries/net/net.h"
#include "core/libraries/net/net_p2p.h"
#include "core/libraries/net/net_upnp.h"
#include "core/libraries/net/net_util.h"
#include "core/user_manager.h"
#include "imgui/shadnet_notifications_layer.h"
#include "spartanport_match_id.h"
#include "spartanport_players_met.h"
#include "spartanport_shadnet_account.h"

namespace Libraries::Net { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::NetCtl { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::Np::NpCommon { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::Np::NpManager { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::Np::NpMatching2 { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::Np::NpSignaling { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::Http { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::Np::NpWebApi { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::Np::NpAuth { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::Np::NpScore { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::Np::NpTus { void RegisterLib(Core::Loader::SymbolsResolver* sym); }
namespace Libraries::Np::NpUtility { void RegisterLib(Core::Loader::SymbolsResolver* sym); }

namespace {

struct OnlineSymbol {
    std::string nid, library;
    uintptr_t address;
};
std::vector<OnlineSymbol> g_online;
bool g_started = false;
std::atomic<unsigned> g_routed{0};

void Note(const std::string& text) {
    std::fprintf(stderr, "Online: %s\n", text.c_str());
    std::fflush(stderr);
}

bool ValidName(const std::string& name) {
    if (name.size() < 3 || name.size() > 16) return false;
    for (char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

std::string RandomText(size_t length, const char* alphabet) {
    std::random_device device;
    const size_t count = std::strlen(alphabet);
    std::string out;
    for (size_t i = 0; i < length; ++i) out += alphabet[device() % count];
    return out;
}

struct Account {
    std::string name, password;
    std::string servers; // "host:port,host:port": servers this account is known to exist on
};

bool HasServer(const Account& account, const std::string& server) {
    return ("," + account.servers + ",").find("," + server + ",") != std::string::npos;
}

Account ReadAccount(const std::string& path) {
    Account account;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "name") account.name = value;
        if (key == "password") account.password = value;
        if (key == "servers") account.servers = value;
    }
    return account;
}

bool WriteAccount(const std::string& path, const Account& account) {
    std::ofstream out(path, std::ios::trunc);
    out << "; Eyes of Heaven PC port: your online account on the shadNet server.\n"
        << "; Keep this file; deleting it means a new account (and losing the name).\n"
        << "[online]\nname=" << account.name << "\npassword=" << account.password << "\n";
    if (!account.servers.empty()) out << "servers=" << account.servers << "\n";
    return bool(out);
}

void SplitServer(const std::string& server, std::string& host, u16& port) {
    const auto colon = server.rfind(':');
    host = colon == std::string::npos ? server : server.substr(0, colon);
    port = colon == std::string::npos ? 31313 : u16(std::strtoul(server.c_str() + colon + 1, nullptr, 10));
    if (port == 0) port = 31313;
}

// What shadPS4's InstallKernelIntegration (net_kernel.cpp) sets up, minus the file table: the
// game closes sockets with sceNetSocketClose, never with the kernel's close().
void InstallNetHooks() {
    using namespace Libraries::Net;
    SetKernelErrnoHook([](int orbis_errno) { *Libraries::Kernel::__Error() = orbis_errno; });
    SetSystemHooks({
        .is_online = [] { return EmulatorSettings.IsConnectedToNetwork(); },
        .mac_address =
            [](std::array<u8, 6>* mac) {
                auto* netinfo = Common::Singleton<NetUtil::NetUtilInternal>::Instance();
                if (!netinfo->RetrieveEthernetAddr()) return false;
                *mac = netinfo->GetEthernetAddr();
                return true;
            },
        // SPARTAN_P2P_PORT: the UDP port for game traffic (3658 like a PS4). A second copy on the
        // same PC moves to the next free port by itself.
        .p2p_port =
            [] {
                const char* v = std::getenv("SPARTAN_P2P_PORT");
                const long port = v && *v ? std::strtol(v, nullptr, 10) : 3658;
                return port > 0 && port <= 0xffff ? u16(port) : u16{3658};
            },
        .p2p_started =
            [](u16 port) {
                if (!EmulatorSettings.IsUPnPEnabled()) {
                    Note("game traffic on UDP port " + std::to_string(port) + " (UPnP off)");
                    return;
                }
                Note("game traffic on UDP port " + std::to_string(port) +
                     "; asking the router to forward it (UPnP)");
                auto& upnp = UPnPClient::Instance();
                upnp.Start();
                upnp.MapPortAsync(port);
            },
        .p2p_stopped = [](u16 port) { UPnPClient::Instance().UnmapPort(port); },
        .public_addr =
            [] {
                if (const u32 upnp = UPnPClient::Instance().GetExternalIp(); upnp != 0) return upnp;
                return Common::Singleton<NetUtil::NetUtilInternal>::Instance()->GetExternalIp();
            },
    });
}

void Sink(const char* nid, const char* library, u64 address) {
    g_online.push_back({nid, library, uintptr_t(address)});
}

} // namespace

extern "C" void spartanportnet_stop(void) {
    if (!g_started) return;
    Libraries::Net::StopP2P();
}

extern "C" int spartanportnet_enabled(void) {
    return EmulatorSettings.IsConnectedToNetwork() ? 1 : 0;
}

// Returns 1 when online mode is on and the libraries are registered.
// The game's NP communication IDs (sce_sys/npbind.dat): shadPS4's emulator.cpp reads them with its NPBindFile
// loader, which this port does not carry. The file lists each ID as a 12-byte "NPWR#####_##" field, in the order the
// game's service labels index them, so they are taken in file order, each once (EU 01.00: NPWR09694_00).
// Without them NpHandler::GetNpCommId gives an empty ID and every ranking and online-storage request is refused
// before it is sent (2026-12-15: the game's TSS download and TUS reads all failed, nothing reached the server).
extern "C" int spartanportnet_set_game_dir(const char* game_dir) {
    const std::string path = std::string(game_dir && *game_dir ? game_dir : ".") + "/sce_sys/npbind.dat";
    std::ifstream file(path, std::ios::binary);
    std::vector<std::string> ids;
    if (file) {
        const std::string data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        for (size_t i = 0; i + 12 <= data.size(); ++i) {
            if (data.compare(i, 4, "NPWR") != 0) continue;
            bool ok = data[i + 9] == '_';
            for (size_t k = 4; k < 12 && ok; ++k) {
                if (k != 9 && (data[i + k] < '0' || data[i + k] > '9')) ok = false;
            }
            if (!ok) continue;
            std::string id = data.substr(i, 12);
            bool seen = false;
            for (const auto& have : ids) seen = seen || have == id;
            if (!seen) ids.push_back(id);
            i += 11;
        }
    }
    std::string list;
    for (const auto& id : ids) list += (list.empty() ? "" : ", ") + id;
    Note(ids.empty() ? "no NP communication ID in " + path + ": rankings and online storage stay off"
                     : "NP communication ID " + list + " (sce_sys/npbind.dat)");
    if (!ids.empty()) Common::ElfInfo::Instance().SetNpCommIds(ids);
    return static_cast<int>(ids.size());
}

extern "C" void spartanportnet_set_match_id(const char* match_id) {
    Common::SetSpartanMatchId(match_id ? match_id : "");
    if (match_id && *match_id) Note(std::string("matching ID ") + match_id + " (only copies with the same ID meet)");
}

extern "C" void spartanportnet_set_notice_hook(void (*hook)(const char* title, const char* detail)) {
    ImGui::ShadNetNotify::SetScreenHook(hook);
}

extern "C" int spartanportnet_start(const char* user_dir) {
    if (g_started) return 1;
    if (!EmulatorSettings.IsConnectedToNetwork()) return 0;
    g_started = true;
    SpartanNetPlayersLoad(user_dir); // the invite list's "players met"

    const char* account_env = std::getenv("SPARTAN_ONLINE_ACCOUNT");
    const std::string path = account_env && *account_env
                                 ? std::string(account_env)
                                 : std::string(user_dir ? user_dir : ".") + "/online.ini";
    Account account = ReadAccount(path);
    const char* name_env = std::getenv("SPARTAN_ONLINE_NAME");
    bool fresh = false;
    if (name_env && *name_env && account.name != name_env) {
        account.name = name_env; // a new name is a new account
        account.password.clear();
    }
    if (account.name.empty()) {
        account.name = "EoH-" + RandomText(6, "0123456789");
    }
    // spartanport: the player is told on screen when online can't start (connection-messages-2026-12-17.md).
    using ImGui::ShadNetNotify::Kind;
    if (!ValidName(account.name)) {
        Note("player name '" + account.name +
             "' is not allowed: 3-16 letters, digits, '_' or '-'. Staying offline.");
        ImGui::ShadNetNotify::Push(Kind::Off, "\"" + account.name +
                                                  "\" can't be used as an online name: use 3 to 16 letters, "
                                                  "digits, - or _. " +
                                                  ImGui::ShadNetNotify::ChangeNameSteps());
        return 0;
    }
    if (account.password.empty()) {
        account.password = RandomText(24, "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789");
        fresh = true;
        if (!WriteAccount(path, account)) {
            Note("cannot write " + path + "; staying offline");
            ImGui::ShadNetNotify::Push(Kind::Off, "The game couldn't save its online account file "
                                                  "(user\\online.ini). Make sure the game folder isn't "
                                                  "read-only (for example, not inside Program Files), then "
                                                  "restart the game.");
            return 0;
        }
    }

    std::string host;
    u16 port = 0;
    SplitServer(EmulatorSettings.GetShadNetServer(), host, port);
    Note("server " + host + ":" + std::to_string(port) + ", player " + account.name + ", account file " + path);
    // The account is made on each server the first time this copy uses it (2026-12-15: copies with an account
    // from the home server were refused by the new DigitalOcean one, "Login failed", and stayed signed out).
    // On the server it came from, an older file without "servers=" gets "name taken": that is this account.
    const std::string server_key = host + ":" + std::to_string(port);
    const bool new_server = !fresh && !HasServer(account, server_key);
    // The server took the connection but gave no answer: signing in would only wait for it again. The
    // password stays in the file, since the account may have been made: the next start then finds it.
    const auto no_answer = [](const SpartanNet::AccountResult& created) {
        Note("the server did not answer about the account (" + created.detail + "); staying offline");
        EmulatorSettings.SetShadNetSessionDisabled(true);
        ImGui::ShadNetNotify::Push(Kind::Off, "The online server didn't answer. Check your internet connection, then "
                                              "restart the game. If it still fails, the server may be down: "
                                              "try again later.");
    };
    if (new_server) {
        const auto created = SpartanNet::CreateAccount(host, port, account.name, account.password,
                                                       account.name + "@eoh-pc.local");
        if (!created.connected) {
            Note("cannot reach the server to check the account (" + created.detail + ")");
        } else if (!created.answered) {
            no_answer(created);
        } else {
            if (created.error == ShadNet::ErrorType::NoError) {
                Note("account " + account.name + " created on this server");
            } else if (created.error == ShadNet::ErrorType::CreationExistingUsername) {
                Note("account " + account.name + " already on this server (if sign-in fails, the name belongs to "
                     "someone else here: choose another)");
            } else {
                Note("the server refused the account: " + created.detail);
            }
            if (created.error == ShadNet::ErrorType::NoError ||
                created.error == ShadNet::ErrorType::CreationExistingUsername) {
                account.servers += (account.servers.empty() ? "" : ",") + server_key;
                WriteAccount(path, account);
            }
        }
    }
    if (fresh) {
        const auto created = SpartanNet::CreateAccount(host, port, account.name, account.password,
                                                       account.name + "@eoh-pc.local");
        if (!created.connected) {
            Note("cannot reach the server to make the account (" + created.detail +
                 "); it is made on the next start");
            // Keep the name, retry creation next time.
            account.password.clear();
            WriteAccount(path, account);
        } else if (!created.answered) {
            no_answer(created);
        } else if (created.error == ShadNet::ErrorType::NoError) {
            Note("account " + account.name + " created");
            account.servers = server_key;
            WriteAccount(path, account);
        } else {
            // Taken (the server ignores capitals: "jotaro" is "Jotaro"), or refused. This copy's password
            // can't sign in to that name, so it is forgotten: the next start asks the server again (and
            // says so again) instead of failing to sign in. Online stays off: a sign-in can't work.
            const bool taken = created.error == ShadNet::ErrorType::CreationExistingUsername ||
                               created.error == ShadNet::ErrorType::CreationExistingEmail;
            Note(taken ? "the name " + account.name + " is taken on this server; choose another (SPARTAN_ONLINE_NAME)"
                       : "the server refused the new account: " + created.detail);
            account.password.clear();
            WriteAccount(path, account);
            EmulatorSettings.SetShadNetSessionDisabled(true);
            // (no quotes around the name: the notice's word wrap breaks after a quote mark)
            ImGui::ShadNetNotify::Push(
                Kind::Off, taken ? "The name " + account.name + " is already taken on this server. " +
                                       ImGui::ShadNetNotify::ChangeNameSteps()
                                 : "The online server couldn't make an account for " + account.name +
                                       ". Restart the game to try again later. " +
                                       ImGui::ShadNetNotify::ChangeNameSteps());
        }
    }

    SpartanNet::ConfigureOnlineUser(account.name, account.password);
    InstallNetHooks();
    Core::Loader::SymbolsResolver resolver;
    resolver.sink = Sink;
    Libraries::Net::RegisterLib(&resolver);
    Libraries::NetCtl::RegisterLib(&resolver);
    Libraries::Np::NpCommon::RegisterLib(&resolver);
    Libraries::Np::NpManager::RegisterLib(&resolver); // also starts the shadNet connection
    Libraries::Np::NpMatching2::RegisterLib(&resolver);
    Libraries::Np::NpSignaling::RegisterLib(&resolver);
    Libraries::Http::RegisterLib(&resolver);
    Libraries::Np::NpWebApi::RegisterLib(&resolver);
    Libraries::Np::NpAuth::RegisterLib(&resolver);
    Libraries::Np::NpScore::RegisterLib(&resolver);
    Libraries::Np::NpTus::RegisterLib(&resolver);
    Libraries::Np::NpUtility::RegisterLib(&resolver);
    Note(std::to_string(g_online.size()) + " online functions registered");
    // Testing distance on one PC (net_p2p.cpp reads these when the game connects to a player):
    // said at start-up too, so a test can be checked before anyone plays it.
    {
        const auto value = [](const char* name) {
            const char* v = std::getenv(name);
            return std::string(v && *v ? v : "0");
        };
        const std::string delay = value("SPARTAN_NET_SIM_DELAY_MS");
        const std::string jitter = value("SPARTAN_NET_SIM_JITTER_MS");
        const std::string loss = value("SPARTAN_NET_SIM_LOSS_PERCENT");
        if (delay == "0" && jitter == "0" && loss == "0") {
            Note("simulated network off");
        } else {
            Note("simulated network ON: " + delay + " ms delay each way, " + jitter +
                 " ms jitter, " + loss + "% loss");
        }
    }
    return 1;
}

// Imports are spelled NID#library (link_modules.py). Both must match: the online table holds only
// the network libraries, so everything else keeps its offline answer.
extern "C" uintptr_t spartanportnet_resolve(const char* scoped_nid) {
    if (!g_started) return 0;
    const char* hash = std::strchr(scoped_nid, '#');
    if (!hash) return 0;
    const std::string_view nid(scoped_nid, size_t(hash - scoped_nid));
    const std::string_view library(hash + 1);
    for (const auto& symbol : g_online) {
        if (symbol.nid == nid && symbol.library == library) {
            ++g_routed;
            return symbol.address;
        }
    }
    return 0;
}

// How many import lookups the online table answered (shown once the game's imports are bound).
extern "C" unsigned spartanportnet_routed_count(void) {
    return g_routed.load();
}
