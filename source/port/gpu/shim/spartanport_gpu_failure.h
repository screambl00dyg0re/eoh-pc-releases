// SPDX-License-Identifier: GPL-2.0-or-later
// Why the graphics card gave up, in words a report can use. Vulkan only says "device lost"; the
// driver may add what it knows (VK_EXT_device_fault), and the memory in use tells the rest. Pure
// text from plain values, so tests/test_gpu_failure.cpp checks it without a graphics card.
// Instance::ReportFailure (vk_instance.cpp) fills it in.
#pragma once

#include <atomic>
#include <string>
#include <fmt/format.h>
#include <vulkan/vulkan_core.h>

/// True while Instance::ReportFailure writes its report. Another thread's failed check must not end the game
/// meanwhile (assert_fail_impl, common/assert.cpp, waits); the report ends it within five seconds.
extern std::atomic<bool> spartanport_gpu_failure_reporting;

namespace SpartanGpuFailure {

struct Facts {
    VkResult result = VK_ERROR_DEVICE_LOST;
    unsigned long long memory_used = 0;   ///< bytes of graphics memory; 0: unknown
    unsigned long long memory_budget = 0; ///< what this game may use now; 0: unknown
    bool fault_known = false;             ///< the driver answered VK_EXT_device_fault
    bool bad_read = false;
    bool bad_write = false;
    bool bad_execute = false;
    bool bad_instruction = false; ///< an instruction pointer was reported: a shader was running
    unsigned vendor_records = 0;
};

inline const char* ResultName(VkResult result) {
    switch (result) {
    case VK_ERROR_DEVICE_LOST:
        return "Device lost";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY:
        return "Out of graphics memory";
    case VK_ERROR_OUT_OF_HOST_MEMORY:
        return "Out of system memory";
    default:
        return "Graphics error";
    }
}

/// At 95% of the budget or more: the next allocation is likely to fail.
inline bool MemoryFull(const Facts& f) {
    return f.memory_budget && f.memory_used >= f.memory_budget / 100 * 95;
}

/// The likely cause. It never claims more than the driver said.
inline std::string Cause(const Facts& f) {
    if (f.result == VK_ERROR_OUT_OF_DEVICE_MEMORY) {
        return "the graphics card has no memory left";
    }
    if (f.result == VK_ERROR_OUT_OF_HOST_MEMORY) {
        return "the PC has no memory left";
    }
    std::string cause;
    if (f.bad_write) {
        cause = "the graphics card wrote to memory that is not there";
    } else if (f.bad_read) {
        cause = "the graphics card read memory that is not there";
    } else if (f.bad_execute) {
        cause = "the graphics card ran a program that is not there";
    } else if (f.bad_instruction) {
        cause = "a shader stopped the graphics card";
    } else if (f.vendor_records) {
        cause = "the driver reported an error of its own (its codes are above)";
    } else if (f.fault_known) {
        cause = "no bad memory access reported: a step that took too long, or the driver restarted";
    } else {
        cause = "unknown (this driver does not say)";
    }
    if (MemoryFull(f)) {
        cause += "; graphics memory was nearly full";
    }
    return cause;
}

/// The run's last line. The launcher looks for "Device lost" (eoh_log_lost) and shows the first
/// line that starts with STOP.
inline std::string StopLine(const Facts& f, const char* where) {
    return fmt::format("STOP: {} during {}. Cause: {}", ResultName(f.result), where, Cause(f));
}

} // namespace SpartanGpuFailure
