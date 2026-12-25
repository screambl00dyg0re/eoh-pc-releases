// spartanport: shadPS4 settings used by the video core, read once from SPARTAN_* environment
// variables (defaults match shadPS4 except the pipeline cache, which is on).
#pragma once
#include <algorithm>
#include <cstdlib>
#include <string>
#include "common/types.h"

u32 SpartanDisplayRefreshHz(); // spartanportgpu.cpp: primary display refresh rate, 60 when unknown

namespace SpartanNet {
std::string SecureWebServer(const std::string& server); // spartanport_channel.h; "" for a plain server
}

enum GpuReadbacksMode : int { Disabled, Relaxed, Precise };

class EmulatorSettingsImpl {
public:
    static EmulatorSettingsImpl* GetInstance() { static EmulatorSettingsImpl s; return &s; }
    static bool Flag(const char* name, bool fallback) {
        const char* v = std::getenv(name);
        return v ? (v[0] == '1' || v[0] == 'y' || v[0] == 't') : fallback;
    }
    static long Number(const char* name, long fallback) {
        const char* v = std::getenv(name);
        return v ? std::strtol(v, nullptr, 10) : fallback;
    }
    s32 GetGpuId() { static const auto value = s32(Number("SPARTAN_GPU_ID", -1)); return value; }
    u32 GetInternalScreenWidth() { static const auto value = u32(Number("SPARTAN_INTERNAL_WIDTH", 1920)); return value; }
    u32 GetInternalScreenHeight() { static const auto value = u32(Number("SPARTAN_INTERNAL_HEIGHT", 1080)); return value; }
    std::string GetPresentMode() { const char* v = std::getenv("SPARTAN_PRESENT_MODE"); return v ? v : "Mailbox"; }
    // spartanport: Relaxed by default: without readbacks FaceGen reads stale GPU-written vertices
    // (vertex explosions); in the test scene it costs no measurable frame rate.
    u32 GetReadbacksMode() { static const auto value = u32(Number("SPARTAN_READBACKS", GpuReadbacksMode::Relaxed)); return value; }
    // spartanport: SPARTAN_VBLANK_HZ=0 (uncapped presets): vblank runs at 480 Hz so a finished frame is
    // shown within ~2 ms instead of waiting for the next display-rate vblank (below the display
    // rate frames alternated 10/20 ms at 100 Hz: judder), and GetFrameLimit() caps the rate at
    // the display refresh, at most 120 (above ~120 FPS movement timing breaks: running slows).
    // An explicit SPARTAN_VBLANK_HZ is used as given, without a limit (measurements).
    u32 GetVblankFrequency() {
        static const u32 value = [] {
            const long hz = Number("SPARTAN_VBLANK_HZ", 60);
            return hz > 0 ? u32(hz) : 480u;
        }();
        return value;
    }
    /// Frames per second the present thread lets through; 0 = no limit. SPARTAN_FPS_LIMIT overrides.
    u32 GetFrameLimit() {
        static const u32 value = [] {
            const long limit = Number("SPARTAN_FPS_LIMIT", -1);
            if (limit >= 0) return u32(limit);
            return Number("SPARTAN_VBLANK_HZ", 60) > 0 ? 0u : std::min<u32>(SpartanDisplayRefreshHz(), 120);
        }();
        return value;
    }
    bool IsCopyGpuBuffers() { static const auto value = Flag("SPARTAN_COPY_GPU_BUFFERS", false); return value; }
    bool IsDirectMemoryAccessEnabled() { static const auto value = Flag("SPARTAN_DIRECT_MEMORY_ACCESS", false); return value; }
    bool IsDumpShaders() { static const auto value = Flag("SPARTAN_DUMP_SHADERS", false); return value; }
    bool IsHdrAllowed() { static const auto value = Flag("SPARTAN_HDR", false); return value; }
    bool IsNullGPU() { static const auto value = Flag("SPARTAN_NULL_GPU", false); return value; }
    bool IsPatchShaders() { return false; }
    bool IsPipelineCacheArchived() { return false; }
    bool IsPipelineCacheEnabled() { static const auto value = Flag("SPARTAN_PIPELINE_CACHE", true); return value; }
    bool IsReadbackLinearImagesEnabled() { static const auto value = Flag("SPARTAN_READBACK_LINEAR", false); return value; }
    bool IsRenderdocEnabled() { return false; }
    bool IsShaderCollect() { return false; }
    bool IsUserfaultfdTracking() { return false; }
    bool IsVkCrashDiagnosticEnabled() { return false; }
    bool IsVkGuestMarkersEnabled() { static const auto value = Flag("SPARTAN_VK_MARKERS", false); return value; }
    bool IsVkHostMarkersEnabled() { static const auto value = Flag("SPARTAN_VK_MARKERS", false); return value; }
    bool IsVkValidationCoreEnabled() { return true; }
    bool IsVkValidationEnabled() { static const auto value = Flag("SPARTAN_VK_VALIDATION", false); return value; }
    bool IsVkValidationGpuEnabled() { return false; }
    bool IsVkValidationSyncEnabled() { static const auto value = Flag("SPARTAN_VK_VALIDATION_SYNC", false); return value; }
    // spartanport: online play (shadPS4's network code). SPARTAN_ONLINE=1 switches it on; the
    // launcher sets these from spartanport.ini. Offline, the runtime answers the network calls
    // itself (runtime_services.c) and none of this is used.
    bool IsConnectedToNetwork() { static const auto value = Flag("SPARTAN_ONLINE", false); return value; }
    bool IsShadNetEnabled() { return IsConnectedToNetwork() && !shadnet_session_disabled; }
    std::string GetShadNetServer() {
        const char* v = std::getenv("SPARTAN_ONLINE_SERVER");
        return v && *v ? v : "127.0.0.1:31313";
    }
    // Set by the NP handler when the server refused the session (bad login, version rule).
    void SetShadNetSessionDisabled(bool disabled) { shadnet_session_disabled = disabled; }
    bool IsUPnPEnabled() { static const auto value = Flag("SPARTAN_ONLINE_UPNP", true); return value; }
    // shadNet's HTTP side (profiles, invitations, game sessions), no trailing slash. By default the
    // same host as SPARTAN_ONLINE_SERVER on port 31315 (shadNet's WebApiPort): before 2026-12-14 it
    // was always 127.0.0.1, so only a player on the server's own PC reached it (inet-run5).
    // A server whose key we know: https on its encrypted port.
    std::string GetShadNetWebApiServer() {
        const char* v = std::getenv("SPARTAN_ONLINE_WEBAPI");
        std::string url = v && *v ? v : SpartanNet::SecureWebServer(GetShadNetServer());
        if (url.empty()) url = "http://" + ServerHost(GetShadNetServer()) + ":31315";
        while (!url.empty() && url.back() == '/') url.pop_back();
        return url;
    }
    // Upstream upgrades http:// avatar links to https:// unless this is set (default off, as upstream).
    bool IsForcedHttpsDisabled() { static const auto value = Flag("SPARTAN_ONLINE_NO_FORCED_HTTPS", false); return value; }

    // "host:port" or "host" -> "host" (IPv4 or a name; "[v6]:port" keeps its brackets).
    static std::string ServerHost(const std::string& server) {
        if (!server.empty() && server.front() == '[') {
            const auto end = server.find(']');
            return end == std::string::npos ? server : server.substr(0, end + 1);
        }
        const auto colon = server.find(':');
        return colon == std::string::npos ? server : server.substr(0, colon);
    }

private:
    bool shadnet_session_disabled = false;
};
#define EmulatorSettings (*EmulatorSettingsImpl::GetInstance())
