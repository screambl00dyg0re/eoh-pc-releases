// spartanport: shadPS4's user list, reduced to the port's single local user (user id 1, as in
// runtime_services.c). Its shadNet name and password come from the port's online settings
// (SpartanNet::ConfigureOnlineUser, spartanport_net_users.cpp).
#pragma once
#include <array>
#include <string>
#include <vector>
#include "common/types.h"

struct User {
    s32 user_id = -1;
    std::string user_name = "";
    u32 user_color = 1;
    int player_index = 0; // 1-4
    bool logged_in = false;
    std::string shadnet_npid = "";
    std::string shadnet_password = "";
    std::string shadnet_token = "";
    std::string shadnet_email = "";
    bool shadnet_enabled = false;
    std::string np_country = "us";
    std::string np_language = "en";
    u8 np_age = 30;
    std::string np_date_of_birth = "1994-01-01";
};

using LoggedInUsers = std::array<User*, 4>;

class UserManager {
public:
    User* GetUserByID(s32 user_id);
    User* GetUserByPlayerIndex(s32 index);
    const std::vector<User>& GetAllUsers() const { return users; }
    std::vector<User> GetValidUsers() const { return users; }
    LoggedInUsers GetLoggedInUsers() const;
    std::vector<User>& Edit() { return users; }

private:
    std::vector<User> users;
};

namespace SpartanNet {
UserManager& Users();
// The local player's online identity; call before the game starts using NP.
void ConfigureOnlineUser(const std::string& npid, const std::string& password,
                         const std::string& country = "us", const std::string& language = "en");
} // namespace SpartanNet
