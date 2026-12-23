// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// spartanport: Eyes of Heaven's motion blur, Options > Graphics > Motion blur (SpartanSettings::
// EohMotionBlur, read at start).
// The game's motion blur smears each pixel along its motion since the previous frame. Three shaders
// write that motion into an 8-bit velocity target the same way: screen motion * 0.125, a dead zone,
// then * 16.0 + 0.498 (0.498 is "no motion"): the camera's velocity pass 0xe0a37ba4 (reprojected
// depth) and the moving objects' vertex shaders 0x8f1dea9d (skinned) and 0x1042941d (rigid). In all
// three, 16.0 is used only there.
//  - Full: at 60 FPS the objects' 16.0 becomes 32.0, because their motion covers one 60 FPS frame,
//    half the PS4's (measured 2026-11-23 on Diavolo's Dual Heat Attack); the camera's part is fixed
//    in the loader instead (src/probe.c eoh_motion_blur_60fps, matrices from two frames back).
//  - Reduced: the shaders as they are (at 60 FPS, half the PS4's length; at 30 FPS the same as Full).
//  - Off: 16.0 becomes 0.0 in all three, so every pixel writes "no motion" and the blur pass copies.
// The cached SPIR-V keeps the original, so a change applies at the next launch.
// SPARTAN_EOH_BLUR_HISTORY=0 makes Full act as Reduced (with the loader part), for comparisons.

#include <cstdlib>
#include <cstring>
#include <vector>
#include "common/types.h"
#include "spartanport_settings.h"

namespace Vulkan {

inline bool SpartanEohMotionOn() {
    static const bool off = [] {
        const char* e = std::getenv("SPARTAN_EOH_BLUR_HISTORY");
        return e && !std::strcmp(e, "0");
    }();
    if (off) {
        return false;
    }
    const auto& s = SpartanSettings::Get();
    if (const int applied = s.eoh_60fps_applied.load(); applied >= 0) {
        return applied == 1;
    }
    if (const char* e = std::getenv("SPARTAN_EOH_FRAME_INTERVAL"); e && *e) {
        return std::atoi(e) == 1;
    }
    return s.eoh_60fps.load();
}

/// SpartanEohMotionFactor: build the shader as it is.
inline constexpr u32 SpartanEohMotionKeep = 0xffffffffu;

/// The bits of the float that replaces 16.0 in this shader, or SpartanEohMotionKeep.
inline u32 SpartanEohMotionFactor(u64 hash) {
    const bool object = hash == 0x8f1dea9dull || hash == 0x1042941dull;
    if (!object && hash != 0xe0a37ba4ull) {
        return SpartanEohMotionKeep;
    }
    const int level = SpartanSettings::Get().startup_eoh_motion_blur;
    if (level == SpartanSettings::EohBlurOff) {
        return 0x00000000u; // 0.0
    }
    if (level == SpartanSettings::EohBlurFull && object && SpartanEohMotionOn()) {
        return 0x42000000u; // 32.0
    }
    return SpartanEohMotionKeep;
}

/// The SPIR-V to build for this shader: the original, or for the three motion shaders a copy with
/// every 32-bit float constant 16.0 changed as the setting asks (see the top of this file).
inline const std::vector<u32>& SpartanEohMotionSpv(u64 hash, const std::vector<u32>& spv,
                                                   std::vector<u32>& scratch) {
    const u32 factor = SpartanEohMotionFactor(hash);
    if (factor == SpartanEohMotionKeep || spv.size() < 5) {
        return spv;
    }
    // Float type ids of width 32 (OpTypeFloat = 22: id, width).
    std::vector<u32> floats;
    for (size_t i = 5; i < spv.size();) {
        const u32 words = spv[i] >> 16, op = spv[i] & 0xffff;
        if (words == 0 || i + words > spv.size()) {
            return spv;
        }
        if (op == 22 && words >= 3 && spv[i + 2] == 32) {
            floats.push_back(spv[i + 1]);
        }
        i += words;
    }
    scratch = spv;
    int changed = 0;
    for (size_t i = 5; i < scratch.size();) {
        const u32 words = scratch[i] >> 16, op = scratch[i] & 0xffff;
        // OpConstant = 43: result type, id, value
        if (op == 43 && words == 4 && scratch[i + 3] == 0x41800000u) {
            for (const u32 f : floats) {
                if (scratch[i + 1] == f) {
                    scratch[i + 3] = factor;
                    ++changed;
                }
            }
        }
        i += words;
    }
    return changed ? scratch : spv;
}

} // namespace Vulkan
