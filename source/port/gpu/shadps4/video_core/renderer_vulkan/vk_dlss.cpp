// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: Streamline loading for DLSS (vk_dlss.h). Streamline's DLLs are loaded at run time
// (nothing links against them) and only from the executable's own folder, after their NVIDIA
// signature is checked.

#include "video_core/renderer_vulkan/vk_dlss.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>

#include <vector>

#include "core/emulator_settings.h"
#include "ffx_vk_portable.h"
#include "spartanport_settings.h"
#include "video_core/renderer_vulkan/vk_platform.h"
#include "video_core/host_shaders/dlss_compose_comp.h"
#include "video_core/host_shaders/dlss_flash_comp.h"
#include "video_core/host_shaders/dlss_fsr_motion_comp.h"
#include "video_core/host_shaders/dlss_fxaa_comp.h"
#include "video_core/host_shaders/dlss_late_aa_comp.h"
#include "video_core/host_shaders/dlss_motion_comp.h"
#include "video_core/host_shaders/dlss_smaa_blend_comp.h"
#include "video_core/host_shaders/dlss_smaa_edges_comp.h"
#include "video_core/host_shaders/dlss_smaa_weights_comp.h"
// SMAA's precomputed tables (iryoku/smaa, MIT: video_core/host_shaders/smaa/LICENSE.txt).
#include "video_core/host_shaders/smaa/AreaTex.h"
#include "video_core/host_shaders/smaa/SearchTex.h"
#include "video_core/renderer_vulkan/vk_fsr4.h"
#include "video_core/renderer_vulkan/vk_object_motion.h"
#include "video_core/renderer_vulkan/vk_gpu_profiler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_runtime.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/texture_cache/texture_cache.h"

#ifdef _WIN32
#include <windows.h>
#include <softpub.h>
#include <wintrust.h>
#include <sl.h>
#include <sl_dlss.h>
#include <vk_mem_alloc.h>
#endif

namespace Vulkan::Dlss {

namespace {
std::atomic<bool> g_dump_request{false};
} // namespace

void RequestDump() {
    g_dump_request.store(true, std::memory_order_relaxed);
}

#ifdef _WIN32
namespace {

HMODULE g_interposer = nullptr;
PFun_slShutdown* g_shutdown = nullptr;
PFun_slIsFeatureSupported* g_supported = nullptr;
PFun_slGetFeatureFunction* g_feature_function = nullptr;
PFun_slGetNewFrameToken* g_frame_token = nullptr;
PFun_slSetTagForFrame* g_set_tags = nullptr;
PFun_slSetConstants* g_set_constants = nullptr;
PFun_slEvaluateFeature* g_evaluate = nullptr;
PFun_slDLSSSetOptions* g_set_options = nullptr;
PFun_slDLSSGetOptimalSettings* g_optimal = nullptr;
bool g_available = false;

std::wstring ExeDir() {
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring dir(path, n);
    const auto slash = dir.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : dir.substr(0, slash);
}

/// The file carries a valid Authenticode signature (NVIDIA signs every Streamline DLL).
bool Signed(const std::wstring& file) {
    WINTRUST_FILE_INFO info{};
    info.cbStruct = sizeof(info);
    info.pcwszFilePath = file.c_str();
    WINTRUST_DATA data{};
    data.cbStruct = sizeof(data);
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_NONE;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &info;
    data.dwStateAction = WTD_STATEACTION_VERIFY;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG status = WinVerifyTrust(nullptr, &action, &data);
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &action, &data);
    return status == ERROR_SUCCESS;
}

void LogMessage(sl::LogType type, const char* message) {
    if (type == sl::LogType::eInfo) return; // Streamline is chatty; warnings and errors are kept
    std::printf("DLSS (Streamline): %s", message);
    const size_t n = std::strlen(message);
    if (n == 0 || message[n - 1] != '\n') std::printf("\n");
}

/// Whether the GPU the game is about to use is an NVIDIA card. Streamline's interposer wraps
/// vkCreateDevice and asks for NVIDIA-only extensions, so on an AMD or Intel GPU that call fails
/// and the game cannot start (seen 2026-12-10 on the owner's AMD iGPU). NVIDIA's guide says to
/// check the adapter before creating a device on it; this looks before Streamline is loaded at
/// all, with the plain Vulkan loader. The pick must match Instance::Instance in vk_instance.cpp
/// (SPARTAN_GPU_ID, else the same sort); keep the two in step. name: the chosen GPU's name.
bool ChosenGpuIsNvidia(std::string& name) {
    HMODULE loader = LoadLibraryW(L"vulkan-1.dll");
    if (!loader) return false;
    auto* gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(loader, "vkGetInstanceProcAddr"));
    auto* create = gipa ? reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance")) : nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    bool nvidia = false;
    if (create && create(&info, nullptr, &instance) == VK_SUCCESS) {
        auto* enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(instance, "vkEnumeratePhysicalDevices"));
        auto* properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
        auto* memory = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(gipa(instance, "vkGetPhysicalDeviceMemoryProperties"));
        auto* destroy = reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"));
        uint32_t count = 0;
        std::vector<VkPhysicalDevice> devices;
        if (enumerate && properties && memory && enumerate(instance, &count, nullptr) == VK_SUCCESS && count) {
            devices.resize(count);
            if (enumerate(instance, &count, devices.data()) != VK_SUCCESS) devices.clear();
            devices.resize(std::min<size_t>(count, devices.size()));
        }
        if (!devices.empty()) {
            struct Gpu { size_t index; VkPhysicalDeviceProperties props; size_t local; };
            std::vector<Gpu> gpus;
            for (size_t i = 0; i < devices.size(); ++i) {
                Gpu g{i, {}, 0};
                properties(devices[i], &g.props);
                VkPhysicalDeviceMemoryProperties mem{};
                memory(devices[i], &mem);
                for (uint32_t h = 0; h < mem.memoryHeapCount; ++h)
                    if ((mem.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && mem.memoryHeaps[h].size > g.local)
                        g.local = size_t(mem.memoryHeaps[h].size);
                gpus.push_back(g);
            }
            const s32 wanted = EmulatorSettings.GetGpuId();
            const Gpu* chosen = nullptr;
            if (wanted >= 0 && wanted < s32(gpus.size())) {
                chosen = &gpus[size_t(wanted)];
            } else {
                // Same order as vk_instance.cpp: Vulkan 1.3, then discrete, then not a CPU, then memory.
                std::vector<Gpu> sorted = gpus;
                std::sort(sorted.begin(), sorted.end(), [](const Gpu& l, const Gpu& r) {
                    const bool la = l.props.apiVersion >= TargetVulkanApiVersion, ra = r.props.apiVersion >= TargetVulkanApiVersion;
                    if (la != ra) return la;
                    const bool ld = l.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
                    const bool rd = r.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
                    if (ld != rd) return ld;
                    const bool lc = l.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
                    const bool rc = r.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
                    if (lc != rc) return rc;
                    return l.local > r.local;
                });
                chosen = &gpus[sorted[0].index];
            }
            name = chosen->props.deviceName;
            nvidia = chosen->props.vendorID == 0x10DE;
        }
        if (destroy) destroy(instance, nullptr);
    }
    FreeLibrary(loader);
    return nvidia;
}

} // namespace

PFN_vkGetInstanceProcAddr LoadLoader() {
    // The menu setting (Display > NVIDIA DLSS); SPARTAN_DLSS=1 or 0 overrides it.
    auto& settings = SpartanSettings::Get();
    const char* env = std::getenv("SPARTAN_DLSS");
    const bool on = env ? env[0] == '1' : settings.startup_dlss;
    if (!on) return nullptr;
    std::string gpu_name;
    if (!ChosenGpuIsNvidia(gpu_name)) {
        std::printf("DLSS: off (the game uses %s, and DLSS needs an NVIDIA RTX card)\n",
                    gpu_name.empty() ? "a GPU it could not identify" : gpu_name.c_str());
        settings.dlss_status = SpartanSettings::Values::DlssUnsupported;
        return nullptr;
    }
    static const std::wstring dir = ExeDir();
    const std::wstring interposer = dir + L"\\sl.interposer.dll";
    if (GetFileAttributesW(interposer.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::printf("DLSS: off (sl.interposer.dll is not next to the game)\n");
        settings.dlss_status = SpartanSettings::Values::DlssMissingFiles;
        return nullptr;
    }
    if (!Signed(interposer)) {
        std::printf("DLSS: off (sl.interposer.dll is not signed by NVIDIA)\n");
        return nullptr;
    }
    g_interposer = LoadLibraryExW(interposer.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g_interposer) {
        std::printf("DLSS: off (sl.interposer.dll did not load, error %lu)\n", GetLastError());
        return nullptr;
    }
    auto* init = reinterpret_cast<PFun_slInit*>(GetProcAddress(g_interposer, "slInit"));
    g_shutdown = reinterpret_cast<PFun_slShutdown*>(GetProcAddress(g_interposer, "slShutdown"));
    g_supported = reinterpret_cast<PFun_slIsFeatureSupported*>(GetProcAddress(g_interposer, "slIsFeatureSupported"));
    auto* gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(g_interposer, "vkGetInstanceProcAddr"));
    g_feature_function = reinterpret_cast<PFun_slGetFeatureFunction*>(GetProcAddress(g_interposer, "slGetFeatureFunction"));
    g_frame_token = reinterpret_cast<PFun_slGetNewFrameToken*>(GetProcAddress(g_interposer, "slGetNewFrameToken"));
    g_set_tags = reinterpret_cast<PFun_slSetTagForFrame*>(GetProcAddress(g_interposer, "slSetTagForFrame"));
    g_set_constants = reinterpret_cast<PFun_slSetConstants*>(GetProcAddress(g_interposer, "slSetConstants"));
    g_evaluate = reinterpret_cast<PFun_slEvaluateFeature*>(GetProcAddress(g_interposer, "slEvaluateFeature"));
    if (!init || !g_shutdown || !g_supported || !gipa || !g_feature_function || !g_frame_token ||
        !g_set_tags || !g_set_constants || !g_evaluate) {
        std::printf("DLSS: off (sl.interposer.dll is missing functions)\n");
        FreeLibrary(g_interposer);
        g_interposer = nullptr;
        return nullptr;
    }

    static const sl::Feature features[] = {sl::kFeatureDLSS};
    static const wchar_t* plugin_dirs[] = {dir.c_str()};
    sl::Preferences pref{};
    pref.showConsole = false;
    pref.logLevel = sl::LogLevel::eDefault;
    pref.pathsToPlugins = plugin_dirs;
    pref.numPathsToPlugins = 1;
    pref.logMessageCallback = LogMessage;
    // No over-the-air downloads: only the DLLs that ship with the game are used.
    pref.flags = sl::PreferenceFlags::eDisableCLStateTracking | sl::PreferenceFlags::eDisableDebugText |
                 sl::PreferenceFlags::eUseFrameBasedResourceTagging;
    pref.featuresToLoad = features;
    pref.numFeaturesToLoad = 1;
    pref.engine = sl::EngineType::eCustom;
    pref.engineVersion = "spartanport";
    pref.projectId = "4f5e8d2a-7c31-4b9e-a6d0-e0e4c9090101";
    pref.renderAPI = sl::RenderAPI::eVulkan;
    const sl::Result result = init(pref, sl::kSDKVersion);
    if (result != sl::Result::eOk) {
        std::printf("DLSS: off (Streamline did not start, result %d)\n", int(result));
        FreeLibrary(g_interposer);
        g_interposer = nullptr;
        return nullptr;
    }
    std::printf("DLSS: Streamline loaded\n");
    return gipa;
}

void OnDevice(vk::PhysicalDevice physical_device) {
    if (!g_interposer) return;
    sl::AdapterInfo adapter{};
    adapter.vkPhysicalDevice = static_cast<VkPhysicalDevice>(physical_device);
    const sl::Result result = g_supported(sl::kFeatureDLSS, adapter);
    g_available = result == sl::Result::eOk;
    if (g_available) {
        void* fn = nullptr;
        if (g_feature_function(sl::kFeatureDLSS, "slDLSSSetOptions", fn) == sl::Result::eOk && fn) {
            g_set_options = reinterpret_cast<PFun_slDLSSSetOptions*>(fn);
            void* optimal = nullptr;
            if (g_feature_function(sl::kFeatureDLSS, "slDLSSGetOptimalSettings", optimal) == sl::Result::eOk) {
                g_optimal = reinterpret_cast<PFun_slDLSSGetOptimalSettings*>(optimal);
            }
        } else {
            std::printf("DLSS: slDLSSSetOptions missing, DLSS off\n");
            g_available = false;
            return;
        }
    }
    if (g_available) {
        std::printf("DLSS: available on this GPU\n");
        SpartanSettings::Get().dlss_status = SpartanSettings::Values::DlssReady;
    } else {
        std::printf("DLSS: not available on this GPU (result %d)\n", int(result));
        SpartanSettings::Get().dlss_status = SpartanSettings::Values::DlssUnsupported;
    }
}

bool Available() {
    return g_available;
}

bool PassWanted() {
    const int aa = SpartanSettings::Get().startup_eoh_aa;
    return g_available || SpartanSettings::IsEohFsr(aa) || SpartanSettings::IsEohSpatial(aa);
}

bool TemporalWanted() {
    return g_available || SpartanSettings::IsEohFsr(SpartanSettings::Get().startup_eoh_aa);
}

void Shutdown() {
    if (!g_interposer) return;
    g_shutdown();
    g_available = false;
}

namespace {

// Eyes of Heaven (vk_dlss.h): the full-screen copy of the finished frame into the scene image,
// and the HUD's vertex shader.
constexpr u64 kCompositeVs = 0x60713c68;
constexpr u64 kCompositePs = 0x4140e404;
constexpr u64 kHudVs = 0xf8772126;

bool DepthFormat(vk::Format format) {
    return format == vk::Format::eD32SfloatS8Uint || format == vk::Format::eD32Sfloat ||
           format == vk::Format::eD24UnormS8Uint || format == vk::Format::eD16Unorm;
}

using Mat = std::array<double, 16>; // 4x4, rows, row vectors (v * M)

Mat Mul(const Mat& a, const Mat& b) {
    Mat r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k) r[i * 4 + j] += a[i * 4 + k] * b[k * 4 + j];
    return r;
}

bool Invert(const Mat& m, Mat& out) {
    double a[4][8];
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 8; ++j) a[i][j] = j < 4 ? m[i * 4 + j] : (j - 4 == i ? 1.0 : 0.0);
    for (int c = 0; c < 4; ++c) {
        int pivot = c;
        for (int r = c + 1; r < 4; ++r)
            if (std::abs(a[r][c]) > std::abs(a[pivot][c])) pivot = r;
        if (std::abs(a[pivot][c]) < 1e-12) return false;
        if (pivot != c)
            for (int j = 0; j < 8; ++j) std::swap(a[c][j], a[pivot][j]);
        const double inv = 1.0 / a[c][c];
        for (int j = 0; j < 8; ++j) a[c][j] *= inv;
        for (int r = 0; r < 4; ++r) {
            if (r == c) continue;
            const double f = a[r][c];
            for (int j = 0; j < 8; ++j) a[r][j] -= f * a[c][j];
        }
    }
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) out[i * 4 + j] = a[i][j + 4];
    return true;
}

sl::float4x4 ToSl(const Mat& m) {
    sl::float4x4 r;
    for (u32 i = 0; i < 4; ++i) {
        r.row[i] = sl::float4(float(m[i * 4]), float(m[i * 4 + 1]), float(m[i * 4 + 2]), float(m[i * 4 + 3]));
    }
    return r;
}

sl::float4x4 Identity() {
    sl::float4x4 m;
    for (u32 i = 0; i < 4; ++i) {
        m.row[i] = sl::float4(i == 0, i == 1, i == 2, i == 3);
    }
    return m;
}

sl::Resource Describe(vk::Image image, vk::ImageView view, vk::Format format, u32 w, u32 h,
                      vk::ImageUsageFlags usage, vk::ImageLayout layout) {
    sl::Resource r(sl::ResourceType::eTex2d, static_cast<VkImage>(image), nullptr,
                   static_cast<VkImageView>(view), static_cast<u32>(layout));
    r.width = w;
    r.height = h;
    r.nativeFormat = static_cast<u32>(format);
    r.mipLevels = 1;
    r.arrayLayers = 1;
    r.flags = 0;
    r.usage = static_cast<u32>(static_cast<VkImageUsageFlags>(usage));
    return r;
}

} // namespace

Pass::Pass(const Instance& instance_, Scheduler& scheduler_, VideoCore::TextureCache& texture_cache_,
           Runtime& runtime_)
    : instance{instance_}, scheduler{scheduler_}, texture_cache{texture_cache_}, runtime{runtime_} {
    dlss_ready = g_available && g_set_options;
    // FSR needs no Streamline: chosen at startup, the pass runs for it alone.
    const int startup_aa = SpartanSettings::Get().startup_eoh_aa;
    enabled = dlss_ready || SpartanSettings::IsEohFsr(startup_aa) || SpartanSettings::IsEohSpatial(startup_aa);
    if (const char* env = std::getenv("SPARTAN_DLSS"); env && env[0] == '1') forced = true;
    if (const char* sign = std::getenv("SPARTAN_FSR_JITTER_SIGN"); sign && sign[0] == '-') {
        fsr_jitter_sign = -1.0f;
    }
    if (SpartanSettings::IsEohFsr(startup_aa) || SpartanSettings::IsEohSpatial(startup_aa)) {
        std::printf("Anti-aliasing: %s on the finished frame, before the HUD\n",
                    SpartanSettings::EohAaLabels[startup_aa]);
    }
    if (const char* sign = std::getenv("SPARTAN_DLSS_JITTER_SIGN"); sign && sign[0] == '-') {
        jitter_sign = -1.0f;
    }
    if (const char* shift = std::getenv("SPARTAN_DLSS_JITTER"); shift && shift[0] == '0') {
        jitter_off = true;
        std::printf("DLSS: sub-pixel shift off (SPARTAN_DLSS_JITTER=0), for testing\n");
    }
    if (const char* flash = std::getenv("SPARTAN_DLSS_FLASH"); flash && flash[0] == '0') {
        flash_enabled = false;
        std::printf("DLSS: colour-flash hint off (SPARTAN_DLSS_FLASH=0)\n");
    }
    if (const char* late = std::getenv("SPARTAN_DLSS_LATE_AA"); late && late[0] == '0') {
        late_enabled = false;
        std::printf("DLSS: smoothing of what is drawn after DLSS off (SPARTAN_DLSS_LATE_AA=0)\n");
    }
    if (dlss_ready) {
        std::printf("DLSS: DLAA on the finished frame, before the HUD (jitter sign %+.0f)\n",
                    jitter_sign);
    }
    if (const char* dir = std::getenv("SPARTAN_DLSS_DUMP"); enabled && dir && dir[0]) {
        dump_dir = dir;
        std::printf("DLSS: test dumps into %s\n", dir);
    }
}

void Pass::Dump(vk::CommandBuffer cmdbuf, int frame, const char* name, vk::Image image, u32 w, u32 h,
                bool depth_aspect, u32 bytes_per_pixel, const char* format) {
    // The image is in General layout; it is copied after the commands recorded so far and written
    // to <dump_dir>/fNNN_<name>_<w>x<h>_<rgba8|f32>.raw once the GPU is done.
    const vk::MemoryBarrier2 before{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eMemoryWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .dstAccessMask = vk::AccessFlagBits2::eTransferRead,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &before});
    const VkDeviceSize size = VkDeviceSize(w) * h * bytes_per_pixel;
    const VkBufferCreateInfo buffer_ci{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
    };
    const VmaAllocationCreateInfo alloc_ci{
        .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT,
        .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
    };
    VkBuffer buffer{};
    VmaAllocation allocation{};
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(instance.GetAllocator(), &buffer_ci, &alloc_ci, &buffer, &allocation, &info) !=
        VK_SUCCESS) {
        std::printf("DLSS dump: no host memory for %s\n", name);
        return;
    }
    const auto aspect = depth_aspect ? vk::ImageAspectFlagBits::eDepth : vk::ImageAspectFlagBits::eColor;
    const vk::BufferImageCopy region{
        .imageSubresource = {aspect, 0, 0, 1},
        .imageExtent = {w, h, 1},
    };
    cmdbuf.copyImageToBuffer(image, vk::ImageLayout::eGeneral, buffer, region);
    const vk::MemoryBarrier2 after{
        .srcStageMask = vk::PipelineStageFlagBits2::eTransfer,
        .srcAccessMask = vk::AccessFlagBits2::eNone,
        .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .dstAccessMask = vk::AccessFlagBits2::eNone,
    };
    cmdbuf.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &after});
    char path[512];
    std::snprintf(path, sizeof(path), "%s/f%03d_%s_%ux%u_%s.raw", dump_dir, frame, name, w, h,
                  format ? format : depth_aspect ? "f32" : "rgba8");
    scheduler.DeferPriorityOperation(
        [allocator = instance.GetAllocator(), buffer, allocation, info, size, file = std::string{path}] {
            vmaInvalidateAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
            if (FILE* f = std::fopen(file.c_str(), "wb")) {
                std::fwrite(info.pMappedData, 1, size, f);
                std::fclose(f);
            }
            vmaDestroyBuffer(allocator, buffer, allocation);
        });
}

Pass::~Pass() {
    if (fsr3) {
        scheduler.Finish();
        ffxVkPortableUpscaleContextDestroy(fsr3);
    }
    const auto device = instance.GetDevice();
    for (auto& entry : views) {
        if (entry.view) device.destroyImageView(entry.view);
    }
}

int Pass::Method() const {
    using namespace SpartanSettings;
    if (forced) return dlss_ready ? EohAaDlss : EohAaOff;
    const auto& s = Get();
    const int aa = s.eoh_aa;
    if (aa == EohAaDlss) {
        // DLSS needs Streamline from startup: until a restart, FSR chosen then keeps running.
        if (dlss_ready) return EohAaDlss;
        const int started = s.startup_eoh_aa;
        return IsEohFsr(started) || IsEohSpatial(started) ? started : EohAaOff;
    }
    if (IsEohFsr(aa)) {
        // FSR 4 needs 8-bit dot products and its model files; without them, FSR 3.1.
        return aa == EohAaFsr4 && fsr4_failed ? EohAaFsr3 : aa;
    }
    if (IsEohSpatial(aa)) return aa;
    return EohAaOff;
}

VideoCore::ImageId Pass::DepthOf(VideoCore::ImageId color) const {
    for (const auto& pair : pairs) {
        if (pair.color == color) return pair.depth;
    }
    return {};
}

void Pass::OnDraw(u64 vs_hash, u64 ps_hash, VideoCore::ImageId color, VideoCore::ImageId depth,
                  float zscale, float zoffset) {
    // Switched off in the menu (live): nothing runs or shifts; the history restarts when it is back.
    const u64 previous_vs = draw_vs, previous_ps = draw_ps;
    draw_color = color;
    draw_vs = vs_hash;
    draw_ps = ps_hash;
    if (Method() == SpartanSettings::EohAaOff) {
        composite_color = {};
        draw_depth = {};
        was_running = false;
        jitter_open = false;
        reset = true;
        misses = 3;
        prev_valid = false;
        late_ready = false;
        return;
    }
    const VideoCore::ImageId composite = composite_color;
    composite_color = {};
    draw_depth = {};
    if (!color) return;
    // Drawn over DLSS's result (the late layer, SmoothLate), unless the frame is copied over it.
    if (late_ready && color == late_scene) {
        if (vs_hash == kCompositeVs && ps_hash == kCompositePs) {
            late_ready = false;
        } else {
            ++late_count;
        }
    }
    if (jitter_open && color == frame_composite) draws_to_start.Add(vs_hash, ps_hash);
    if (!jitter_open && color == scene_image) draws_after.Add(vs_hash, ps_hash);
    // The game copied into the frame again after DLSS ran: the draw that started DLSS came too
    // early (an end-of-frame pass of the game's own); it never starts DLSS again.
    if (!jitter_open && color == scene_image && vs_hash == kCompositeVs && ps_hash == kCompositePs &&
        (start_draw.first || start_draw.second) && !IsEarlyStart(start_draw.first, start_draw.second) &&
        early_n < early_starts.size()) {
        early_starts[early_n++] = start_draw;
        if (early_logs < 8) {
            ++early_logs;
            std::printf("DLSS: the game copied into the frame after DLSS ran; vs %016llx ps %016llx no "
                        "longer starts DLSS\n",
                        static_cast<unsigned long long>(start_draw.first),
                        static_cast<unsigned long long>(start_draw.second));
        }
    }
    // The display pass: the same full-screen copy, into an sRGB image (the display buffer). It starts
    // a frame in the command stream: the upscaled frame is composed for this buffer, the jitter moves.
    if (vs_hash == kCompositeVs && ps_hash == kCompositePs) {
        const auto& target = texture_cache.GetImage(color);
        const auto format = target.info.pixel_format;
        if (format == vk::Format::eR8G8B8A8Srgb || format == vk::Format::eB8G8R8A8Srgb) {
            // The frame was copied into the scene image but no HUD draw followed (the intro
            // cutscenes of a match have no HUD, 2026-11-15): DLSS has not run, so it runs now on the
            // finished picture, before it is shown. Before this the intros went without DLSS.
            // The last copy before this display pass made the finished frame (the image to run on).
            if (last_copy_target && !IsFinal(last_copy_target)) {
                if (final_images[0] && not_final_logs < 10) {
                    ++not_final_logs;
                    std::printf("DLSS: the finished frame is now in another image\n");
                }
                final_images[1] = final_images[0];
                final_images[0] = last_copy_target;
            } else if (last_copy_target && !final_images[0]) {
                final_images[0] = last_copy_target;
            }
            last_copy_target = {};
            last_draws_after = draws_after;
            draws_after = {};
            draws_to_start = {};
            if (jitter_open && frame_composite && IsFinal(frame_composite)) {
                if (const VideoCore::ImageId scene_depth = DepthOf(frame_composite)) {
                    ++stat_end_starts;
                    if (end_start_logs < 3) {
                        ++end_start_logs;
                        std::printf("DLSS: started at the end of a frame without a HUD\n");
                    }
                    Run(frame_composite, scene_depth);
                }
            }
            frame_composite = {};
            // The late layer's outline, before the frame is shown (and composed when upscaling).
            if (late_ready && late_count > 0 && late_enabled) SmoothLate();
            late_ready = false;
            late_dump = -1;
            // Once per frame: a new buffer, or the same one after DLSS ran again.
            if (target.info.guest_address != last_display || ran_since_display) {
                last_display = target.info.guest_address;
                ran_since_display = false;
                OnDisplayPass(target.info.guest_address);
                OnFrameStart();
            }
            return;
        }
    }
    if (composed_pending && color == pending_scene) ++hud_draws;
    if (depth) {
        const auto& c = texture_cache.GetImage(color);
        const auto& d = texture_cache.GetImage(depth);
        if (DepthFormat(d.info.pixel_format) && c.info.size.width == d.info.size.width &&
            c.info.size.height == d.info.size.height) {
            draw_depth = depth;
            draw_width = c.info.size.width;
            draw_height = c.info.size.height;
            draw_zscale = zscale;
            draw_zoffset = zoffset;
            bool known = false;
            for (auto& pair : pairs) {
                if (pair.color == color) {
                    pair.depth = depth;
                    known = true;
                }
            }
            if (!known) {
                pairs[next_pair] = {color, depth};
                next_pair = (next_pair + 1) % pairs.size();
            }
        }
    }
    // The first draw of any kind into this frame's composite target after the copy: everything
    // drawn there afterwards is the HUD and its overlays. Waiting for the HUD shader let overlays
    // drawn before it with other shaders (the scrolling battle message next to R1, the purple
    // combo-breaker flash, 2026-11-15) into DLSS's input, where they smeared like the scene.
    const VideoCore::ImageId hud_target = frame_composite;
    const bool is_copy = vs_hash == kCompositeVs && ps_hash == kCompositePs;
    // Only on the finished frame's image: a draw into an in-between copy waits for the real one.
    if (hud_target && !is_copy && color == hud_target && jitter_open && !IsFinal(hud_target)) {
        ++stat_not_final;
        if (not_final_logs < 10) {
            ++not_final_logs;
            std::printf("DLSS: not starting on an in-between copy of the frame (draw vs %016llx ps "
                        "%016llx)\n",
                        static_cast<unsigned long long>(vs_hash), static_cast<unsigned long long>(ps_hash));
        }
    } else if (hud_target && !is_copy && color == hud_target && jitter_open &&
               !IsEarlyStart(vs_hash, ps_hash)) {
        if (const VideoCore::ImageId composite_depth = DepthOf(hud_target)) {
            start_draw = {vs_hash, ps_hash};
            scene_image = hud_target;
            hud_start = false;
            Run(hud_target, composite_depth);
            if (late_ready) ++late_count; // this draw is the late layer's first
        }
        return;
    }
    // No composite copy right before the HUD this frame: on Neapolis next to the out-of-bounds
    // backdrop (inside the station building, by the outer tracks) the game ends its frame another
    // way (its colour filter is off there, 2026-11-15). DLSS then never ran while the scene was
    // still drawn shifted: the picture shook and had no smoothing. So in a frame where the copy
    // has not come, the first HUD draw into the image DLSS ran on before starts it there. Only
    // into that image: the HUD shader also draws into other images earlier in a normal frame,
    // and starting there ran DLSS on an unfinished frame and again without a camera.
    // Armed only after DLSS missed a frame, off again once the copy is back.
    if (hud_start && vs_hash == kHudVs && jitter_open && !composite && color == scene_image &&
        SceneSize(color)) {
        if (const VideoCore::ImageId scene_depth = DepthOf(color)) {
            if (hud_start_logs < 5) {
                ++hud_start_logs;
                std::printf("DLSS: started at the first HUD draw (no composite copy before it; the "
                            "draw before: vs %016llx ps %016llx)\n",
                            static_cast<unsigned long long>(previous_vs),
                            static_cast<unsigned long long>(previous_ps));
            }
            Run(color, scene_depth);
            if (late_ready) ++late_count; // this draw is the late layer's first
            return;
        }
    }
    if (vs_hash == kCompositeVs && ps_hash == kCompositePs && DepthOf(color) &&
        texture_cache.GetImage(color).info.pixel_format == vk::Format::eR8G8B8A8Unorm) {
        composite_color = color;
        frame_composite = color;
        last_copy_target = color;
        if (jitter_open) draws_to_start.Add(vs_hash, ps_hash);
    }
}

namespace {
float Halton(u32 index, u32 base) {
    float f = 1.0f, r = 0.0f;
    for (; index > 0; index /= base) {
        f /= float(base);
        r += f * float(index % base);
    }
    return r;
}
} // namespace

bool Pass::SceneSize(VideoCore::ImageId image) const {
    if (!image || !width || !height) return false;
    const auto& info = texture_cache.GetImage(image).info;
    return info.size.width == width && info.size.height == height;
}

namespace {
/// Fewest draws that must give the camera for a frame to count as a 3D scene (Run). The main
// menu's hallway gives 7; the backdrop of a stage seen on its own 11-20 (a limit of 16 switched
// DLSS on and off there every few frames: the picture shook).
constexpr u32 kMinCameraDraws = 10;

/// Logs a shader the first time it shows up in `seen` (at most 8 per kind).
void LogOnce(u64 vs, u64 (&seen)[8], u32& logs, const char* what) {
    for (u32 i = 0; i < logs; ++i) {
        if (seen[i] == vs) return;
    }
    if (logs >= 8) return;
    seen[logs++] = vs;
    std::printf("DLSS: %s (vs %016llx)\n", what, static_cast<unsigned long long>(vs));
}
} // namespace

std::array<float, 2> Pass::Jitter(VideoCore::ImageId depth) const noexcept {
    // Only while DLSS has had the camera for a while: during round intros the camera comes and goes,
    // and a shift DLSS cannot resolve shows as shaking.
    const bool steady = jitter_open && was_running && camera_streak >= 8 && !jitter_off && temporal_now;
    const bool scene = depth && depth == jitter_depth;
    if (scene) ++(jitter_open ? (steady ? shifted_draws : plain_draws) : late_draws);
    if (scene && jitter_open) {
        u32 i = 0;
        while (i < sig_now_n && (sig_now[i].vs != draw_vs || sig_now[i].ps != draw_ps)) ++i;
        if (i < sig_now_n) {
            ++sig_now[i].count;
        } else if (sig_now_n < sig_now.size()) {
            sig_now[sig_now_n++] = {draw_vs, draw_ps, 1};
        }
    }
    // 3D objects drawn into another depth image of the scene's size before DLSS runs: in a match
    // the game copies the scene depth into a second image, draws about 14 objects there into
    // their own color images and lays them onto the scene (frame captures of 2026-11-14, passes
    // after the second depth clear). Unshifted, those pixels kept their jaggies under DLSS.
    const bool side = depth && !scene && jitter_open && was_running && SceneSize(depth);
    if (side) {
        ++side_draws;
        LogOnce(draw_vs, side_vs, side_logs, "shifting 3D draws into a second scene-size depth too");
    }
    if (!depth && jitter_open && was_running && SceneSize(draw_color)) {
        ++flat_draws;
        LogOnce(draw_vs, flat_vs, flat_logs, "geometry without depth before DLSS, not shifted");
    }
    return steady && (scene || side) ? jitter : std::array<float, 2>{};
}

float Pass::SceneMipBias(VideoCore::ImageId depth) const noexcept {
    if (!was_running || !depth || !width || out_width <= width) return 0.0f;
    if (depth != jitter_depth && !(jitter_open && SceneSize(depth))) return 0.0f;
    return std::log2(float(width) / float(out_width));
}

void Pass::OnFrameStart() {
    // DLSS was running but did not run in the frame that just ended (its starting point was not
    // seen): that frame's scene was drawn shifted and shown as it was. Stop the shift until DLSS
    // runs again, so the picture does not shake.
    if (jitter_open && was_running) {
        was_running = false;
        camera_streak = 0;
        reset = true;
        hud_start = true;
        ++stat_missed;
        if (missed_logs < 5) {
            ++missed_logs;
            std::printf("DLSS: a frame went by without DLSS; the shift stops until it runs again\n");
        }
    }
    frame_started = true;
    // SMAA and FXAA work on the frame as drawn: no shift.
    temporal_now = !SpartanSettings::IsEohSpatial(Method());
    jitter_index = jitter_index % 16 + 1;
    jitter = {Halton(jitter_index, 2) - 0.5f, Halton(jitter_index, 3) - 0.5f};
    jitter_open = true;
    runs_this_frame = 0;
}

void Pass::OnConstants(const float* d, u32 size, bool copied, VAddr address, bool gpu_written) {
    ++const_calls;
    if (!draw_depth || size < 512) return;
    ++const_depth;
    ++(copied ? const_copied : gpu_written ? const_gpu : const_direct);
    if (const_dump > 0 && const_dumped < 4) {
        ++const_dumped;
        std::printf("DLSS consts: vs %016llx size %u %s at %llx:", static_cast<unsigned long long>(draw_vs),
                    size, copied ? "copied" : gpu_written ? "guest memory (GPU-written)" : "guest memory",
                    static_cast<unsigned long long>(address));
        for (u32 i = 0; i < std::min<u32>(size / 4, 216); ++i) {
            if (i % 16 == 0) std::printf("\n   [%3u]", i);
            std::printf(" %.5g", d[i]);
        }
        std::printf("\n");
    }
    const double w = draw_width, h = draw_height;
    // Two layouts carry the object's world-view-projection (row vectors), its world transform and
    // 1/width, 1/height of the target. The game draws a stage with one shader set or the other and
    // switches between them during play (on Neapolis Train Station every few seconds, for 20-500
    // frames; seen 2026-11-15, layouts from the frame captures of 2026-11-14):
    //  - 512-byte object constants (vs 5d0a6f84 / 3b5daf11): matrix 20-35, world 112-127, 1/size 96-97;
    //  - 864-byte block (vs 8475268d / ps 04a7596d): matrix 68-83, world 104-119 (identity for
    //    the static stage), 1/size 212-213, near/far 8-9;
    //  - 720-byte block (vs 20f79819, the stage's backdrop pieces; on Neapolis the only 3D in view
    //    when looking out at the unreachable part, 2026-11-15): matrix 68-83, world 112-127,
    //    1/size 152-153.
    // Reading only the first, DLSS lost the camera whenever the stage used the second: it stopped
    // the shift and restarted its history, and the picture went jagged for those stretches.
    const bool block = size >= 864 && std::abs(d[212] * w - 1.0) <= 0.01 &&
                       std::abs(d[213] * h - 1.0) <= 0.01;
    const bool backdrop = !block && size >= 720 && std::abs(d[152] * w - 1.0) <= 0.01 &&
                          std::abs(d[153] * h - 1.0) <= 0.01;
    const int at_matrix = block || backdrop ? 68 : 20;
    const int at_world = block ? 104 : 112;
    const int at_size = block ? 212 : backdrop ? 152 : 96;
    const bool sized = std::abs(d[at_size] * w - 1.0) <= 0.01 && std::abs(d[at_size + 1] * h - 1.0) <= 0.01;
    if (sized) {
        ++const_size;
    } else if (!odd_seen) {
        odd_seen = true;
        odd_x = d[at_size] * w;
        odd_y = d[at_size + 1] * h;
    }
    // A perspective matrix: clip w and z columns nearly equal.
    const float* m = d + at_matrix;
    if (std::abs(m[15]) < 1e-3 || std::abs(m[14] / m[15] - 1.0) > 0.05) return;
    ++const_persp;
    // Floats 20-35 are this object's world-view-projection, floats 112-127 its world transform
    // (row vectors, translation in the last row; checked against frame captures): the camera's
    // view-projection is inverse(world) * world-view-projection, the same for every object.
    Mat mvp{}, world{}, inverse_world{};
    for (int i = 0; i < 16; ++i) {
        mvp[i] = m[i];
        world[i] = d[at_world + i];
    }
    if (std::abs(world[3]) > 1e-4 || std::abs(world[7]) > 1e-4 || std::abs(world[11]) > 1e-4 ||
        std::abs(world[15] - 1.0) > 1e-4 || !Invert(world, inverse_world)) {
        return;
    }
    ++const_world;
    const Mat matrix = Mul(inverse_world, mvp);
    const auto same = [&](const Mat& other) {
        for (int i = 0; i < 16; ++i) {
            if (std::abs(matrix[i] - other[i]) > 1e-3 * (1.0 + std::abs(matrix[i]))) return false;
        }
        return true;
    };
    // Counted per depth target: the matrix most draws give is the camera (a sky, an effect or an
    // object with another layout may give something else).
    Candidate* weakest = &candidates[0];
    for (auto& candidate : candidates) {
        if (candidate.count && candidate.depth == draw_depth && same(candidate.matrix)) {
            ++candidate.count;
            if (sized) ++candidate.sized;
            if (block) ++candidate.block;
            return;
        }
        if (candidate.count < weakest->count) weakest = &candidate;
    }
    *weakest = {draw_depth, matrix, 1, sized ? 1u : 0u, block ? 1u : 0u, draw_zscale, draw_zoffset};
}

vk::ImageView Pass::View(const VideoCore::Image& image, vk::Format format, vk::ImageAspectFlags aspect) {
    const vk::Image handle = image.GetImage();
    ViewEntry* oldest = &views[0];
    for (auto& entry : views) {
        if (entry.view && entry.image == handle && entry.uid == image.image_uid &&
            entry.format == format && entry.aspect == aspect) {
            entry.last_use = ++view_uses;
            return entry.view;
        }
        if (entry.last_use < oldest->last_use) oldest = &entry;
    }
    const auto device = instance.GetDevice();
    if (oldest->view) {
        scheduler.DeferOperation([device, view = oldest->view] { device.destroyImageView(view); });
    }
    auto [result, view] = device.createImageView({
        .image = handle,
        .viewType = vk::ImageViewType::e2D,
        .format = format,
        .subresourceRange = {aspect, 0, 1, 0, 1},
    });
    *oldest = {handle, image.image_uid, format, aspect,
               result == vk::Result::eSuccess ? view : vk::ImageView{}, ++view_uses};
    return oldest->view;
}

std::array<u32, 2> Pass::OutputSize(u32 w, u32 h) const {
    const auto& s = SpartanSettings::Get();
    const double ww = s.window_width, wh = s.window_height;
    if (ww <= w || wh <= h) return {w, h};
    const double scale = std::min({ww / w, wh / h, 3.0});
    return {u32(std::lround(w * scale)) & ~1u, u32(std::lround(h * scale)) & ~1u};
}

bool Pass::EnsureResources(u32 w, u32 h, u32 ow, u32 oh) {
    if (output_view && w == width && h == height && ow == out_width && oh == out_height) return true;
    scheduler.Finish();
    const auto device = instance.GetDevice();
    const auto allocator = instance.GetAllocator();
    output_view.reset();
    motion_view.reset();
    before_view.reset();
    fsr_output_view.reset();
    fsr_output = VideoCore::UniqueImage(device, allocator); // made again at the new size by RunFsr
    smaa_edges_view.reset();
    smaa_blend_view.reset();
    smaa_edges = VideoCore::UniqueImage(device, allocator); // and these by RunSpatial
    smaa_blend = VideoCore::UniqueImage(device, allocator);
    const auto make = [&](VideoCore::UniqueImage& image, vk::UniqueImageView& view, vk::Format format,
                          vk::ImageUsageFlags usage, u32 iw, u32 ih) {
        image = VideoCore::UniqueImage(device, allocator);
        image.Create(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = format,
            .extent = {iw, ih, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = usage,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        auto [result, v] = device.createImageViewUnique({
            .image = vk::Image(image),
            .viewType = vk::ImageViewType::e2D,
            .format = format,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        });
        if (result != vk::Result::eSuccess) return false;
        view = std::move(v);
        return true;
    };
    const auto storage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled;
    if (!make(output_image, output_view, vk::Format::eR8G8B8A8Unorm,
              storage | vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst, ow,
              oh) ||
        !make(motion_image, motion_view, vk::Format::eR16G16Sfloat,
              storage | vk::ImageUsageFlagBits::eTransferDst, w, h) ||
        ((ow != w || oh != h) &&
         !make(before_image, before_view, vk::Format::eR8G8B8A8Unorm,
               vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferSrc |
                   vk::ImageUsageFlagBits::eTransferDst, w, h))) {
        std::printf("DLSS: could not make its images, DLSS off\n");
        return false;
    }
    flash_mask_view.reset();
    flash_state_view.reset();
    flash_state_cleared = false;
    if (flash_enabled &&
        (!make(flash_mask, flash_mask_view, vk::Format::eR32Sfloat, storage, w, h) ||
         !make(flash_state, flash_state_view, vk::Format::eR32G32B32A32Sfloat,
               storage | vk::ImageUsageFlagBits::eTransferDst, 2, 1))) {
        std::printf("DLSS: could not make the colour-flash images, hint off\n");
        flash_enabled = false;
    }
    late_edges_view.reset();
    late_result_view.reset();
    if (late_enabled &&
        (!make(late_edges, late_edges_view, vk::Format::eR32Uint,
               vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferSrc, w, h) ||
         !make(late_result, late_result_view, vk::Format::eR8G8B8A8Unorm,
               vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eTransferSrc, w, h))) {
        std::printf("DLSS: could not make the late layer's images, its smoothing off\n");
        late_enabled = false;
    }
    width = w;
    height = h;
    out_width = ow;
    out_height = oh;
    reset = true;
    if (ow == w && oh == h) {
        std::printf("DLSS: DLAA at %ux%u\n", w, h);
    } else {
        std::printf("DLSS: upscaling %ux%u to %ux%u\n", w, h, ow, oh);
    }
    return true;
}

void Pass::CreateComposePipeline() {
    const auto device = instance.GetDevice();
    const std::array<vk::DescriptorSetLayoutBinding, 4> bindings = {{
        {.binding = 0, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 1, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 2, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 3, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
    }};
    auto [layout_result, layout] = device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = u32(bindings.size()),
        .pBindings = bindings.data(),
    });
    if (layout_result != vk::Result::eSuccess) return;
    compose_layout = std::move(layout);
    const vk::PushConstantRange compose_push{.stageFlags = vk::ShaderStageFlagBits::eCompute,
                                             .offset = 0,
                                             .size = sizeof(u32)};
    auto [pl_result, pipeline_layout] = device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &*compose_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &compose_push,
    });
    if (pl_result != vk::Result::eSuccess) return;
    compose_pipeline_layout = std::move(pipeline_layout);
    const auto module = CompileSPV(DLSS_COMPOSE_COMP, device);
    auto [p_result, pipeline] = device.createComputePipelineUnique(
        {}, vk::ComputePipelineCreateInfo{
                .stage = {.stage = vk::ShaderStageFlagBits::eCompute, .module = module, .pName = "main"},
                .layout = *compose_pipeline_layout,
            });
    device.destroyShaderModule(module);
    if (p_result != vk::Result::eSuccess) {
        std::printf("DLSS: the HUD compose pipeline failed, DLSS off\n");
        return;
    }
    compose_pipeline = std::move(pipeline);
}

void Pass::CreateMotionPipeline() {
    motion_pipeline_tried = true;
    const auto device = instance.GetDevice();
    const std::array<vk::DescriptorSetLayoutBinding, 3> bindings = {{
        {.binding = 0, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 1, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 2, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
    }};
    auto [layout_result, layout] = device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = u32(bindings.size()),
        .pBindings = bindings.data(),
    });
    if (layout_result != vk::Result::eSuccess) return;
    motion_layout = std::move(layout);
    auto [pl_result, pipeline_layout] = device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &*motion_layout,
    });
    if (pl_result != vk::Result::eSuccess) return;
    motion_pipeline_layout = std::move(pipeline_layout);
    const auto module = CompileSPV(DLSS_MOTION_COMP, device);
    auto [p_result, pipeline] = device.createComputePipelineUnique(
        {}, vk::ComputePipelineCreateInfo{
                .stage = {.stage = vk::ShaderStageFlagBits::eCompute, .module = module, .pName = "main"},
                .layout = *motion_pipeline_layout,
            });
    device.destroyShaderModule(module);
    if (p_result != vk::Result::eSuccess) {
        std::printf("DLSS: the object motion pipeline failed, camera motion only\n");
        return;
    }
    motion_pipeline = std::move(pipeline);
    std::printf("DLSS: characters' own motion on\n");
}

void Pass::CreateFlashPipeline() {
    flash_pipeline_tried = true;
    const auto device = instance.GetDevice();
    const std::array<vk::DescriptorSetLayoutBinding, 4> bindings = {{
        {.binding = 0, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 1, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 2, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 3, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
    }};
    auto [layout_result, layout] = device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = u32(bindings.size()),
        .pBindings = bindings.data(),
    });
    if (layout_result != vk::Result::eSuccess) return;
    flash_layout = std::move(layout);
    const vk::PushConstantRange push{.stageFlags = vk::ShaderStageFlagBits::eCompute,
                                     .offset = 0,
                                     .size = 3 * sizeof(u32)};
    auto [pl_result, pipeline_layout] = device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &*flash_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push,
    });
    if (pl_result != vk::Result::eSuccess) return;
    flash_pipeline_layout = std::move(pipeline_layout);
    const auto module = CompileSPV(DLSS_FLASH_COMP, device);
    auto [p_result, pipeline] = device.createComputePipelineUnique(
        {}, vk::ComputePipelineCreateInfo{
                .stage = {.stage = vk::ShaderStageFlagBits::eCompute, .module = module, .pName = "main"},
                .layout = *flash_pipeline_layout,
            });
    device.destroyShaderModule(module);
    if (p_result != vk::Result::eSuccess) {
        std::printf("DLSS: the colour-flash pipeline failed, hint off\n");
        return;
    }
    flash_pipeline = std::move(pipeline);
    std::printf("DLSS: colour-flash hint on\n");
}

void Pass::CreateLatePipeline() {
    late_pipeline_tried = true;
    const auto device = instance.GetDevice();
    const std::array<vk::DescriptorSetLayoutBinding, 4> bindings = {{
        {.binding = 0, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 1, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 2, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 3, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
    }};
    auto [layout_result, layout] = device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = u32(bindings.size()),
        .pBindings = bindings.data(),
    });
    if (layout_result != vk::Result::eSuccess) return;
    late_layout = std::move(layout);
    const vk::PushConstantRange push{.stageFlags = vk::ShaderStageFlagBits::eCompute,
                                     .offset = 0,
                                     .size = sizeof(u32)};
    auto [pl_result, pipeline_layout] = device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &*late_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push,
    });
    if (pl_result != vk::Result::eSuccess) return;
    late_pipeline_layout = std::move(pipeline_layout);
    const auto module = CompileSPV(DLSS_LATE_AA_COMP, device);
    auto [p_result, pipeline] = device.createComputePipelineUnique(
        {}, vk::ComputePipelineCreateInfo{
                .stage = {.stage = vk::ShaderStageFlagBits::eCompute, .module = module, .pName = "main"},
                .layout = *late_pipeline_layout,
            });
    device.destroyShaderModule(module);
    if (p_result != vk::Result::eSuccess) {
        std::printf("DLSS: the late layer's smoothing pipeline failed, smoothing off\n");
        return;
    }
    late_pipeline = std::move(pipeline);
    std::printf("DLSS: smoothing the outline of what is drawn after DLSS\n");
}

bool Pass::TakeUpscaled(const VideoCore::Image& scene, Display& out) {
    if (!composed_pending || !pending_has_dlss || !pending_scene || !output_view) return false;
    const auto* pending = texture_cache.TryGetImage(pending_scene, scene.image_uid);
    if (!pending) return false;
    composed_pending = false;
    out = {vk::Image(output_image), vk::Format::eR8G8B8A8Unorm, out_width, out_height, *output_view};
    return true;
}

bool Pass::SmoothHud(vk::CommandBuffer cmdbuf, const HudImages& images) {
    if (!late_pipeline_tried) CreateLatePipeline();
    if (!late_pipeline) return false;
    const vk::DescriptorImageInfo scene_info{.imageView = images.scene, .imageLayout = images.scene_layout};
    const vk::DescriptorImageInfo back_info{.imageView = images.background, .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo edges_info{.imageView = images.edges_view,
                                             .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo result_info{.imageView = images.result,
                                              .imageLayout = vk::ImageLayout::eGeneral};
    const std::array<vk::WriteDescriptorSet, 4> writes = {{
        {.dstBinding = 0, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eSampledImage,
         .pImageInfo = &scene_info},
        {.dstBinding = 1, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eSampledImage,
         .pImageInfo = &back_info},
        {.dstBinding = 2, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage,
         .pImageInfo = &edges_info},
        {.dstBinding = 3, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage,
         .pImageInfo = &result_info},
    }};
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *late_pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *late_pipeline_layout, 0, writes);
    // Mode 0 finds the late layer and its hard outline edges, mode 1 smooths along them.
    u32 mode_value = 0;
    cmdbuf.pushConstants(*late_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(mode_value),
                         &mode_value);
    cmdbuf.dispatch((images.width + 7) / 8, (images.height + 7) / 8, 1);
    const vk::ImageMemoryBarrier2 found{
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .srcAccessMask = vk::AccessFlagBits2::eShaderWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
        .oldLayout = vk::ImageLayout::eGeneral,
        .newLayout = vk::ImageLayout::eGeneral,
        .image = images.edges,
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    };
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &found});
    mode_value = 1;
    cmdbuf.pushConstants(*late_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(mode_value),
                         &mode_value);
    cmdbuf.dispatch((images.width + 7) / 8, (images.height + 7) / 8, 1);
    return true;
}

void Pass::SmoothLate() {
    if (!late_pipeline_tried) CreateLatePipeline();
    if (!late_pipeline || !late_edges_view || !late_result_view) return;
    auto& scene = texture_cache.GetImage(late_scene);
    if (scene.info.size.width != width || scene.info.size.height != height) return;
    const vk::Image back_image = late_upscaling ? vk::Image(before_image) : vk::Image(output_image);
    const vk::ImageView back_view = late_upscaling ? *before_view : *output_view;
    if (!back_image || !back_view) return;
    const vk::ImageView scene_view = View(scene, scene.info.pixel_format, vk::ImageAspectFlagBits::eColor);
    if (!scene_view) return;
    scheduler.EndRendering();
    auto* profiler = GpuProfiler::Get();
    if (profiler && !profiler->Records(&scheduler)) profiler = nullptr;
    const u64 resume = profiler ? profiler->Current() : 0;
    if (profiler) profiler->Mark(0xD155'0002ull, [] { return std::string{"DLSS late layer smoothing"}; });
    runtime.Transit(&scene, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderRead);
    runtime.FlushBarriers();
    const auto cmdbuf = scheduler.CommandBuffer();
    const auto all = vk::PipelineStageFlagBits2::eAllCommands;
    const auto barrier = [&](vk::Image image, vk::ImageLayout old_layout, vk::ImageLayout new_layout,
                             vk::AccessFlags2 src_access, vk::AccessFlags2 dst_access) {
        const vk::ImageMemoryBarrier2 b{
            .srcStageMask = all,
            .srcAccessMask = src_access,
            .dstStageMask = all,
            .dstAccessMask = dst_access,
            .oldLayout = old_layout,
            .newLayout = new_layout,
            .image = image,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    };
    // DLSS's result: when upscaling, the copy before_image (general); else output_image, left as the
    // source of the copy back into the scene image (Run).
    barrier(back_image, late_upscaling ? vk::ImageLayout::eGeneral : vk::ImageLayout::eTransferSrcOptimal,
            vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eMemoryWrite, vk::AccessFlagBits2::eShaderRead);
    barrier(vk::Image(late_edges), vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
            vk::AccessFlagBits2::eNone, vk::AccessFlagBits2::eShaderWrite);
    barrier(vk::Image(late_result), vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
            vk::AccessFlagBits2::eNone, vk::AccessFlagBits2::eShaderWrite);
    SmoothHud(cmdbuf, {scene_view, vk::ImageLayout::eGeneral, back_view, vk::Image(late_edges),
                       *late_edges_view, *late_result_view, width, height});
    barrier(vk::Image(late_result), vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral,
            vk::AccessFlagBits2::eShaderWrite, vk::AccessFlagBits2::eTransferRead);
    if (late_dump >= 0) {
        // The scene image with everything drawn after DLSS, its outline edges, and the smoothed frame.
        Dump(cmdbuf, late_dump, "hud", scene.GetImage(), width, height, false);
        Dump(cmdbuf, late_dump, "edges", vk::Image(late_edges), width, height, false, 4, "r32ui");
        Dump(cmdbuf, late_dump, "late", vk::Image(late_result), width, height, false);
        late_dump = -1;
    }
    barrier(vk::Image(late_result), vk::ImageLayout::eGeneral, vk::ImageLayout::eTransferSrcOptimal,
            vk::AccessFlagBits2::eMemoryWrite, vk::AccessFlagBits2::eTransferRead);
    runtime.Transit(&scene, vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits2::eCopy,
                    vk::AccessFlagBits2::eTransferWrite);
    runtime.FlushBarriers();
    const vk::ImageCopy region{
        .srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .extent = {width, height, 1},
    };
    cmdbuf.copyImage(vk::Image(late_result), vk::ImageLayout::eTransferSrcOptimal, scene.GetImage(),
                     vk::ImageLayout::eTransferDstOptimal, region);
    ++stat_late;
    if (profiler) profiler->Resume(resume);
}

namespace {
FfxVkPortableImage FfxImage(vk::Image image, vk::Format format, u32 w, u32 h, vk::ImageUsageFlags usage,
                            vk::ImageAspectFlags aspect, FfxVkPortableResourceState state) {
    FfxVkPortableImage out{};
    out.structSize = sizeof(out);
    out.image = image;
    out.format = static_cast<VkFormat>(format);
    out.extent = {w, h};
    out.mipCount = 1;
    out.arrayLayers = 1;
    out.usage = static_cast<VkImageUsageFlags>(usage);
    out.aspect = static_cast<VkImageAspectFlags>(aspect);
    out.state = state;
    return out;
}
} // namespace

void Pass::CreateSpatialPipelines() {
    spatial_tried = true;
    const auto device = instance.GetDevice();
    auto [sampler_result, sampler] = device.createSamplerUnique({
        .magFilter = vk::Filter::eLinear,
        .minFilter = vk::Filter::eLinear,
        .mipmapMode = vk::SamplerMipmapMode::eNearest,
        .addressModeU = vk::SamplerAddressMode::eClampToEdge,
        .addressModeV = vk::SamplerAddressMode::eClampToEdge,
        .addressModeW = vk::SamplerAddressMode::eClampToEdge,
        .maxLod = 0.0f,
    });
    if (sampler_result != vk::Result::eSuccess) return;
    spatial_sampler = std::move(sampler);
    // 0 frame, 1 SMAA edges, 2 area table, 3 search table, 4 SMAA weights (all linear, clamp: SMAA's
    // rule 4); 5 the pass's output.
    std::array<vk::DescriptorSetLayoutBinding, 6> bindings{};
    for (u32 i = 0; i < 5; ++i) {
        bindings[i] = {.binding = i, .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                       .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eCompute};
    }
    bindings[5] = {.binding = 5, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1,
                   .stageFlags = vk::ShaderStageFlagBits::eCompute};
    auto [layout_result, layout] = device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = u32(bindings.size()),
        .pBindings = bindings.data(),
    });
    if (layout_result != vk::Result::eSuccess) return;
    spatial_layout = std::move(layout);
    const vk::PushConstantRange push{.stageFlags = vk::ShaderStageFlagBits::eCompute,
                                     .offset = 0,
                                     .size = 4 * sizeof(float)};
    auto [pl_result, pipeline_layout] = device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &*spatial_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push,
    });
    if (pl_result != vk::Result::eSuccess) return;
    spatial_pipeline_layout = std::move(pipeline_layout);
    const std::array<std::span<const u32>, 4> codes = {DLSS_SMAA_EDGES_COMP, DLSS_SMAA_WEIGHTS_COMP,
                                                       DLSS_SMAA_BLEND_COMP, DLSS_FXAA_COMP};
    for (size_t i = 0; i < codes.size(); ++i) {
        const auto module = CompileSPV(codes[i], device);
        auto [p_result, pipeline] = device.createComputePipelineUnique(
            {}, vk::ComputePipelineCreateInfo{
                    .stage = {.stage = vk::ShaderStageFlagBits::eCompute, .module = module, .pName = "main"},
                    .layout = *spatial_pipeline_layout,
                });
        device.destroyShaderModule(module);
        if (p_result != vk::Result::eSuccess) {
            std::printf("Anti-aliasing: the SMAA/FXAA pipelines failed\n");
            for (auto& made : spatial_pipelines) made.reset();
            return;
        }
        spatial_pipelines[i] = std::move(pipeline);
    }
}

bool Pass::RunSpatial(vk::CommandBuffer cmdbuf, int method, VideoCore::Image& color, vk::ImageView color_view,
                      u32 w, u32 h) {
    if (!spatial_tried) CreateSpatialPipelines();
    if (!spatial_pipelines[3]) {
        failed = true;
        return false;
    }
    const bool smaa = method == SpartanSettings::EohAaSmaa;
    const auto device = instance.GetDevice();
    const auto allocator = instance.GetAllocator();
    const auto all = vk::PipelineStageFlagBits2::eAllCommands;
    const auto barrier = [&](vk::Image image, vk::ImageLayout old_layout, vk::ImageLayout new_layout,
                             vk::AccessFlags2 src_access, vk::AccessFlags2 dst_access) {
        const vk::ImageMemoryBarrier2 b{
            .srcStageMask = all,
            .srcAccessMask = src_access,
            .dstStageMask = all,
            .dstAccessMask = dst_access,
            .oldLayout = old_layout,
            .newLayout = new_layout,
            .image = image,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    };
    const auto make = [&](VideoCore::UniqueImage& image, vk::UniqueImageView& view, vk::Format format,
                          vk::ImageUsageFlags usage, u32 iw, u32 ih) {
        image = VideoCore::UniqueImage(device, allocator);
        image.Create(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = format,
            .extent = {iw, ih, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = usage,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        auto [result, v] = device.createImageViewUnique({
            .image = vk::Image(image),
            .viewType = vk::ImageViewType::e2D,
            .format = format,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        });
        if (result != vk::Result::eSuccess) return false;
        view = std::move(v);
        return true;
    };
    if (smaa && !smaa_tables_ready) {
        // SMAA's two lookup tables, uploaded once.
        if (!make(smaa_area, smaa_area_view, vk::Format::eR8G8Unorm,
                  vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst, AREATEX_WIDTH,
                  AREATEX_HEIGHT) ||
            !make(smaa_search, smaa_search_view, vk::Format::eR8Unorm,
                  vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eTransferDst, SEARCHTEX_WIDTH,
                  SEARCHTEX_HEIGHT)) {
            failed = true;
            return false;
        }
        const VkBufferCreateInfo buffer_ci{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = AREATEX_SIZE + SEARCHTEX_SIZE,
            .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        };
        const VmaAllocationCreateInfo alloc_ci{
            .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT,
            .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
        };
        VkBuffer buffer{};
        VmaAllocation allocation{};
        VmaAllocationInfo info{};
        if (vmaCreateBuffer(allocator, &buffer_ci, &alloc_ci, &buffer, &allocation, &info) != VK_SUCCESS) {
            failed = true;
            return false;
        }
        std::memcpy(info.pMappedData, areaTexBytes, AREATEX_SIZE);
        std::memcpy(static_cast<u8*>(info.pMappedData) + AREATEX_SIZE, searchTexBytes, SEARCHTEX_SIZE);
        vmaFlushAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
        barrier(vk::Image(smaa_area), vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal,
                vk::AccessFlagBits2::eNone, vk::AccessFlagBits2::eTransferWrite);
        barrier(vk::Image(smaa_search), vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal,
                vk::AccessFlagBits2::eNone, vk::AccessFlagBits2::eTransferWrite);
        const vk::BufferImageCopy area_copy{
            .bufferOffset = 0,
            .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .imageExtent = {AREATEX_WIDTH, AREATEX_HEIGHT, 1},
        };
        const vk::BufferImageCopy search_copy{
            .bufferOffset = AREATEX_SIZE,
            .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .imageExtent = {SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, 1},
        };
        cmdbuf.copyBufferToImage(vk::Buffer(buffer), vk::Image(smaa_area), vk::ImageLayout::eTransferDstOptimal,
                                 area_copy);
        cmdbuf.copyBufferToImage(vk::Buffer(buffer), vk::Image(smaa_search),
                                 vk::ImageLayout::eTransferDstOptimal, search_copy);
        barrier(vk::Image(smaa_area), vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eGeneral,
                vk::AccessFlagBits2::eTransferWrite, vk::AccessFlagBits2::eShaderRead);
        barrier(vk::Image(smaa_search), vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eGeneral,
                vk::AccessFlagBits2::eTransferWrite, vk::AccessFlagBits2::eShaderRead);
        scheduler.DeferPriorityOperation(
            [allocator, buffer, allocation] { vmaDestroyBuffer(allocator, buffer, allocation); });
        smaa_tables_ready = true;
    }
    const auto storage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled;
    if (smaa && !smaa_edges_view &&
        (!make(smaa_edges, smaa_edges_view, vk::Format::eR8G8B8A8Unorm, storage, w, h) ||
         !make(smaa_blend, smaa_blend_view, vk::Format::eR8G8B8A8Unorm, storage, w, h))) {
        failed = true;
        return false;
    }
    const float metrics[4] = {1.0f / float(w), 1.0f / float(h), float(w), float(h)};
    // One compute pass: `pipeline` with sampled inputs (binding, view) into `target`.
    const auto pass = [&](u32 pipeline, std::initializer_list<std::pair<u32, vk::ImageView>> inputs,
                          vk::ImageView target) {
        std::array<vk::DescriptorImageInfo, 6> infos{};
        std::array<vk::WriteDescriptorSet, 6> writes{};
        u32 n = 0;
        for (const auto& [binding, view] : inputs) {
            infos[n] = {.sampler = *spatial_sampler, .imageView = view, .imageLayout = vk::ImageLayout::eGeneral};
            writes[n] = {.dstBinding = binding, .descriptorCount = 1,
                         .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &infos[n]};
            ++n;
        }
        infos[n] = {.imageView = target, .imageLayout = vk::ImageLayout::eGeneral};
        writes[n] = {.dstBinding = 5, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage,
                     .pImageInfo = &infos[n]};
        ++n;
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *spatial_pipelines[pipeline]);
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *spatial_pipeline_layout, 0,
                                    vk::ArrayProxy<const vk::WriteDescriptorSet>(n, writes.data()));
        cmdbuf.pushConstants(*spatial_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(metrics),
                             metrics);
        cmdbuf.dispatch((w + 7) / 8, (h + 7) / 8, 1);
    };
    const auto rw = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;
    if (smaa) {
        barrier(vk::Image(smaa_edges), vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
                vk::AccessFlagBits2::eNone, vk::AccessFlagBits2::eShaderWrite);
        pass(0, {{0, color_view}}, *smaa_edges_view);
        barrier(vk::Image(smaa_edges), vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral,
                vk::AccessFlagBits2::eShaderWrite, vk::AccessFlagBits2::eShaderRead);
        barrier(vk::Image(smaa_blend), vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
                vk::AccessFlagBits2::eNone, vk::AccessFlagBits2::eShaderWrite);
        pass(1, {{1, *smaa_edges_view}, {2, *smaa_area_view}, {3, *smaa_search_view}}, *smaa_blend_view);
        barrier(vk::Image(smaa_blend), vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral,
                vk::AccessFlagBits2::eShaderWrite, vk::AccessFlagBits2::eShaderRead);
        pass(2, {{0, color_view}, {4, *smaa_blend_view}}, *output_view);
    } else {
        pass(3, {{0, color_view}}, *output_view);
    }
    barrier(vk::Image(output_image), vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral,
            vk::AccessFlagBits2::eShaderWrite, rw);
    static int logged = -1;
    if (logged != method) {
        logged = method;
        std::printf("Anti-aliasing: %s running at %ux%u\n", smaa ? "SMAA 1x (high)" : "FXAA", w, h);
    }
    return true;
}

void Pass::CreateFsrMotionPipeline() {
    fsr_motion_tried = true;
    const auto device = instance.GetDevice();
    const std::array<vk::DescriptorSetLayoutBinding, 3> bindings = {{
        {.binding = 0, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 1, .descriptorType = vk::DescriptorType::eSampledImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
        {.binding = 2, .descriptorType = vk::DescriptorType::eStorageImage, .descriptorCount = 1,
         .stageFlags = vk::ShaderStageFlagBits::eCompute},
    }};
    auto [layout_result, layout] = device.createDescriptorSetLayoutUnique({
        .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
        .bindingCount = u32(bindings.size()),
        .pBindings = bindings.data(),
    });
    if (layout_result != vk::Result::eSuccess) return;
    fsr_motion_layout = std::move(layout);
    const vk::PushConstantRange push{.stageFlags = vk::ShaderStageFlagBits::eCompute,
                                     .offset = 0,
                                     .size = 17 * sizeof(u32)};
    auto [pl_result, pipeline_layout] = device.createPipelineLayoutUnique({
        .setLayoutCount = 1,
        .pSetLayouts = &*fsr_motion_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push,
    });
    if (pl_result != vk::Result::eSuccess) return;
    fsr_motion_pipeline_layout = std::move(pipeline_layout);
    const auto module = CompileSPV(DLSS_FSR_MOTION_COMP, device);
    auto [p_result, pipeline] = device.createComputePipelineUnique(
        {}, vk::ComputePipelineCreateInfo{
                .stage = {.stage = vk::ShaderStageFlagBits::eCompute, .module = module, .pName = "main"},
                .layout = *fsr_motion_pipeline_layout,
            });
    device.destroyShaderModule(module);
    if (p_result != vk::Result::eSuccess) {
        std::printf("Anti-aliasing: the FSR motion pipeline failed, FSR off\n");
        return;
    }
    fsr_motion_pipeline = std::move(pipeline);
}

bool Pass::EnsureFsr3(u32 w, u32 h, u32 ow, u32 oh) {
    if (fsr3 && fsr3_size[0] == w && fsr3_size[1] == h && fsr3_size[2] == ow && fsr3_size[3] == oh) {
        return true;
    }
    if (fsr3) {
        scheduler.Finish();
        ffxVkPortableUpscaleContextDestroy(fsr3);
        fsr3 = nullptr;
    }
    FfxVkPortableDeviceInfo device_info{};
    device_info.structSize = sizeof(device_info);
    device_info.instance = instance.GetInstance();
    device_info.physicalDevice = instance.GetPhysicalDevice();
    device_info.device = instance.GetDevice();
    device_info.getDeviceProcAddr = VULKAN_HPP_DEFAULT_DISPATCHER.vkGetDeviceProcAddr;
    device_info.queue = instance.GetGraphicsQueue();
    device_info.queueFamilyIndex = instance.GetGraphicsQueueFamilyIndex();
    device_info.shaderFloat16Enabled = instance.IsShaderFloat16Enabled();
    device_info.subgroupSizeControlEnabled = instance.IsSubgroupSizeControlEnabled();
    device_info.synchronization2Enabled = VK_TRUE;
    device_info.shaderStorageImageWriteWithoutFormatEnabled = VK_TRUE;
    FfxVkPortableUpscaleCreateInfo create_info{};
    create_info.structSize = sizeof(create_info);
    // The game's frame is 8-bit (not HDR); its depth runs 0 near to 1 far (not inverted).
    create_info.flags = 0;
    create_info.maxRenderSize = {w, h};
    create_info.maxOutputSize = {ow, oh};
    if (const u64 issues = ffxVkPortableValidateUpscaleCreateInfo(&create_info)) {
        std::printf("Anti-aliasing: FSR 3.1 refused the sizes %ux%u -> %ux%u (issues %#llx)\n", w, h, ow, oh,
                    static_cast<unsigned long long>(issues));
        return false;
    }
    if (ffxVkPortableUpscaleContextCreate(&device_info, &create_info, &fsr3) != FFX_VK_PORTABLE_OK) {
        std::printf("Anti-aliasing: FSR 3.1 could not start\n");
        fsr3 = nullptr;
        return false;
    }
    fsr3_size[0] = w;
    fsr3_size[1] = h;
    fsr3_size[2] = ow;
    fsr3_size[3] = oh;
    FfxVkPortableMemoryUsage usage{};
    usage.structSize = sizeof(usage);
    ffxVkPortableUpscaleContextGetMemoryUsage(fsr3, &usage);
    std::printf("Anti-aliasing: FSR 3.1 %ux%u -> %ux%u (%s), %.1f MB\n", w, h, ow, oh,
                w == ow && h == oh ? "native AA" : "upscaling", usage.totalUsageInBytes / 1e6);
    return true;
}

bool Pass::RunFsr(vk::CommandBuffer cmdbuf, int method, VideoCore::Image& color, vk::ImageView color_view,
                  VideoCore::Image& depth, vk::ImageView depth_view, vk::ImageView object_view,
                  bool object_valid, const std::array<double, 16>& clip_to_prev, bool camera_motion,
                  bool jittered, float near_plane, u32 w, u32 h, u32 ow, u32 oh, bool flash) {
    const auto all = vk::PipelineStageFlagBits2::eAllCommands;
    const auto barrier = [&](vk::Image image, vk::ImageLayout old_layout, vk::ImageLayout new_layout,
                             vk::AccessFlags2 src_access, vk::AccessFlags2 dst_access) {
        const vk::ImageMemoryBarrier2 b{
            .srcStageMask = all,
            .srcAccessMask = src_access,
            .dstStageMask = all,
            .dstAccessMask = dst_access,
            .oldLayout = old_layout,
            .newLayout = new_layout,
            .image = image,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    };
    const auto rw = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;
    if (!fsr_motion_tried) CreateFsrMotionPipeline();
    if (!fsr_motion_pipeline) {
        failed = true;
        return false;
    }
    // FSR writes 16-bit float (as its shaders declare); the result goes to output_image after.
    if (!fsr_output_view) {
        fsr_output = VideoCore::UniqueImage(instance.GetDevice(), instance.GetAllocator());
        fsr_output.Create(vk::ImageCreateInfo{
            .imageType = vk::ImageType::e2D,
            .format = vk::Format::eR16G16B16A16Sfloat,
            .extent = {ow, oh, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                     vk::ImageUsageFlagBits::eTransferSrc,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        auto [result, view] = instance.GetDevice().createImageViewUnique({
            .image = vk::Image(fsr_output),
            .viewType = vk::ImageViewType::e2D,
            .format = vk::Format::eR16G16B16A16Sfloat,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        });
        if (result != vk::Result::eSuccess) {
            failed = true;
            return false;
        }
        fsr_output_view = std::move(view);
    }

    // Motion: the characters' own where known, else the camera's from the depth.
    barrier(vk::Image(motion_image), vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
            vk::AccessFlagBits2::eNone, vk::AccessFlagBits2::eShaderWrite);
    const bool objects = object_valid && object_view;
    const vk::DescriptorImageInfo object_info{.imageView = objects ? object_view : depth_view,
                                              .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo depth_info{.imageView = depth_view, .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo motion_info{.imageView = *motion_view, .imageLayout = vk::ImageLayout::eGeneral};
    const std::array<vk::WriteDescriptorSet, 3> writes = {{
        {.dstBinding = 0, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eSampledImage,
         .pImageInfo = &object_info},
        {.dstBinding = 1, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eSampledImage,
         .pImageInfo = &depth_info},
        {.dstBinding = 2, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage,
         .pImageInfo = &motion_info},
    }};
    struct {
        float matrix[16];
        u32 flags;
    } push{};
    for (int i = 0; i < 16; ++i) push.matrix[i] = float(clip_to_prev[i]);
    push.flags = (camera_motion ? 1u : 0u) | (objects ? 2u : 0u);
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *fsr_motion_pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *fsr_motion_pipeline_layout, 0, writes);
    cmdbuf.pushConstants(*fsr_motion_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0, 17 * sizeof(u32),
                         &push);
    cmdbuf.dispatch((w + 7) / 8, (h + 7) / 8, 1);
    barrier(vk::Image(motion_image), vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral,
            vk::AccessFlagBits2::eShaderWrite, vk::AccessFlagBits2::eShaderRead);
    if (objects) ++motion_frames;
    barrier(vk::Image(fsr_output), vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
            vk::AccessFlagBits2::eNone, rw);

    const auto now = std::chrono::steady_clock::now();
    float frame_ms = 1000.0f / 60.0f;
    if (last_run_time.time_since_epoch().count() != 0) {
        frame_ms = std::clamp(std::chrono::duration<float, std::milli>(now - last_run_time).count(), 1.0f, 100.0f);
    }
    last_run_time = now;
    const auto& s = SpartanSettings::Get();
    const float sharpness = std::min(s.sharpness.load(), 1.0f);
    const bool sharpen = s.sharpen && sharpness > 0.0f;
    // The same shift the scene was drawn with (x right, y down, pixels), as DLSS is told.
    const float jx = jittered ? fsr_jitter_sign * jitter[0] : 0.0f;
    const float jy = jittered ? fsr_jitter_sign * jitter[1] : 0.0f;
    const float far_plane = 524288.0f, fov = 0.785398163f;

    if (method == SpartanSettings::EohAaFsr4) {
        if (!fsr4) fsr4 = std::make_unique<Fsr4Upscaler>(instance, scheduler);
        // The model is per scale: Native AA at the same size, else the nearest preset.
        const double ratio = double(ow) / double(w);
        const int preset = ratio < 1.01   ? SpartanSettings::NativeAA
                           : ratio <= 1.55 ? SpartanSettings::Quality
                           : ratio <= 1.75 ? SpartanSettings::Balanced
                           : ratio <= 2.1  ? SpartanSettings::Performance
                                           : SpartanSettings::UltraPerformance;
        const bool ok = fsr4->Record({
            .cmdbuf = cmdbuf,
            .color = {color.GetImage(), color_view, w, h},
            .depth = {depth.GetImage(), depth_view, w, h},
            .motion = {vk::Image(motion_image), *motion_view, w, h},
            .output = {vk::Image(fsr_output), *fsr_output_view, ow, oh},
            .render_width = w,
            .render_height = h,
            .preset = preset,
            .jitter = {jx, jy},
            .frame_ms = frame_ms,
            .near_plane = near_plane,
            .far_plane = far_plane,
            .vertical_fov = fov,
            .sharpness = sharpness,
            .sharpen = sharpen,
            .reset = reset,
            .auto_exposure = false,
            .color_format = color.info.pixel_format,
            .hdr = false,
        });
        if (!ok) {
            const char* problem = fsr4->Problem();
            if (fsr4->Fatal()) {
                fsr4_failed = true;
                std::printf("Anti-aliasing: FSR 4 cannot run here (%s), FSR 3.1 instead\n",
                            problem ? problem : "unknown");
            } else {
                static u32 logs = 0;
                if (logs < 5) {
                    ++logs;
                    std::printf("Anti-aliasing: FSR 4 skipped a frame (%s)\n", problem ? problem : "unknown");
                }
            }
            return false;
        }
        static bool first = true;
        if (first) {
            first = false;
            std::printf("Anti-aliasing: FSR 4 running, %ux%u -> %ux%u (%s)\n", w, h, ow, oh,
                        SpartanSettings::PresetName(preset));
        }
    } else {
        if (!EnsureFsr3(w, h, ow, oh)) {
            failed = true;
            return false;
        }
        FfxVkPortableUpscaleDispatchInfo info{};
        info.structSize = sizeof(info);
        info.commandBuffer = cmdbuf;
        info.color = FfxImage(color.GetImage(), color.info.pixel_format, w, h, color.usage_flags,
                              vk::ImageAspectFlagBits::eColor, FFX_VK_PORTABLE_RESOURCE_STATE_GENERIC_READ);
        info.depth = FfxImage(depth.GetImage(), depth.info.pixel_format, w, h, depth.usage_flags,
                              vk::ImageAspectFlagBits::eDepth, FFX_VK_PORTABLE_RESOURCE_STATE_GENERIC_READ);
        info.motionVectors =
            FfxImage(vk::Image(motion_image), vk::Format::eR16G16Sfloat, w, h,
                     vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                         vk::ImageUsageFlagBits::eTransferDst,
                     vk::ImageAspectFlagBits::eColor, FFX_VK_PORTABLE_RESOURCE_STATE_GENERIC_READ);
        info.output = FfxImage(vk::Image(fsr_output), vk::Format::eR16G16B16A16Sfloat, ow, oh,
                               vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                                   vk::ImageUsageFlagBits::eTransferSrc,
                               vk::ImageAspectFlagBits::eColor, FFX_VK_PORTABLE_RESOURCE_STATE_UNORDERED_ACCESS);
        info.exposure.structSize = sizeof(info.exposure);
        info.reactiveMask.structSize = sizeof(info.reactiveMask);
        // The colour-flash hint (dlss_flash.comp) is FSR's reactive mask: take more of this frame.
        if (flash && fsr_reactive_ok) {
            info.reactiveMask = FfxImage(vk::Image(flash_mask), vk::Format::eR32Sfloat, w, h,
                                         vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled,
                                         vk::ImageAspectFlagBits::eColor, FFX_VK_PORTABLE_RESOURCE_STATE_GENERIC_READ);
        }
        info.transparencyAndCompositionMask.structSize = sizeof(info.transparencyAndCompositionMask);
        info.jitterOffset = {jx, jy};
        info.motionVectorScale = {1.0f, 1.0f};
        info.renderSize = {w, h};
        info.outputSize = {ow, oh};
        info.frameTimeMilliseconds = frame_ms;
        info.preExposure = 1.0f;
        info.cameraNear = near_plane;
        info.cameraFar = far_plane;
        info.cameraVerticalFovRadians = fov;
        info.viewSpaceToMeters = 1.0f;
        info.sharpness = sharpness;
        info.enableSharpening = sharpen ? VK_TRUE : VK_FALSE;
        info.reset = reset ? VK_TRUE : VK_FALSE;
        info.frameId = fsr_frame_id++;
        FfxVkPortableUpscaleCreateInfo create_info{};
        create_info.structSize = sizeof(create_info);
        create_info.maxRenderSize = {w, h};
        create_info.maxOutputSize = {ow, oh};
        u64 issues = ffxVkPortableValidateUpscaleDispatchInfo(&create_info, &info);
        if (issues && info.reactiveMask.image) {
            // Without the colour-flash hint rather than without FSR.
            std::printf("Anti-aliasing: FSR 3.1 refused the colour-flash mask (issues %#llx), left out\n",
                        static_cast<unsigned long long>(issues));
            fsr_reactive_ok = false;
            info.reactiveMask = {};
            info.reactiveMask.structSize = sizeof(info.reactiveMask);
            issues = ffxVkPortableValidateUpscaleDispatchInfo(&create_info, &info);
        }
        if (issues) {
            std::printf("Anti-aliasing: FSR 3.1 refused this frame (issues %#llx), FSR off\n",
                        static_cast<unsigned long long>(issues));
            failed = true;
            return false;
        }
        if (ffxVkPortableUpscaleContextRecordDispatch(fsr3, &info) != FFX_VK_PORTABLE_OK) {
            std::printf("Anti-aliasing: FSR 3.1 dispatch failed, FSR off\n");
            failed = true;
            return false;
        }
        static bool first = true;
        if (first) {
            first = false;
            std::printf("Anti-aliasing: FSR 3.1 running\n");
        }
    }
    // Into output_image (8-bit), where the copy back and the compose read DLSS's result.
    barrier(vk::Image(fsr_output), vk::ImageLayout::eGeneral, vk::ImageLayout::eTransferSrcOptimal,
            vk::AccessFlagBits2::eMemoryWrite, vk::AccessFlagBits2::eTransferRead);
    barrier(vk::Image(output_image), vk::ImageLayout::eGeneral, vk::ImageLayout::eTransferDstOptimal,
            vk::AccessFlagBits2::eMemoryWrite, vk::AccessFlagBits2::eTransferWrite);
    const vk::ImageBlit region{
        .srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .srcOffsets = std::array{vk::Offset3D{0, 0, 0}, vk::Offset3D{s32(ow), s32(oh), 1}},
        .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .dstOffsets = std::array{vk::Offset3D{0, 0, 0}, vk::Offset3D{s32(ow), s32(oh), 1}},
    };
    cmdbuf.blitImage(vk::Image(fsr_output), vk::ImageLayout::eTransferSrcOptimal, vk::Image(output_image),
                     vk::ImageLayout::eTransferDstOptimal, region, vk::Filter::eNearest);
    barrier(vk::Image(output_image), vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eGeneral,
            vk::AccessFlagBits2::eTransferWrite, rw);
    return true;
}

void Pass::OnDisplayPass(VAddr address) {
    std::scoped_lock lock{display_mutex};
    if (composed_pending && diag_lines < 20) {
        ++diag_lines;
        std::printf("DLSS diag: display pass into %#llx, %u HUD draws since DLSS\n",
                    (unsigned long long)address, hud_draws);
    }
    hud_draws = 0;
    if (!composed_pending || failed || !pending_scene) {
        if (auto it = displays.find(address); it != displays.end()) it->second.valid = false;
        return;
    }
    composed_pending = false;
    auto& scene = texture_cache.GetImage(pending_scene);
    pending_scene = {};
    if (scene.info.size.width != width || scene.info.size.height != height) return;
    auto& display = displays[address];
    const auto device = instance.GetDevice();
    if (!display.image || display.width != out_width || display.height != out_height) {
        scheduler.Finish();
        display.view.reset();
        display.image = VideoCore::UniqueImage(device, instance.GetAllocator());
        // Written as RGBA8 through a storage view (dlss_compose.comp); the presenter reads it
        // through an RGBA sRGB view.
        display.image.Create(vk::ImageCreateInfo{
            .flags = vk::ImageCreateFlagBits::eMutableFormat | vk::ImageCreateFlagBits::eExtendedUsage,
            .imageType = vk::ImageType::e2D,
            .format = vk::Format::eR8G8B8A8Unorm,
            .extent = {out_width, out_height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = vk::SampleCountFlagBits::e1,
            .tiling = vk::ImageTiling::eOptimal,
            .usage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled |
                     vk::ImageUsageFlagBits::eTransferSrc,
            .initialLayout = vk::ImageLayout::eUndefined,
        });
        auto [result, view] = device.createImageViewUnique({
            .image = vk::Image(display.image),
            .viewType = vk::ImageViewType::e2D,
            .format = vk::Format::eR8G8B8A8Unorm,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        });
        if (result != vk::Result::eSuccess) {
            display.valid = false;
            return;
        }
        display.view = std::move(view);
        display.width = out_width;
        display.height = out_height;
        std::printf("DLSS: output-size display buffer %ux%u\n", out_width, out_height);
    }
    const vk::ImageView scene_view = View(scene, scene.info.pixel_format, vk::ImageAspectFlagBits::eColor);
    if (!scene_view) return;
    scheduler.EndRendering();
    auto* profiler = GpuProfiler::Get();
    if (profiler && !profiler->Records(&scheduler)) profiler = nullptr;
    const u64 resume = profiler ? profiler->Current() : 0;
    if (profiler) profiler->Mark(0xD155'0001ull, [] { return std::string{"DLSS HUD compose"}; });
    runtime.Transit(&scene, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderRead);
    runtime.FlushBarriers();
    const auto cmdbuf = scheduler.CommandBuffer();
    const vk::ImageMemoryBarrier2 to_write{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eMemoryRead,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderWrite,
        .oldLayout = vk::ImageLayout::eUndefined,
        .newLayout = vk::ImageLayout::eGeneral,
        .image = vk::Image(display.image),
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    };
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_write});
    const vk::ImageMemoryBarrier2 dlss_written{
        .srcStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .srcAccessMask = vk::AccessFlagBits2::eShaderWrite | vk::AccessFlagBits2::eMemoryWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .dstAccessMask = vk::AccessFlagBits2::eShaderRead,
        .oldLayout = vk::ImageLayout::eGeneral,
        .newLayout = vk::ImageLayout::eGeneral,
        .image = vk::Image(output_image),
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    };
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &dlss_written});
    const vk::DescriptorImageInfo upscaled_info{.imageView = *output_view, .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo after_info{.imageView = scene_view, .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo before_info{.imageView = *before_view, .imageLayout = vk::ImageLayout::eGeneral};
    const vk::DescriptorImageInfo display_info{.imageView = *display.view, .imageLayout = vk::ImageLayout::eGeneral};
    const std::array<vk::WriteDescriptorSet, 4> writes = {{
        {.dstBinding = 0, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eSampledImage,
         .pImageInfo = &upscaled_info},
        {.dstBinding = 1, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eSampledImage,
         .pImageInfo = &after_info},
        {.dstBinding = 2, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eSampledImage,
         .pImageInfo = &before_info},
        {.dstBinding = 3, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage,
         .pImageInfo = &display_info},
    }};
    cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *compose_pipeline);
    cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *compose_pipeline_layout, 0, writes);
    const u32 has_dlss = pending_has_dlss ? 1 : 0;
    cmdbuf.pushConstants(*compose_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(has_dlss),
                         &has_dlss);
    cmdbuf.dispatch((out_width + 7) / 8, (out_height + 7) / 8, 1);
    // For the presenter, which reads it after its own barrier from color attachment output.
    const vk::ImageMemoryBarrier2 to_present{
        .srcStageMask = vk::PipelineStageFlagBits2::eComputeShader,
        .srcAccessMask = vk::AccessFlagBits2::eShaderWrite,
        .dstStageMask = vk::PipelineStageFlagBits2::eAllCommands,
        .dstAccessMask = vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eShaderRead,
        .oldLayout = vk::ImageLayout::eGeneral,
        .newLayout = vk::ImageLayout::eGeneral,
        .image = vk::Image(display.image),
        .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
    };
    cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_present});
    if (dump_display >= 0) {
        // The scene image with the HUD, and the frame shown.
        Dump(cmdbuf, dump_display, "after", scene.GetImage(), width, height, false);
        Dump(cmdbuf, dump_display, "shown", vk::Image(display.image), out_width, out_height, false);
        dump_display = -1;
    }
    if (profiler) profiler->Resume(resume);
    display.valid = true;
}

bool Pass::DisplayOverride(VAddr address, Display& out) {
    std::scoped_lock lock{display_mutex};
    const auto it = displays.find(address);
    if (it == displays.end() || !it->second.valid) return false;
    // Read through an RGBA sRGB view, like the game's (BGRA) display buffer: dlss_compose.comp.
    out = {vk::Image(it->second.image), vk::Format::eR8G8B8A8Srgb, it->second.width, it->second.height};
    return true;
}

void Pass::LogDrawChanges(u32 total) {
    // Something popped in or out of the scene since last frame (8 or more draws): which shader
    // pairs changed. Up to 40 lines a run.
    const u32 last = sig_last_total;
    if (last && (total >= last + 8 || last >= total + 8) && sig_logs < 40) {
        ++sig_logs;
        std::printf("DLSS: scene draws %u -> %u:", last, total);
        u32 shown = 0;
        const auto count_in = [](const auto& list, u32 n, u64 vs, u64 ps) {
            for (u32 i = 0; i < n; ++i)
                if (list[i].vs == vs && list[i].ps == ps) return list[i].count;
            return 0u;
        };
        for (u32 i = 0; i < sig_now_n && shown < 8; ++i) {
            const u32 before = count_in(sig_last, sig_last_n, sig_now[i].vs, sig_now[i].ps);
            if (before != sig_now[i].count) {
                ++shown;
                std::printf(" vs %016llx ps %016llx %u->%u;", static_cast<unsigned long long>(sig_now[i].vs),
                            static_cast<unsigned long long>(sig_now[i].ps), before, sig_now[i].count);
            }
        }
        for (u32 i = 0; i < sig_last_n && shown < 8; ++i) {
            if (!count_in(sig_now, sig_now_n, sig_last[i].vs, sig_last[i].ps)) {
                ++shown;
                std::printf(" vs %016llx ps %016llx %u->0;", static_cast<unsigned long long>(sig_last[i].vs),
                            static_cast<unsigned long long>(sig_last[i].ps), sig_last[i].count);
            }
        }
        std::printf("\n");
    }
    sig_last = sig_now;
    sig_last_n = sig_now_n;
    sig_last_total = total;
    sig_now_n = 0;
}

void Pass::Run(VideoCore::ImageId color_id, VideoCore::ImageId composite_depth) {
    ran_since_display = true;
    late_ready = false;
    // DLSS, FSR 3.1 or FSR 4 (Method): a change starts the history over.
    const int method = Method();
    if (method != last_method) {
        if (last_method >= 0) {
            std::printf("Anti-aliasing: now %s\n", SpartanSettings::EohAaLabels[method]);
        }
        last_method = method;
        reset = true;
    }
    const bool use_dlss = method == SpartanSettings::EohAaDlss;
    const bool spatial = SpartanSettings::IsEohSpatial(method); // SMAA, FXAA: no shift, no history
    // This frame's draws into the scene depth (Jitter): shifted, not shifted, and after DLSS ran
    // last frame, before this frame started.
    const u32 frame_shifted = shifted_draws, frame_plain = plain_draws, frame_late = late_draws;
    const u32 frame_side = side_draws, frame_flat = flat_draws;
    shifted_draws = plain_draws = late_draws = side_draws = flat_draws = 0;
    LogDrawChanges(frame_shifted + frame_plain);
    auto& color = texture_cache.GetImage(color_id);
    const u32 w = color.info.size.width, h = color.info.size.height;
    // This frame's camera: the matrix most draws used, with the depth they drew into (the scene's;
    // the composite's own depth can be another one for a frame, e.g. during effects). Same size only.
    // Preferred: the matrix most draws gave whose constants also held 1/width, 1/height (the scene
    // shaders' layout). On Neapolis Train Station (2026-11-15) the game puts other values there for
    // stretches of 20-200 frames every few seconds while the matrices stay the camera's; DLSS then
    // lost the camera, stopped the shift and restarted its history (bursts of jaggies). So without
    // them the matrix most draws gave is taken when it continues last frame's camera (a menu's or a
    // cut's camera does not, and still pauses DLSS).
    const Candidate* best = nullptr;
    const Candidate* loose = nullptr;
    for (const auto& candidate : candidates) {
        if (!candidate.count) continue;
        const auto& d = texture_cache.GetImage(candidate.depth);
        if (d.info.size.width != w || d.info.size.height != h) continue;
        if (candidate.sized && (!best || candidate.sized > best->sized)) best = &candidate;
        if (!loose || candidate.count > loose->count) loose = &candidate;
    }
    camera_loose = false;
    if (!best && loose && prev_valid && was_running) {
        bool continues = true;
        for (int i = 0; i < 16 && continues; ++i) {
            continues = std::abs(loose->matrix[i] - prev_camera[i]) <= 0.1 * (1.0 + std::abs(prev_camera[i]));
        }
        if (continues) {
            best = loose;
            camera_loose = true;
            ++stat_loose;
            if (loose_logs < 10) {
                ++loose_logs;
                std::printf("DLSS: camera taken without 1/width, 1/height (those slots held %.4f, "
                            "%.4f times 1/size)\n", odd_x, odd_y);
            }
        }
    }
    // A 3D scene for DLSS needs a camera most of the picture is drawn with. The main menu's
    // hallway gives one from about 7 draws (2026-11-15) while the rest of its picture does not
    // follow the shift: run there, DLSS was told of a shift the picture did not make (measured
    // 0.1 of the 0.3-0.6 pixel told) and the menu shook. Matches give 100-250, a stage's
    // backdrop on its own 11-20.
    if (best && best->count < kMinCameraDraws) {
        if (few_logs < 5) {
            ++few_logs;
            std::printf("DLSS: camera from only %u draws, not a 3D scene for DLSS\n", best->count);
        }
        best = nullptr;
        camera_loose = false;
    }
    camera_valid = best != nullptr;
    camera_votes = best ? best->count : 0;
    camera_block_votes = best ? best->block : 0;
    if (best) {
        for (int i = 0; i < 16; ++i) camera[i] = best->matrix[i];
        // SPARTAN_EOH_CAMERA_LOG=1 (diagnostic): one "Cam:" line per frame with the camera's
        // position (the near-plane centre) and view direction in world units, from the inverse
        // of this frame's view-projection (row vectors), to measure camera shake at 30 and 60 FPS.
        static const bool cam_log = [] {
            const char* e = std::getenv("SPARTAN_EOH_CAMERA_LOG");
            return e && e[0] == '1';
        }();
        if (cam_log) {
            Mat inv{};
            if (Invert(camera, inv)) {
                auto unproject = [&](double z, double out[3]) {
                    const double p[4] = {0.0, 0.0, z, 1.0};
                    double q[4] = {};
                    for (int c = 0; c < 4; ++c)
                        for (int r = 0; r < 4; ++r) q[c] += p[r] * inv[r * 4 + c];
                    for (int c = 0; c < 3; ++c) out[c] = std::abs(q[3]) > 1e-12 ? q[c] / q[3] : 0.0;
                };
                double n[3], f[3];
                unproject(-1.0, n);
                unproject(1.0, f);
                const double dx = f[0] - n[0], dy = f[1] - n[1], dz = f[2] - n[2];
                const double len = std::sqrt(dx * dx + dy * dy + dz * dz);
                static const auto start = std::chrono::steady_clock::now();
                const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - start).count();
                if (len > 1e-9)
                    std::printf("Cam: %lld %.2f %.2f %.2f %.5f %.5f %.5f\n", ms, n[0], n[1], n[2], dx / len,
                                dy / len, dz / len);
            }
        }
        if (std::abs(best->zscale) > 1e-6f) {
            camera_zscale = best->zscale;
            camera_zoffset = best->zoffset;
        }
        if (!mapping_logged) {
            mapping_logged = true;
            std::printf("DLSS: scene depth = %.4f * clip depth + %.4f\n", camera_zscale, camera_zoffset);
        }
    } else if (camera_logged && miss_messages < 20) {
        // Diagnostics: a frame of a 3D scene without a camera.
        ++miss_messages;
        u32 seen = 0;
        for (const auto& candidate : candidates) seen += candidate.count ? 1 : 0;
        std::printf("DLSS: no camera this frame (%u other-size candidates)\n", seen);
    }
    const VideoCore::ImageId depth_id = best ? best->depth : composite_depth;
    // The scene's draws this frame were shifted when DLSS ran last frame on the same depth.
    // The sign: +1 (SPARTAN_DLSS_JITTER_SIGN=-1 flips it); the owner's A/B test chose +1.
    const float sign = jitter_sign;
    const bool jittered =
        jitter_open && was_running && camera_streak >= 8 && depth_id == jitter_depth && !jitter_off && !spatial;
    jitter_open = false;
    jitter_depth = depth_id;
    auto& depth = texture_cache.GetImage(depth_id);
    candidates = {};
    // Camera: this frame's and the last frame's view-projection (row vectors, clip = p * M).
    // clipToPrevClip = inverse(M) * M_prev; DLSS adds the camera motion from the depth.
    // Streamline builds each pixel's clip position as (x, y, depth image value, 1) (mvec.hlsl), but
    // the depth image holds zscale * (clip z / w) + zoffset: Eyes of Heaven's clip depth runs -w..w
    // and is stored as 0.5 * z + 0.5. So the matrix first turns the stored value into clip depth and
    // at the end back. Measured on dumped match frames (SPARTAN_DLSS_DUMP): without this, DLSS took
    // every surface for twice as far, its camera motion missed by up to a pixel (more near the
    // camera) and the whole picture wobbled; with it the leftover is about 0.15 pixel.
    Mat clip_to_prev{}, prev_to_clip{};
    bool camera_motion = false;
    const double zs = camera_zscale, zo = camera_zoffset;
    const Mat stored_to_clip{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1.0 / zs, 0, 0, 0, -zo / zs, 1};
    const Mat clip_to_stored{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, zs, 0, 0, 0, zo, 1};
    if (camera_valid && prev_valid) {
        Mat inv_cur{}, inv_prev{};
        if (Invert(camera, inv_cur) && Invert(prev_camera, inv_prev)) {
            clip_to_prev = Mul(Mul(stored_to_clip, Mul(inv_cur, prev_camera)), clip_to_stored);
            prev_to_clip = Mul(Mul(stored_to_clip, Mul(inv_prev, camera)), clip_to_stored);
            camera_motion = true;
        }
    }
    // Camera cut (intros, cutscenes, a new shot): most of the picture lands far from where it was
    // last frame. DLSS would blend the old shot in, so its history starts over. Tested on 27 points
    // (3 x 3 across the screen at about 12, 120 and 1200 times the near distance); a cut when more
    // than half of them moved over a quarter of the screen or were behind the last frame's camera.
    // Fast camera swings in a match move points well under a tenth of the screen per frame.
    if (camera_motion) {
        int moved = 0;
        for (const double d : {1.0 - 1.0 / 12.0, 1.0 - 1.0 / 120.0, 1.0 - 1.0 / 1200.0}) {
            for (const double y : {-0.6, 0.0, 0.6}) {
                for (const double x : {-0.6, 0.0, 0.6}) {
                    const double p[4] = {x, y, zo + zs * (2.0 * d - 1.0), 1.0};
                    double q[4] = {};
                    for (int c = 0; c < 4; ++c)
                        for (int r = 0; r < 4; ++r) q[c] += p[r] * clip_to_prev[r * 4 + c];
                    if (q[3] <= 1e-9 || std::abs(q[0] / q[3] - x) > 0.5 || std::abs(q[1] / q[3] - y) > 0.5)
                        ++moved;
                }
            }
        }
        if (moved > 13) {
            reset = true;
            ++stat_cuts;
            if (cut_logs < 10) {
                ++cut_logs;
                std::printf("DLSS: camera cut (%d of 27 points moved far), history restarted\n", moved);
            }
        }
    }
    // Near plane of the stored depth: clip z = A w + b, so stored = (zo + zs A) + zs b / w, the
    // form f / (f - n) - f n / ((f - n) w) of a 0..1 projection: n = -zs b / (zo + zs A).
    double near_plane = 4.0;
    if (camera_valid) {
        int row = 0;
        for (int i = 1; i < 3; ++i)
            if (std::abs(camera[i * 4 + 3]) > std::abs(camera[row * 4 + 3])) row = i;
        if (std::abs(camera[row * 4 + 3]) > 1e-6) {
            const double a = camera[row * 4 + 2] / camera[row * 4 + 3];
            const double b = camera[14] - a * camera[15];
            const double c0 = zo + zs * a, n = -zs * b / c0;
            if (c0 != 0.0 && n > 0.0) near_plane = n;
        }
        if (!camera_logged) {
            camera_logged = true;
            std::printf("DLSS: camera found (near plane %.2f), camera motion on\n", near_plane);
            const_dump = 1; // a normal frame's scene constants, to compare with a gap's
        }
        runs_without_camera = 0;
    } else if (++runs_without_camera == 120 && !camera_logged) {
        std::printf("DLSS: no camera found in 120 frames, no camera motion\n");
    }
    const bool have_camera = camera_valid;
    camera_valid = false;
    // Diagnostics: a camera lost in the middle of play (after a steady stretch), and why.
    ++runs_this_frame;
    if (runs_this_frame > 1) ++stat_double;
    if (!have_camera) {
        ++stat_nocam;
        if (camera_streak >= 8) {
            ++stat_losses;
            if (gap_logs < 40) {
                ++gap_logs;
                std::printf("DLSS: camera lost after %u frames (run %u this frame; vertex constants "
                            "%u, with a scene-size depth %u, 1/size matching %u, perspective %u, "
                            "world matrix ok %u; 1/size slots held %.4f, %.4f times 1/size; by "
                            "route: copied %u, guest memory %u, GPU-written %u)\n",
                            camera_streak, runs_this_frame, const_calls, const_depth, const_size,
                            const_persp, const_world, odd_x, odd_y, const_copied, const_direct,
                            const_gpu);
                // Print the next frame's scene constants (the gap lasts 20+ frames), 3 times.
                if (const_dump_sets < 3) {
                    ++const_dump_sets;
                    const_dump = 1;
                }
            }
        }
    } else if (camera_streak == 0 && misses > 0 && gap_logs < 40) {
        ++gap_logs;
        std::printf("DLSS: camera back after %u frames without\n", misses);
    }
    const_calls = const_depth = const_size = const_persp = const_world = 0;
    const_copied = const_direct = const_gpu = 0;
    if (const_dump > 0 && const_dumped) --const_dump;
    const_dumped = 0;
    odd_seen = false;
    odd_x = odd_y = 0;
    // A short gap (a frame or two without a camera, as at the start of a round) is bridged: DLSS
    // still runs, without camera motion for that frame, so the picture does not jump between DLSS
    // and the plain frame (flicker when upscaling). The last camera stays for the next frame.
    // A longer gap (menus, loading) pauses DLSS and restarts its history.
    bool run = have_camera;
    camera_streak = have_camera ? camera_streak + 1 : 0;
    if (have_camera) {
        prev_camera = camera;
        prev_valid = true;
        misses = 0;
    } else if (++misses > 2) {
        prev_valid = false;
    } else if (was_running) {
        run = true;
    }
    // Only 3D scenes: menus and loading screens have no camera, and their animations would be
    // blended with the last frame (no motion is known for them). The history restarts after them.
    if (run != was_running && state_messages < 20) {
        ++state_messages;
        std::printf(run ? "DLSS: on (3D scene)\n" : "DLSS: paused (no 3D scene: menu or loading)\n");
    }
    was_running = run;
    if (!run) {
        ++stat_paused;
        if (misses > 2) reset = true;
        // While upscaling, the frame still goes through the output-size path, only scaled up: the
        // picture does not switch between it and the presenter's (flicker).
        if (out_width && (out_width != width || out_height != height) && w == width && h == height &&
            compose_pipeline && before_view && output_view) {
            composed_pending = true;
            pending_scene = color_id;
            pending_has_dlss = false;
        }
        return;
    }
    if (!(color.usage_flags & vk::ImageUsageFlagBits::eTransferDst) ||
        !(color.usage_flags & vk::ImageUsageFlagBits::eSampled)) {
        std::printf("DLSS: the scene image cannot take the result, DLSS off\n");
        failed = true;
        return;
    }
    // Upscaling when the window is larger than the render size, in the DLSS mode whose render size
    // range holds it (NVIDIA's table); DLAA otherwise.
    auto [ow, oh] = OutputSize(w, h);
    // FSR takes any render size up to 3x below the output (OutputSize): no mode table.
    if (use_dlss && !(mode_for[0] == w && mode_for[1] == h && mode_for[2] == ow && mode_for[3] == oh)) {
        mode_for[0] = w;
        mode_for[1] = h;
        mode_for[2] = ow;
        mode_for[3] = oh;
        mode = u32(sl::DLSSMode::eDLAA);
        if ((ow != w || oh != h) && g_optimal) {
            static const sl::DLSSMode modes[] = {sl::DLSSMode::eMaxQuality, sl::DLSSMode::eBalanced,
                                                 sl::DLSSMode::eMaxPerformance,
                                                 sl::DLSSMode::eUltraPerformance, sl::DLSSMode::eUltraQuality};
            static const char* const names[] = {"Quality", "Balanced", "Performance", "Ultra Performance",
                                                "Ultra Quality"};
            for (u32 i = 0; i < std::size(modes); ++i) {
                sl::DLSSOptions query{};
                query.mode = modes[i];
                query.outputWidth = ow;
                query.outputHeight = oh;
                sl::DLSSOptimalSettings optimal{};
                if (g_optimal(query, optimal) != sl::Result::eOk) continue;
                if (optimal.renderWidthMin <= w && w <= optimal.renderWidthMax &&
                    optimal.renderHeightMin <= h && h <= optimal.renderHeightMax) {
                    mode = u32(modes[i]);
                    std::printf("DLSS: %s mode for %ux%u to %ux%u (its range %ux%u to %ux%u)\n", names[i], w,
                                h, ow, oh, optimal.renderWidthMin, optimal.renderHeightMin,
                                optimal.renderWidthMax, optimal.renderHeightMax);
                    break;
                }
            }
            if (mode == u32(sl::DLSSMode::eDLAA)) {
                std::printf("DLSS: no mode takes %ux%u to %ux%u, DLAA instead\n", w, h, ow, oh);
            }
        }
    }
    // SMAA and FXAA do not upscale: the frame stays at the render size.
    if ((use_dlss && mode == u32(sl::DLSSMode::eDLAA)) || spatial) {
        ow = w;
        oh = h;
    }
    const bool upscaling = ow != w || oh != h;
    auto& settings = SpartanSettings::Get();
    settings.eoh_aa_running = method;
    settings.dlss_mode = use_dlss ? int(mode) : 0;
    settings.dlss_render_width = int(w);
    settings.dlss_render_height = int(h);
    settings.dlss_output_width = int(ow);
    settings.dlss_output_height = int(oh);
    if (upscaling && !(color.usage_flags & vk::ImageUsageFlagBits::eTransferSrc)) {
        std::printf("DLSS: the scene image cannot be copied, DLSS off\n");
        failed = true;
        return;
    }
    if (!EnsureResources(w, h, ow, oh)) {
        failed = true;
        return;
    }
    if (upscaling && !compose_pipeline) CreateComposePipeline();
    if (upscaling && !compose_pipeline) {
        failed = true;
        return;
    }

    const vk::Format color_format = color.info.pixel_format;
    const vk::Format depth_format = depth.info.pixel_format;
    const vk::ImageView color_view = View(color, color_format, vk::ImageAspectFlagBits::eColor);
    const vk::ImageView depth_view = View(depth, depth_format, vk::ImageAspectFlagBits::eDepth);
    if (!color_view || !depth_view) {
        failed = true;
        return;
    }

    scheduler.EndRendering();
    // SPARTAN_GPU_PROFILE=1: DLSS's GPU time gets its own line.
    auto* profiler = GpuProfiler::Get();
    if (profiler && !profiler->Records(&scheduler)) profiler = nullptr;
    const u64 resume = profiler ? profiler->Current() : 0;
    if (profiler) profiler->Mark(0xD155'0000ull, [] { return std::string{"DLSS"}; });
    runtime.Transit(&depth, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader,
                    vk::AccessFlagBits2::eShaderRead);
    // Read by DLSS.
    runtime.Transit(&color, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eAllCommands,
                    vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eTransferRead);
    runtime.FlushBarriers();
    const auto cmdbuf = scheduler.CommandBuffer();
    const auto all = vk::PipelineStageFlagBits2::eAllCommands;
    const auto barrier = [&](vk::Image image, vk::ImageLayout old_layout, vk::ImageLayout new_layout,
                             vk::AccessFlags2 src_access, vk::AccessFlags2 dst_access) {
        const vk::ImageMemoryBarrier2 b{
            .srcStageMask = all,
            .srcAccessMask = src_access,
            .dstStageMask = all,
            .dstAccessMask = dst_access,
            .oldLayout = old_layout,
            .newLayout = new_layout,
            .image = image,
            .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
        };
        cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
    };
    const auto rw = vk::AccessFlagBits2::eShaderRead | vk::AccessFlagBits2::eShaderWrite;
    // Motion: the characters' own where the object motion pass knows it (dlss_motion.comp), zero
    // elsewhere; Streamline fills the zeros with the camera's motion from the depth.
    if (use_dlss && object_motion && !motion_pipeline_tried) CreateMotionPipeline();
    bool object_valid = false;
    vk::ImageView object_view{};
    // Only with the camera's motion: without it (a bridged frame) Streamline takes the image as
    // the whole motion, in another scale. FSR's motion is made in RunFsr (dlss_fsr_motion.comp).
    if (object_motion && (motion_pipeline || !use_dlss) && camera_motion && !spatial) {
        object_view = object_motion->PrepareRead(cmdbuf, w, h, object_valid);
    }
    if (!use_dlss) {
        // RunFsr writes the motion image.
    } else if (object_valid && object_view) {
        barrier(vk::Image(motion_image), vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
                vk::AccessFlagBits2::eNone, vk::AccessFlagBits2::eShaderWrite);
        const vk::DescriptorImageInfo object_info{.imageView = object_view,
                                                  .imageLayout = vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo depth_info{.imageView = depth_view,
                                                 .imageLayout = vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo motion_info{.imageView = *motion_view,
                                                  .imageLayout = vk::ImageLayout::eGeneral};
        const std::array<vk::WriteDescriptorSet, 3> writes = {{
            {.dstBinding = 0, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eSampledImage,
             .pImageInfo = &object_info},
            {.dstBinding = 1, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eSampledImage,
             .pImageInfo = &depth_info},
            {.dstBinding = 2, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage,
             .pImageInfo = &motion_info},
        }};
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *motion_pipeline);
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *motion_pipeline_layout, 0, writes);
        cmdbuf.dispatch((w + 7) / 8, (h + 7) / 8, 1);
        barrier(vk::Image(motion_image), vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral,
                vk::AccessFlagBits2::eShaderWrite, vk::AccessFlagBits2::eShaderRead);
        ++motion_frames;
    } else {
        barrier(vk::Image(motion_image), vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal,
                vk::AccessFlagBits2::eNone, vk::AccessFlagBits2::eTransferWrite);
        cmdbuf.clearColorImage(vk::Image(motion_image), vk::ImageLayout::eTransferDstOptimal,
                               vk::ClearColorValue{std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f}},
                               vk::ImageSubresourceRange{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1});
        barrier(vk::Image(motion_image), vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eGeneral,
                vk::AccessFlagBits2::eTransferWrite, vk::AccessFlagBits2::eShaderRead);
    }
    barrier(vk::Image(output_image), vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
            vk::AccessFlagBits2::eNone, rw);
    // Sudden whole-picture colour change: DLSS takes more of this frame (dlss_flash.comp).
    if (flash_enabled && !flash_pipeline_tried) CreateFlashPipeline();
    const bool flash = flash_enabled && flash_pipeline && flash_mask_view && flash_state_view && !spatial;
    if (flash) {
        if (!flash_state_cleared) {
            flash_state_cleared = true;
            barrier(vk::Image(flash_state), vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal,
                    vk::AccessFlagBits2::eNone, vk::AccessFlagBits2::eTransferWrite);
            cmdbuf.clearColorImage(vk::Image(flash_state), vk::ImageLayout::eTransferDstOptimal,
                                   vk::ClearColorValue{std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f}},
                                   vk::ImageSubresourceRange{vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1});
            barrier(vk::Image(flash_state), vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eGeneral,
                    vk::AccessFlagBits2::eTransferWrite, rw);
        } else {
            barrier(vk::Image(flash_state), vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral, rw, rw);
        }
        barrier(vk::Image(flash_mask), vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
                vk::AccessFlagBits2::eNone, vk::AccessFlagBits2::eShaderWrite);
        const vk::DescriptorImageInfo color_info{.imageView = color_view,
                                                 .imageLayout = vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo state_info{.imageView = *flash_state_view,
                                                 .imageLayout = vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo mask_info{.imageView = *flash_mask_view,
                                                .imageLayout = vk::ImageLayout::eGeneral};
        const vk::DescriptorImageInfo result_info{.imageView = *output_view,
                                                  .imageLayout = vk::ImageLayout::eGeneral};
        const std::array<vk::WriteDescriptorSet, 4> writes = {{
            {.dstBinding = 0, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eSampledImage,
             .pImageInfo = &color_info},
            {.dstBinding = 1, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage,
             .pImageInfo = &state_info},
            {.dstBinding = 2, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage,
             .pImageInfo = &mask_info},
            {.dstBinding = 3, .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageImage,
             .pImageInfo = &result_info},
        }};
        flash_writes = writes;
        flash_infos = {color_info, state_info, mask_info, result_info};
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *flash_pipeline);
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *flash_pipeline_layout, 0, writes);
        std::array<u32, 3> flash_push{0, w, h};
        cmdbuf.pushConstants(*flash_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0,
                             sizeof(flash_push), flash_push.data());
        cmdbuf.dispatch(1, 1, 1);
        barrier(vk::Image(flash_state), vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral, rw, rw);
        flash_push[0] = 1;
        cmdbuf.pushConstants(*flash_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0,
                             sizeof(flash_push), flash_push.data());
        cmdbuf.dispatch((w + 15) / 16, (h + 15) / 16, 1);
        barrier(vk::Image(flash_mask), vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral,
                vk::AccessFlagBits2::eShaderWrite, vk::AccessFlagBits2::eShaderRead);
    }
    if (upscaling) {
        // Written below from DLSS's result; in the layout the display pass binds it in, also when
        // nothing comes out this frame.
        barrier(vk::Image(before_image), vk::ImageLayout::eUndefined, vk::ImageLayout::eGeneral,
                vk::AccessFlagBits2::eNone, vk::AccessFlagBits2::eMemoryRead);
    }

    sl::FrameToken* token = nullptr;
    const u32 index = frame_index++;
    const sl::ViewportHandle viewport(0u);
    const auto storage = vk::ImageUsageFlagBits::eStorage | vk::ImageUsageFlagBits::eSampled;
    sl::Resource color_res = Describe(color.GetImage(), color_view, color_format, w, h,
                                      color.usage_flags, vk::ImageLayout::eGeneral);
    sl::Resource depth_res = Describe(depth.GetImage(), depth_view, depth_format, w, h,
                                      depth.usage_flags, vk::ImageLayout::eGeneral);
    sl::Resource motion_res =
        Describe(vk::Image(motion_image), *motion_view, vk::Format::eR16G16Sfloat, w, h,
                 storage | vk::ImageUsageFlagBits::eTransferDst, vk::ImageLayout::eGeneral);
    sl::Resource output_res =
        Describe(vk::Image(output_image), *output_view, vk::Format::eR8G8B8A8Unorm, ow, oh,
                 storage | vk::ImageUsageFlagBits::eTransferSrc, vk::ImageLayout::eGeneral);
    sl::Resource flash_res{};
    if (flash) {
        flash_res = Describe(vk::Image(flash_mask), *flash_mask_view, vk::Format::eR32Sfloat, w, h, storage,
                             vk::ImageLayout::eGeneral);
    }
    const sl::Extent extent{0, 0, w, h};
    const sl::Extent out_extent{0, 0, ow, oh};
    const auto life = sl::ResourceLifecycle::eValidUntilEvaluate;
    const sl::ResourceTag tags[] = {
        sl::ResourceTag(&color_res, sl::kBufferTypeScalingInputColor, life, &extent),
        sl::ResourceTag(&output_res, sl::kBufferTypeScalingOutputColor, life, &out_extent),
        sl::ResourceTag(&depth_res, sl::kBufferTypeDepth, life, &extent),
        sl::ResourceTag(&motion_res, sl::kBufferTypeMotionVectors, life, &extent),
        sl::ResourceTag(&flash_res, sl::kBufferTypeBiasCurrentColorHint, life, &extent),
    };
    const u32 tag_count = flash ? 5 : 4;
    auto* sl_cmd = reinterpret_cast<sl::CommandBuffer*>(static_cast<VkCommandBuffer>(cmdbuf));

    sl::DLSSOptions options{};
    options.mode = sl::DLSSMode(mode);
    options.outputWidth = ow;
    options.outputHeight = oh;
    options.colorBuffersHDR = sl::Boolean::eFalse;

    sl::Constants constants{};
    // The game's projection (FUN_00ca91b0: 45 degrees vertical, right-handed, depth 0 to 1).
    const double far_plane = 524288.0;
    const double sy = 1.0 / std::tan(0.5 * 0.785398163), sx = sy * double(h) / double(w);
    const Mat projection{sx, 0, 0, 0, 0, sy, 0, 0, 0, 0, far_plane / (near_plane - far_plane), -1,
                         0, 0, near_plane * far_plane / (near_plane - far_plane), 0};
    Mat inv_projection{};
    Invert(projection, inv_projection);
    constants.cameraViewToClip = ToSl(projection);
    constants.clipToCameraView = ToSl(inv_projection);
    constants.clipToLensClip = Identity();
    constants.clipToPrevClip = camera_motion ? ToSl(clip_to_prev) : Identity();
    constants.prevClipToClip = camera_motion ? ToSl(prev_to_clip) : Identity();
    constants.jitterOffset = jittered ? sl::float2(sign * jitter[0], sign * jitter[1])
                                      : sl::float2(0.0f, 0.0f);
    // The motion image holds -motion / size (dlss_motion.comp): Streamline multiplies by this.
    constants.mvecScale = {1.0f, 1.0f};
    constants.cameraPinholeOffset = {0.0f, 0.0f};
    constants.cameraPos = {0.0f, 0.0f, 0.0f};
    constants.cameraUp = {0.0f, 1.0f, 0.0f};
    constants.cameraRight = {1.0f, 0.0f, 0.0f};
    constants.cameraFwd = {0.0f, 0.0f, 1.0f};
    constants.cameraNear = float(near_plane);
    constants.cameraFar = float(far_plane);
    constants.cameraFOV = 0.785398f;
    constants.cameraAspectRatio = float(w) / float(h);
    constants.depthInverted = sl::Boolean::eFalse;
    // The motion image is zero: with a camera, DLSS works out the camera's motion itself.
    constants.cameraMotionIncluded = camera_motion ? sl::Boolean::eFalse : sl::Boolean::eTrue;
    constants.motionVectors3D = sl::Boolean::eFalse;
    constants.reset = reset ? sl::Boolean::eTrue : sl::Boolean::eFalse;

    if (use_dlss) {
        sl::Result result = g_frame_token(token, &index);
        if (result == sl::Result::eOk) result = g_set_options(viewport, options);
        if (result == sl::Result::eOk) result = g_set_constants(constants, *token, viewport);
        if (result == sl::Result::eOk) result = g_set_tags(*token, viewport, tags, tag_count, sl_cmd);
        if (result == sl::Result::eOk) {
            const sl::BaseStructure* inputs[] = {&viewport};
            result = g_evaluate(sl::kFeatureDLSS, *token, inputs, 1, sl_cmd);
        }
        if (result != sl::Result::eOk) {
            std::printf("DLSS: failed (result %d), DLSS off\n", int(result));
            failed = true;
            return;
        }
    } else if (spatial) {
        if (!RunSpatial(cmdbuf, method, color, color_view, w, h)) {
            if (profiler) profiler->Resume(resume);
            return;
        }
    } else {
        if (!RunFsr(cmdbuf, method, color, color_view, depth, depth_view, object_view, object_valid, clip_to_prev,
                    camera_motion, jittered, float(near_plane), w, h, ow, oh, flash)) {
            // Nothing written: the game's own frame stays this frame; the history starts over.
            reset = true;
            if (profiler) profiler->Resume(resume);
            return;
        }
    }
    reset = false;
    // After a sudden colour change, the shown picture leans on the game's frame for a few frames
    // while DLSS's history catches up (dlss_flash.comp, mode 2).
    if (flash) {
        barrier(vk::Image(output_image), vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral, rw, rw);
        barrier(vk::Image(flash_state), vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral, rw, rw);
        std::array<vk::WriteDescriptorSet, 4> writes = flash_writes;
        for (size_t i = 0; i < writes.size(); ++i) writes[i].pImageInfo = &flash_infos[i];
        cmdbuf.bindPipeline(vk::PipelineBindPoint::eCompute, *flash_pipeline);
        cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eCompute, *flash_pipeline_layout, 0, writes);
        const std::array<u32, 3> flash_push{2, w, h};
        cmdbuf.pushConstants(*flash_pipeline_layout, vk::ShaderStageFlagBits::eCompute, 0,
                             sizeof(flash_push), flash_push.data());
        cmdbuf.dispatch((ow + 15) / 16, (oh + 15) / 16, 1);
        barrier(vk::Image(output_image), vk::ImageLayout::eGeneral, vk::ImageLayout::eGeneral, rw, rw);
    }
    static bool first = true;
    if (first) {
        first = false;
        std::printf("DLSS: running\n");
    }
    if (jittered) ++jittered_frames;
    if (!jittered) ++stat_unshifted;
    if (index % 1200 == 600 && stat_lines < 60) {
        ++stat_lines;
        std::printf("DLSS stats: scene draws shifted %u, not shifted %u, after DLSS %u; into a second "
                    "scene-size depth %u; without depth %u; shift %s; characters' motion in %u of "
                    "the last 1200 frames\n",
                    frame_shifted, frame_plain, frame_late, frame_side, frame_flat,
                    jittered ? "on" : "off", motion_frames);
        std::printf("DLSS stats: camera lost %u times; frames without a camera %u, paused %u, run "
                    "without the shift %u; second runs in a frame %u; camera without 1/size %u; "
                    "frames DLSS missed %u; started at a frame's end %u; camera cuts %u; in-between copies skipped %u; late layer smoothed %u\n",
                    stat_losses, stat_nocam, stat_paused, stat_unshifted, stat_double, stat_loose,
                    stat_missed, stat_end_starts, stat_cuts, stat_not_final, stat_late);
        stat_late = 0;
        stat_end_starts = 0;
        stat_cuts = 0;
        stat_not_final = 0;
        stat_losses = stat_nocam = stat_paused = stat_unshifted = stat_double = stat_loose = 0;
        stat_missed = 0;
        motion_frames = 0;
    }
    if (dump_dir && dumps_left == 0 && jittered && (jittered_frames == 900 || jittered_frames == 2400)) {
        dumps_left = 6;
        dump_next = jittered_frames == 900 ? 0 : 100;
    }
    // F12 in a test run: three frames from now, numbered 200, 210, ... (at most 8 sets, ~300 MB each).
    if (g_dump_request.exchange(false, std::memory_order_relaxed) && dump_dir && dumps_left == 0 &&
        requested_dumps < 8) {
        dumps_left = 3;
        dump_next = 200 + 10 * int(requested_dumps++);
        std::printf("DLSS: dump on request (F12), frames %d-%d\n", dump_next, dump_next + 2);
    }
    if (dumps_left) {
        --dumps_left;
        const int n = dump_next++;
        std::printf("DLSS dump %d: shift %.6f %.6f told %.6f %.6f jittered %d camera %d motion %d "
                    "near %.6f streak %u mode %u %ux%u to %ux%u draws shifted %u plain %u late %u "
                    "side %u flat %u loose %d votes %u of them 864-byte %u\n",
                    n, jitter[0], jitter[1], constants.jitterOffset.x, constants.jitterOffset.y,
                    jittered ? 1 : 0, have_camera ? 1 : 0, camera_motion ? 1 : 0, near_plane,
                    camera_streak, mode, w, h, ow, oh, frame_shifted, frame_plain, frame_late,
                    frame_side, frame_flat, camera_loose ? 1 : 0, camera_votes, camera_block_votes);
        const auto list = [](const char* what, const PairList& l) {
            std::printf("DLSS dump draws %s (%u):", what, l.n);
            for (u32 i = 0; i < l.n && i < l.items.size(); ++i)
                std::printf(" %08llx/%08llx", static_cast<unsigned long long>(l.items[i].first & 0xffffffffu),
                            static_cast<unsigned long long>(l.items[i].second & 0xffffffffu));
            std::printf("\n");
        };
        list("from the copy to DLSS", draws_to_start);
        list("after DLSS, last frame", last_draws_after);
        std::printf("DLSS dump %d camera:", n);
        for (int i = 0; i < 16; ++i) std::printf(" %.9g", camera[i]);
        std::printf("\nDLSS dump %d clip_to_prev:", n);
        for (int i = 0; i < 16; ++i) std::printf(" %.9g", camera_motion ? clip_to_prev[i] : (i % 5 == 0 ? 1.0 : 0.0));
        std::printf("\n");
        Dump(cmdbuf, n, "in", color.GetImage(), w, h, false);
        Dump(cmdbuf, n, "depth", depth.GetImage(), w, h, true);
        Dump(cmdbuf, n, "dlss", vk::Image(output_image), ow, oh, false);
        Dump(cmdbuf, n, "mv", vk::Image(motion_image), w, h, false, 4, "rg16f");
        if (flash) Dump(cmdbuf, n, "bias", vk::Image(flash_mask), w, h, false, 4, "r32f");
        if (object_valid) {
            if (const vk::Image objects = object_motion->Image(w, h)) {
                Dump(cmdbuf, n, "objmv", objects, w, h, false, 16, "rgba32f");
            }
        }
        dump_display = upscaling ? n : -1;
        late_dump = n;
    }
    // What is drawn into the scene image from now on is the late layer (SmoothLate), measured
    // against DLSS's result at the render size: before_image when upscaling, else output_image.
    late_ready = true;
    late_scene = color_id;
    late_upscaling = upscaling;
    late_count = 0;
    if (upscaling) {
        // DLSS's result, shrunk to the render size, back into the scene image, as below without
        // upscaling. Wherever the HUD is see-through (panels, glows, fades) the game's own pixels
        // are shown: without this they were the shifted scene DLSS read, and the background shook
        // under the HUD. The same bytes stay in before_image, to measure the HUD's changes against.
        barrier(vk::Image(output_image), vk::ImageLayout::eGeneral, vk::ImageLayout::eTransferSrcOptimal,
                rw, vk::AccessFlagBits2::eTransferRead);
        barrier(vk::Image(before_image), vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal,
                vk::AccessFlagBits2::eNone, vk::AccessFlagBits2::eTransferWrite);
        const vk::ImageBlit shrink{
            .srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .srcOffsets = std::array{vk::Offset3D{0, 0, 0}, vk::Offset3D{s32(ow), s32(oh), 1}},
            .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .dstOffsets = std::array{vk::Offset3D{0, 0, 0}, vk::Offset3D{s32(w), s32(h), 1}},
        };
        cmdbuf.blitImage(vk::Image(output_image), vk::ImageLayout::eTransferSrcOptimal,
                         vk::Image(before_image), vk::ImageLayout::eTransferDstOptimal, shrink,
                         vk::Filter::eLinear);
        barrier(vk::Image(output_image), vk::ImageLayout::eTransferSrcOptimal, vk::ImageLayout::eGeneral,
                vk::AccessFlagBits2::eTransferRead, rw);
        barrier(vk::Image(before_image), vk::ImageLayout::eTransferDstOptimal,
                vk::ImageLayout::eTransferSrcOptimal, vk::AccessFlagBits2::eTransferWrite,
                vk::AccessFlagBits2::eTransferRead);
        runtime.Transit(&color, vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits2::eCopy,
                        vk::AccessFlagBits2::eTransferWrite);
        runtime.FlushBarriers();
        const vk::ImageCopy back{
            .srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .extent = {w, h, 1},
        };
        cmdbuf.copyImage(vk::Image(before_image), vk::ImageLayout::eTransferSrcOptimal, color.GetImage(),
                         vk::ImageLayout::eTransferDstOptimal, back);
        barrier(vk::Image(before_image), vk::ImageLayout::eTransferSrcOptimal, vk::ImageLayout::eGeneral,
                vk::AccessFlagBits2::eTransferRead, vk::AccessFlagBits2::eShaderRead);
        static bool steady_hud = false;
        if (!steady_hud) {
            steady_hud = true;
            std::printf("DLSS: the HUD is drawn over DLSS's scene (%ux%u)\n", w, h);
        }
        // The HUD is drawn into the scene image at the render size next; the display pass adds it
        // to DLSS's output (OnDisplayPass).
        composed_pending = true;
        pending_scene = color_id;
        pending_has_dlss = true;
        if (profiler) profiler->Resume(resume);
        return;
    }

    // The result back into the scene image; the HUD is drawn on it next.
    barrier(vk::Image(output_image), vk::ImageLayout::eGeneral, vk::ImageLayout::eTransferSrcOptimal,
            rw, vk::AccessFlagBits2::eTransferRead);
    runtime.Transit(&color, vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits2::eCopy,
                    vk::AccessFlagBits2::eTransferWrite);
    runtime.FlushBarriers();
    const vk::ImageCopy region{
        .srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .extent = {w, h, 1},
    };
    cmdbuf.copyImage(vk::Image(output_image), vk::ImageLayout::eTransferSrcOptimal, color.GetImage(),
                     vk::ImageLayout::eTransferDstOptimal, region);
    if (profiler) profiler->Resume(resume);
}

#else

PFN_vkGetInstanceProcAddr LoadLoader() {
    return nullptr;
}
void OnDevice(vk::PhysicalDevice) {}
bool Available() {
    return false;
}
bool PassWanted() {
    return false;
}
bool TemporalWanted() {
    return false;
}
void Shutdown() {}

Pass::Pass(const Instance& instance_, Scheduler& scheduler_, VideoCore::TextureCache& texture_cache_,
           Runtime& runtime_)
    : instance{instance_}, scheduler{scheduler_}, texture_cache{texture_cache_}, runtime{runtime_} {}
Pass::~Pass() = default;
void Pass::OnDraw(u64, u64, VideoCore::ImageId, VideoCore::ImageId, float, float) {}
void Pass::OnDisplayPass(VAddr) {}
bool Pass::DisplayOverride(VAddr, Display&) {
    return false;
}
bool Pass::TakeUpscaled(const VideoCore::Image&, Display&) {
    return false;
}
bool Pass::SmoothHud(vk::CommandBuffer, const HudImages&) {
    return false;
}
int Pass::Method() const {
    return 0;
}

#endif

} // namespace Vulkan::Dlss
