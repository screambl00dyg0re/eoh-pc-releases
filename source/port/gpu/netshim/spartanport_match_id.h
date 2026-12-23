// spartanport: the ID this copy signs in to shadNet with (spartanportnet_set_match_id): title, game files
// version and the port's online version, e.g. "CUSA04909-0100-N1". shadNet keys its room pool by the login
// title ID, so copies with different IDs never see each other's rooms. Empty: the bare title ID.
#pragma once
#include <string>

namespace Common {
void SetSpartanMatchId(std::string id);
std::string SpartanMatchId();
} // namespace Common
