// SPDX-License-Identifier: GPL-2.0-or-later
// What the log says after a graphics failure, from the real driver (Instance::ReportFailure). By hand,
// it needs a graphics card: ninja -C out/gpu gpu-report-test && out/gpu/gpu-report-test.exe
// Exit code 23 and a last line starting with STOP mean it works.
#include "video_core/renderer_vulkan/vk_instance.h"

int main() {
    const Vulkan::Instance instance{-1, false};
    instance.ReportFailure(vk::Result::eErrorOutOfDeviceMemory, "a test");
}
