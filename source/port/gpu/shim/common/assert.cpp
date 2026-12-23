// spartanport: GPU-side assertion failures stop the port with exit code 23.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <thread>
#include "common/assert.h"
#include "common/logging/log.h"

std::atomic<bool> spartanport_gpu_failure_reporting{false}; // spartanport_gpu_failure.h

void assert_fail_impl() {
    std::fflush(stdout);
    // The graphics card is gone and the reason is being written: that report closes the game.
    while (spartanport_gpu_failure_reporting) {
        std::this_thread::sleep_for(std::chrono::hours(1));
    }
    std::fputs("STOP: GPU library assertion failed (see GPU log above)\n", stderr);
    std::_Exit(23);
}

[[noreturn]] void unreachable_impl() {
    assert_fail_impl();
    throw std::runtime_error("Unreachable code");
}

void assert_fail_debug_msg(const char* msg) {
    LOG_CRITICAL(Debug, "Assertion Failed!\n{}", msg);
    assert_fail_impl();
}
