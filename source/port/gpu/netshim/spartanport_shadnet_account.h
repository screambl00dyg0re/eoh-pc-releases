// spartanport: creating a shadNet account (command Create, 2). shadPS4's client only signs in;
// the emulator's launcher makes accounts elsewhere. The port makes one on first online start.
#pragma once
#include <chrono>
#include <string>
#include "common/types.h"
#include "shadnet/client.h"

namespace SpartanNet {

struct AccountResult {
    bool connected = false;   // reached the server and got its ServerInfo
    u32 protocol_version = 0; // from ServerInfo
    bool answered = false;    // the server answered the request; if not, the account may or may not exist
    ShadNet::ErrorType error = ShadNet::ErrorType::Malformed;
    std::string detail; // why it failed, for the log
};

// Blocking, at most kAccountTimeout: connects to host:port, registers npid/password/email, disconnects.
// error is NoError on success and CreationExistingUsername when the name is taken.
constexpr auto kAccountTimeout = std::chrono::seconds(15);
AccountResult CreateAccount(const std::string& host, u16 port, const std::string& npid,
                            const std::string& password, const std::string& email,
                            const std::string& secret_key = {});

} // namespace SpartanNet
