// SPDX-License-Identifier: GPL-2.0-or-later
// The words a run's log ends with when the graphics card gives up (gpu/shim/spartanport_gpu_failure.h).
#undef NDEBUG
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include "common/assert.h"
#include "spartanport_gpu_failure.h"

using namespace SpartanGpuFailure;

static bool Has(const std::string& text, const char* part) {
    return text.find(part) != std::string::npos;
}

int main() {
    Facts f;
    // A driver without VK_EXT_device_fault: the line claims nothing, and the launcher still finds it.
    std::string line = StopLine(f, "submit");
    assert(line.rfind("STOP: Device lost during submit", 0) == 0 && Has(line, "unknown"));
    assert(!Has(line, "memory was nearly full"));

    f.fault_known = true;
    assert(Has(Cause(f), "took too long"));
    f.vendor_records = 2;
    assert(Has(Cause(f), "error of its own"));
    f.bad_instruction = true;
    assert(Has(Cause(f), "a shader stopped"));
    f.bad_read = true;
    assert(Has(Cause(f), "read memory"));
    f.bad_write = true; // both: the write is named, it does the damage
    assert(Has(Cause(f), "wrote to memory"));

    // Memory is mentioned from 95% of the budget, and never when the driver gives no budget.
    f.memory_used = 1700ull << 20;
    f.memory_budget = 1800ull << 20;
    assert(!MemoryFull(f));
    f.memory_used = 1790ull << 20;
    assert(MemoryFull(f) && Has(Cause(f), "nearly full"));
    f.memory_budget = 0;
    assert(!MemoryFull(f));

    // Not a lost device: the launcher shows this line instead of its "stopped responding" message.
    f = Facts{.result = VK_ERROR_OUT_OF_DEVICE_MEMORY};
    line = StopLine(f, "submit");
    assert(!Has(line, "Device lost") && Has(line, "no memory left"));
    f.result = VK_ERROR_UNKNOWN;
    assert(Has(StopLine(f, "submit"), "STOP: Graphics error during submit"));
    std::puts("PASS: graphics card failures are named in the log");

    // While that report is written, another thread's failed check waits instead of ending the game (exit code 23).
    spartanport_gpu_failure_reporting = true;
    std::thread([] { assert_fail_impl(); }).detach();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    std::puts("PASS: a failed check does not cut the report short");
    std::fflush(stdout);
    std::_Exit(0);
}
