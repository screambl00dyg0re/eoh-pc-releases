// spartanport: the parts of shadPS4's kernel.h used by the vendored network code.
#pragma once
#include "common/types.h"
#include "core/libraries/kernel/orbis_error.h"

namespace Libraries::Kernel {
int* PS4_SYSV_ABI __Error();           // spartanportgpu.cpp
s32 ErrnoToSceKernelError(s32 e);      // spartanport_net_kernel.cpp
#define CURRENT_FIRMWARE_VERSION 0x14020001
struct SwVersionStruct {
    u64 struct_size;
    char text_representation[0x1c];
    u32 hex_representation;
};
s32 PS4_SYSV_ABI sceKernelGetSystemSwVersion(SwVersionStruct* ret);
} // namespace Libraries::Kernel
