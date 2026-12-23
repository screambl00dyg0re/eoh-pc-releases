// spartanport: see core/user_manager.h.
#include "core/user_manager.h"

namespace SpartanNet {
UserManager& Users() {
    static UserManager manager;
    return manager;
}
void ConfigureOnlineUser(const std::string& npid, const std::string& password,
                         const std::string& country, const std::string& language) {
    auto& users = Users().Edit();
    users.clear();
    User user;
    user.user_id = 1; // runtime_services.c USER_ID
    user.user_name = npid;
    user.player_index = 1;
    user.logged_in = true;
    user.shadnet_npid = npid;
    user.shadnet_password = password;
    user.shadnet_enabled = !npid.empty() && !password.empty();
    user.np_country = country;
    user.np_language = language;
    users.push_back(user);
}
} // namespace SpartanNet

User* UserManager::GetUserByID(s32 user_id) {
    for (auto& user : users) {
        if (user.user_id == user_id) return &user;
    }
    return nullptr;
}
User* UserManager::GetUserByPlayerIndex(s32 index) {
    for (auto& user : users) {
        if (user.player_index == index) return &user;
    }
    return nullptr;
}
LoggedInUsers UserManager::GetLoggedInUsers() const {
    LoggedInUsers out{};
    for (const auto& user : users) {
        if (user.logged_in && user.player_index >= 1 && user.player_index <= 4) {
            out[user.player_index - 1] = const_cast<User*>(&user);
        }
    }
    return out;
}

#include "core/libraries/system/userservice.h"

// shadPS4's WebApi asks libSceUserService for the initial user. The game's own calls go to
// runtime_services.c (user 1); this is the same answer for the shadPS4 code linked in here.
namespace Libraries::UserService {
s32 PS4_SYSV_ABI sceUserServiceGetInitialUser(OrbisUserServiceUserId* user_id) {
    if (!user_id) return 0x80960009; // ORBIS_USER_SERVICE_ERROR_INVALID_ARGUMENT
    *user_id = 1;
    return 0;
}
} // namespace Libraries::UserService
