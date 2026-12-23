// spartanport: tests only. Stand-ins for what the game's runtime and spartanportgpu provide when
// the network libraries run inside the port.
#include <chrono>
#include <cstdint>
#include <thread>
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/libs.h"

extern "C" void runtime_thread_attach_host(const char*) {}
extern "C" int runtime_memory_is_mapped(uintptr_t, uint64_t) { return 0; }

namespace Core::Loader {
void SymbolsResolver::AddSymbol(const char* nid, const char* library, const char*, SymbolType,
                                u64 address) {
    if (sink) sink(nid, library, address);
}
} // namespace Core::Loader

namespace Libraries::Kernel {
static thread_local int g_errno;
int* PS4_SYSV_ABI __Error() { return &g_errno; }
u64 PS4_SYSV_ABI sceKernelGetProcessTime() {
    using namespace std::chrono;
    static const auto start = steady_clock::now();
    return u64(duration_cast<microseconds>(steady_clock::now() - start).count());
}
s32 PS4_SYSV_ABI sceKernelGetCompiledSdkVersion(s32* ver) {
    if (!ver) return ORBIS_KERNEL_ERROR_EINVAL;
    *ver = 0x03508011; // a test value; in the port it is the eboot's own (procparam, probe.c)
    return ORBIS_OK;
}
s32 PS4_SYSV_ABI sceKernelUsleep(u32 microseconds) {
    std::this_thread::sleep_for(std::chrono::microseconds(microseconds));
    return ORBIS_OK;
}
} // namespace Libraries::Kernel
