// spartanport: the part of shadPS4's core/tls.h the network code uses. Guest code runs natively
// in the port, so a host function only needs the guest's calling convention to be called by it.
#pragma once
#include "common/types.h"

namespace Core {
template <auto f>
struct HostCallWrapperImpl;

template <class ReturnType, class... Args, PS4_SYSV_ABI ReturnType (*func)(Args...)>
struct HostCallWrapperImpl<func> {
    static ReturnType PS4_SYSV_ABI wrap(Args... args) {
        return func(args...);
    }
};
#define HOST_CALL(func) (Core::HostCallWrapperImpl<func>::wrap)
} // namespace Core
