// spartanport: Eyes of Heaven imports libSceNpWebApi but not libSceNpWebApi2, so shadPS4's
// WebApi2 (and the libSceHttp2 it needs) is not built. The NP handler hands every shadNet push
// event to both; WebApi2's copy has no listener in this game and is dropped here (logged once).
#include <atomic>
#include <cstdio>
#include "core/libraries/np/np_web_api2/np_web_api2.h"

namespace Libraries::Np::NpWebApi2 {
void EnqueuePushEvent(const NpWebApi::PushEventInput&) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true)) {
        std::fprintf(stderr, "Online: [stub] WebApi2 push events dropped (game does not use WebApi2)\n");
        std::fflush(stderr);
    }
}
} // namespace Libraries::Np::NpWebApi2
