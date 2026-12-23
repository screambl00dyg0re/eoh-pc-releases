// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: NVIDIA DLSS through Streamline (docs/HANDOFF.md, DLSS). Off unless SPARTAN_DLSS=1
// and sl.interposer.dll with its plugins sits next to the executable. Then the interposer stands
// in for vulkan-1.dll as the Vulkan loader: it adds what DLSS needs to the instance and device and
// passes every other call through.
//
// Eyes of Heaven: the finished 3D frame is copied into the scene image by a full-screen draw
// (vs 0x60713c68 / ps 0x4140e404) and the HUD is drawn straight after it (vs 0xf8772126). DLSS
// runs between the two, on that image and the scene depth, and writes its result back, so the HUD
// is drawn on top as before. DLAA (same size in and out). Camera motion: the scene shaders' vertex
// constants (512 bytes) carry the view-projection at floats 20-35 and 1/width, 1/height at 96-97;
// DLSS gets this frame's and the last frame's and works out the camera motion from the depth.
// Characters' own movement is not given yet.
//
// The same pass runs AMD FSR 3.1 and FSR 4 (menu: Anti-aliasing, SpartanSettings::EohAa) in DLSS's
// place, at the same point and with the same camera, shift and characters' motion; FSR gets the
// camera's motion per pixel from dlss_fsr_motion.comp. Without Streamline, only FSR runs.

#pragma once

#include <array>
#include <chrono>
#include <memory>
#include <mutex>
#include <unordered_map>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/texture_cache/image.h"

namespace VideoCore {
class TextureCache;
}

struct FfxVkPortableUpscaleContext;

namespace Vulkan {
class Instance;
class Scheduler;
class Runtime;
class ObjectMotion;
class Fsr4Upscaler;
} // namespace Vulkan

namespace Vulkan::Dlss {

/// Before the first Vulkan call: loads Streamline and returns its vkGetInstanceProcAddr, or null
/// (DLSS off, files missing, unsigned, or slInit failed: the normal loader is used).
PFN_vkGetInstanceProcAddr LoadLoader();

/// After the device is created on `physical_device`: asks whether DLSS runs on it and logs it.
void OnDevice(vk::PhysicalDevice physical_device);

/// Streamline is loaded and DLSS is supported on the device in use.
[[nodiscard]] bool Available();

/// The pass runs this session: DLSS is available, or FSR, SMAA or FXAA was chosen at startup (the
/// pass is set up once, at startup).
[[nodiscard]] bool PassWanted();

/// A method that uses earlier frames (DLSS or FSR) can run this session: the characters' motion
/// (vk_object_motion.h) is set up for it at startup.
[[nodiscard]] bool TemporalWanted();

/// Before the Vulkan device and instance are destroyed.
void Shutdown();

/// Any thread (F12 in a test run with SPARTAN_DLSS_DUMP set): save DLSS's images for the next
/// three frames, as the automatic dumps do.
void RequestDump();

/// Runs DLSS at the point between the finished 3D frame and the HUD.
class Pass {
public:
    Pass(const Instance& instance, Scheduler& scheduler, VideoCore::TextureCache& texture_cache,
         Runtime& runtime);
    ~Pass();

    [[nodiscard]] bool Enabled() const noexcept {
        return enabled && !failed;
    }

    /// Every draw, before it is recorded, with its shaders, first color and depth targets, and how
    /// its depth is stored: depth = zscale * (clip z / w) + zoffset (the viewport's depth mapping).
    void OnDraw(u64 vs_hash, u64 ps_hash, VideoCore::ImageId color, VideoCore::ImageId depth,
                float zscale, float zoffset);

    /// A vertex-stage constant buffer bound for the current draw (after OnDraw). `copied`: read
    /// from the constant ring's copy; else from guest memory at `address`, which the GPU may have
    /// written (`gpu_written`: then this copy can be out of date; diagnostics).
    void OnConstants(const float* data, u32 size, bool copied = true, VAddr address = 0,
                     bool gpu_written = false);

    /// The display pass (start of a frame in the command stream): the next jitter position.
    void OnFrameStart();

    /// Before the display pass that copies the finished frame to the display buffer at `address`:
    /// when DLSS upscaled that frame, the output-size frame (DLSS's scene plus the game's HUD) is
    /// composed for it.
    void OnDisplayPass(VAddr address);

    /// Presenter: the output-size frame standing in for the display buffer at `address`.
    struct Display {
        vk::Image image;
        vk::Format format;
        u32 width, height;
        vk::ImageView view{};
    };
    bool DisplayOverride(VAddr address, Display& display);

    /// For the HUD drawn at the window's size (vk_eoh_ui.h). The enlarged scene DLSS or FSR made
    /// from `scene` this frame (general layout), once: the HUD is then not laid over it here.
    bool TakeUpscaled(const VideoCore::Image& scene, Display& display);
    /// The large frame is shown: the steps that would work on the small one are dropped.
    void FrameShown() noexcept {
        composed_pending = false;
        late_ready = false;
    }
    /// The outline of what is drawn after the anti-aliasing is smoothed too (SmoothLate).
    [[nodiscard]] bool SmoothsHud() const {
        return Enabled() && late_enabled && Method() != 0;
    }
    /// The same smoothing for any image: `scene` with the HUD over `background` without it, both
    /// readable, into `result`; edges and result in the general layout.
    struct HudImages {
        vk::ImageView scene;
        vk::ImageLayout scene_layout;
        vk::ImageView background;
        vk::Image edges;
        vk::ImageView edges_view, result;
        u32 width, height;
    };
    bool SmoothHud(vk::CommandBuffer cmdbuf, const HudImages& images);

    /// Sub-pixel shift (pixels, x right, y down) for a draw with `depth`: the scene's draws before
    /// DLSS runs this frame are shifted by a 16-step Halton pattern, so DLSS sees each pixel at
    /// many positions over time. Zero for everything else. The scene's draws: those into the scene
    /// depth, and into any other depth image of the scene's size (the game draws some 3D objects
    /// into a copy of the scene depth and lays them onto the scene afterwards).
    [[nodiscard]] std::array<float, 2> Jitter(VideoCore::ImageId depth) const noexcept;

    /// Texture LOD bias for a draw with `depth` while upscaling the scene: log2(render / output),
    /// so textures keep the detail of the output size (NVIDIA's guidance). Zero otherwise.
    [[nodiscard]] float SceneMipBias(VideoCore::ImageId depth) const noexcept;

    /// Characters' own motion (vk_object_motion.h, every draw mode): DLSS reads its image.
    void SetObjectMotion(ObjectMotion* motion) noexcept {
        object_motion = motion;
    }
    /// A draw with `depth` belongs to the 3D scene DLSS will read this frame (it runs, the
    /// draw comes before it, into the scene depth): the draws that get object motion.
    [[nodiscard]] bool SceneDraw(VideoCore::ImageId depth) const noexcept {
        return Enabled() && depth && depth == jitter_depth && jitter_open && was_running;
    }
    /// Whether the last OnDraw started a frame (the display pass); clears the flag.
    [[nodiscard]] bool TakeFrameStart() noexcept {
        const bool started = frame_started;
        frame_started = false;
        return started;
    }

private:
    void Run(VideoCore::ImageId color_id, VideoCore::ImageId depth_id);
    bool EnsureResources(u32 w, u32 h, u32 ow, u32 oh);
    /// The output size for a render size: the window, keeping the render's aspect, at most 3x.
    [[nodiscard]] std::array<u32, 2> OutputSize(u32 w, u32 h) const;
    void CreateComposePipeline();
    vk::ImageView View(const VideoCore::Image& image, vk::Format format, vk::ImageAspectFlags aspect);

    const Instance& instance;
    Scheduler& scheduler;
    VideoCore::TextureCache& texture_cache;
    Runtime& runtime;
    bool enabled = false;
    bool failed = false;

    // The anti-aliasing that runs (SpartanSettings::EohAa): DLSS when Streamline is ready, FSR 3.1
    // or FSR 4 otherwise as chosen. A change of method restarts the history.
    [[nodiscard]] int Method() const;
    bool dlss_ready = false;
    int last_method = -1;
    /// FSR: its motion vectors (dlss_fsr_motion.comp into motion_image), then FSR 3.1 or FSR 4 into
    /// output_image. False when FSR could not run this frame.
    bool RunFsr(vk::CommandBuffer cmdbuf, int method, VideoCore::Image& color, vk::ImageView color_view,
                VideoCore::Image& depth, vk::ImageView depth_view, vk::ImageView object_view, bool object_valid,
                const std::array<double, 16>& clip_to_prev, bool camera_motion, bool jittered, float near_plane,
                u32 w, u32 h, u32 ow, u32 oh, bool flash);
    bool EnsureFsr3(u32 w, u32 h, u32 ow, u32 oh);
    void CreateFsrMotionPipeline();
    VideoCore::UniqueImage fsr_output; ///< output size, rgba16f: FSR writes here, blitted to output_image
    vk::UniqueImageView fsr_output_view;
    FfxVkPortableUpscaleContext* fsr3 = nullptr;
    u32 fsr3_size[4] = {};
    std::unique_ptr<Fsr4Upscaler> fsr4;
    bool fsr4_failed = false;
    bool fsr_motion_tried = false;
    vk::UniqueDescriptorSetLayout fsr_motion_layout;
    vk::UniquePipelineLayout fsr_motion_pipeline_layout;
    vk::UniquePipeline fsr_motion_pipeline;
    // SMAA and FXAA (spatial: each frame alone, no shift, no motion): dlss_smaa.comp and
    // dlss_fxaa.comp write output_image, which then goes back into the scene image as DLAA's does.
    bool RunSpatial(vk::CommandBuffer cmdbuf, int method, VideoCore::Image& color, vk::ImageView color_view,
                    u32 w, u32 h);
    void CreateSpatialPipelines();
    bool spatial_tried = false;
    bool temporal_now = true; ///< the method running uses the shift (DLSS, FSR); set each frame
    vk::UniqueSampler spatial_sampler;
    vk::UniqueDescriptorSetLayout spatial_layout;
    vk::UniquePipelineLayout spatial_pipeline_layout;
    std::array<vk::UniquePipeline, 4> spatial_pipelines; ///< SMAA edges, weights, blend; FXAA
    VideoCore::UniqueImage smaa_edges, smaa_blend, smaa_area, smaa_search;
    vk::UniqueImageView smaa_edges_view, smaa_blend_view, smaa_area_view, smaa_search_view;
    bool smaa_tables_ready = false;
    float fsr_jitter_sign = 1.0f; ///< SPARTAN_FSR_JITTER_SIGN=-1 flips what FSR is told
    bool fsr_reactive_ok = true;  ///< FSR 3.1 takes the colour-flash hint as its reactive mask
    u64 fsr_frame_id = 0;
    std::chrono::steady_clock::time_point last_run_time{};

    /// The depth last drawn together with `color` at the same size, or none.
    [[nodiscard]] VideoCore::ImageId DepthOf(VideoCore::ImageId color) const;

    VideoCore::ImageId composite_color{}; ///< the scene image the last draw copied the frame into
    struct Pair {
        VideoCore::ImageId color, depth;
    };
    std::array<Pair, 8> pairs{}; ///< recent color targets and the same-size depth drawn with them
    u32 next_pair = 0;
    /// The current draw's depth when it draws color into a same-size target (else none), and that size.
    VideoCore::ImageId draw_depth{};
    u32 draw_width = 0, draw_height = 0;
    VideoCore::ImageId draw_color{}; ///< the current draw's first color target (or none)
    u64 draw_vs = 0, draw_ps = 0;    ///< and its shaders (diagnostics)
    u32 hud_start_logs = 0, missed_logs = 0, stat_missed = 0;
    VideoCore::ImageId scene_image{}; ///< the image DLSS last ran on after the composite copy
    bool hud_start = false; ///< DLSS missed a frame: start at the first HUD draw into scene_image
    VideoCore::ImageId frame_composite{}; ///< this frame's composite copy target (end-of-frame start)
    u32 end_start_logs = 0, stat_end_starts = 0;
    /// A depth or color image of the size DLSS last read (the render size).
    [[nodiscard]] bool SceneSize(VideoCore::ImageId image) const;
    float draw_zscale = 1.0f, draw_zoffset = 0.0f; ///< the current draw's depth mapping
    /// View-projections seen since the last run, per depth target, with how many draws used them.
    struct Candidate {
        VideoCore::ImageId depth{};
        std::array<double, 16> matrix{}; ///< the camera's view-projection (rows, row vectors)
        u32 count = 0;
        u32 sized = 0; ///< of those, draws whose constants also held 1/width, 1/height
        u32 block = 0; ///< of those, draws with the 864-byte block layout (OnConstants)
        float zscale = 1.0f, zoffset = 0.0f; ///< depth = zscale * (clip z / w) + zoffset
    };
    bool camera_loose = false; ///< this frame's camera came without 1/width, 1/height (Run)
    u32 camera_votes = 0, camera_block_votes = 0; ///< draws that gave it, and of those 864-byte ones
    u32 few_logs = 0; ///< "camera from only N draws" messages
    std::array<Candidate, 8> candidates{};
    std::array<double, 16> camera{}, prev_camera{};  ///< view-projection, rows (row vectors)
    float camera_zscale = 1.0f, camera_zoffset = 0.0f; ///< the camera's depth mapping
    bool mapping_logged = false;
    bool camera_valid = false, prev_valid = false;
    bool camera_logged = false;
    u32 runs_without_camera = 0;
    bool was_running = false; ///< DLSS ran on the last frame (a 3D scene)
    u32 state_messages = 0;
    u32 miss_messages = 0;
    u32 misses = 0; ///< frames in a row without a camera
    VideoCore::ImageId jitter_depth{}; ///< the scene depth DLSS read last frame
    std::array<float, 2> jitter{};     ///< this frame's shift
    bool jitter_open = false;          ///< between the frame start and DLSS's run
    u32 jitter_index = 0;
    float jitter_sign = 1.0f;          ///< SPARTAN_DLSS_JITTER_SIGN=-1 flips what DLSS is told
    bool forced = false;               ///< SPARTAN_DLSS=1: on whatever the menu says
    // Upscaling: the mode chosen for the current sizes, and the frame waiting for its display pass.
    u32 mode = 0;          ///< sl::DLSSMode
    u32 mode_for[4] = {};  ///< the render and output size `mode` was chosen for
    bool composed_pending = false;
    bool pending_has_dlss = false; ///< the pending frame has DLSS's scene (else it is only scaled up)
    u32 diag_lines = 0;
    u32 hud_draws = 0;      ///< draws into the scene image after DLSS this frame (diagnostics)
    VAddr last_display = 0; ///< the display buffer of the last display pass
    bool ran_since_display = false;
    u32 camera_streak = 0; ///< frames in a row with a camera; the jitter waits for a steady one
    VideoCore::ImageId pending_scene{};
    vk::UniqueDescriptorSetLayout compose_layout;
    vk::UniquePipelineLayout compose_pipeline_layout;
    vk::UniquePipeline compose_pipeline;
    struct DisplayImage {
        VideoCore::UniqueImage image;
        vk::UniqueImageView view;
        u32 width = 0, height = 0;
        bool valid = false;
    };
    std::unordered_map<VAddr, DisplayImage> displays;
    std::mutex display_mutex;

    u32 width = 0, height = 0, out_width = 0, out_height = 0;
    VideoCore::UniqueImage before_image; ///< upscaling: the scene image DLSS read (render size)
    vk::UniqueImageView before_view;
    VideoCore::UniqueImage output_image;
    VideoCore::UniqueImage motion_image;
    vk::UniqueImageView output_view;
    vk::UniqueImageView motion_view;
    struct ViewEntry {
        vk::Image image;
        u64 uid = 0;
        vk::Format format{};
        vk::ImageAspectFlags aspect{};
        vk::ImageView view;
        u64 last_use = 0;
    };
    std::array<ViewEntry, 4> views{};
    u64 view_uses = 0;
    u32 frame_index = 0;
    bool reset = true;

    // SPARTAN_DLSS_DUMP=<folder>: two sets of six frames (after 900 and 2400 shifted frames) are
    // saved as raw images with their constants in the log, for checking DLSS offline: the camera
    // motion, the shift, what the HUD covers. Off otherwise.
    void Dump(vk::CommandBuffer cmdbuf, int frame, const char* name, vk::Image image, u32 w, u32 h,
              bool depth_aspect, u32 bytes_per_pixel = 4, const char* format = nullptr);

    // Object motion into DLSS's motion image (dlss_motion.comp).
    void CreateMotionPipeline();
    ObjectMotion* object_motion = nullptr;
    bool frame_started = false;
    vk::UniqueDescriptorSetLayout motion_layout;
    vk::UniquePipelineLayout motion_pipeline_layout;
    vk::UniquePipeline motion_pipeline;
    bool motion_pipeline_tried = false;

    // Sudden whole-picture colour changes (dlss_flash.comp): DLSS's bias-to-current-colour hint.
    // SPARTAN_DLSS_FLASH=0 turns it off.
    void CreateFlashPipeline();
    VideoCore::UniqueImage flash_state; ///< 2 x 1 rgba32f: last average colour, this frame's hint
    VideoCore::UniqueImage flash_mask;  ///< render size, r32f: the hint for every pixel
    vk::UniqueImageView flash_state_view;
    vk::UniqueImageView flash_mask_view;
    vk::UniqueDescriptorSetLayout flash_layout;
    vk::UniquePipelineLayout flash_pipeline_layout;
    vk::UniquePipeline flash_pipeline;
    bool flash_pipeline_tried = false;
    bool flash_state_cleared = false;
    bool flash_enabled = true;
    // The finished frame: the image of the last composite copy before the display pass, learned per
    // frame (two kept, in case the game alternates). The game also copies the scene into in-between
    // images first; DLSS started on one of those now and then (its alpha 0, before the colour
    // filter: the "colour flashes" of 2026-11-15) and blended them with finished frames.
    std::array<VideoCore::ImageId, 2> final_images{};
    VideoCore::ImageId last_copy_target{};
    u32 stat_not_final = 0, not_final_logs = 0;
    [[nodiscard]] bool IsFinal(VideoCore::ImageId image) const {
        return (!final_images[0] && !final_images[1]) || image == final_images[0] ||
               image == final_images[1];
    }
    // Diagnostics for the dumps: the draws into the frame's image from its copy up to DLSS's start
    // (this frame), and after DLSS until the display pass (last frame), as shader pairs.
    struct PairList {
        std::array<std::pair<u64, u64>, 10> items{};
        u32 n = 0;
        void Add(u64 vs, u64 ps) {
            if (n < items.size()) items[n] = {vs, ps};
            ++n;
        }
    };
    PairList draws_to_start, draws_after, last_draws_after;
    // Draws that must not start DLSS: they belong to the game's own end-of-frame passes, which a
    // second composite copy follows (seen 2026-11-15 at the train station: copy, 8b54e938/59730316,
    // copy again, then the HUD; starting at 8b54e938 ran DLSS on an unfinished frame (alpha 0, before
    // the colour filter) whose result the second copy overwrote: the "colour flashes"). Learned at
    // run time too: a copy into the frame after DLSS ran marks the draw that started it.
    std::array<std::pair<u64, u64>, 8> early_starts{{{0x000000008b54e938ull, 0x0000000059730316ull}}};
    u32 early_n = 1, early_logs = 0;
    std::pair<u64, u64> start_draw{};
    [[nodiscard]] bool IsEarlyStart(u64 vs, u64 ps) const {
        for (u32 i = 0; i < early_n; ++i)
            if (early_starts[i].first == vs && early_starts[i].second == ps) return true;
        return false;
    }
    // What the game draws after DLSS (the HUD, intro name cards, portrait cards, ability lettering,
    // speed lines) has no anti-aliasing of its own: before the frame is shown, the outline of that
    // late layer is smoothed (dlss_late_aa.comp), measured against DLSS's result still under it.
    // SPARTAN_DLSS_LATE_AA=0 turns it off.
    void CreateLatePipeline();
    void SmoothLate();
    bool late_enabled = true;
    bool late_pipeline_tried = false;
    VideoCore::UniqueImage late_edges;  ///< render size, r32ui: the late layer and its outline
    VideoCore::UniqueImage late_result; ///< render size: the smoothed frame, copied back
    vk::UniqueImageView late_edges_view;
    vk::UniqueImageView late_result_view;
    vk::UniqueDescriptorSetLayout late_layout;
    vk::UniquePipelineLayout late_pipeline_layout;
    vk::UniquePipeline late_pipeline;
    VideoCore::ImageId late_scene{}; ///< the image DLSS's result is in this frame (render size)
    bool late_ready = false;  ///< DLSS ran this frame and its result is still in late_scene
    bool late_upscaling = false; ///< DLSS's result at the render size is before_image (else output_image)
    u32 late_count = 0;       ///< draws into late_scene since DLSS ran
    int late_dump = -1;       ///< the dumped frame whose late layer is saved too, or -1
    u32 stat_late = 0;        ///< frames smoothed (stats)
    bool jitter_off = false; ///< SPARTAN_DLSS_JITTER=0: no sub-pixel shift (testing)
    std::array<vk::WriteDescriptorSet, 4> flash_writes{}; ///< this frame's, for the pass after DLSS
    std::array<vk::DescriptorImageInfo, 4> flash_infos{};

    // Diagnostics: the scene's draws by shader pair, this frame and last; when the count jumps
    // (something popping in or out), the pairs that changed are logged.
    struct DrawSig {
        u64 vs = 0, ps = 0;
        u32 count = 0;
    };
    mutable std::array<DrawSig, 64> sig_now{};
    std::array<DrawSig, 64> sig_last{};
    mutable u32 sig_now_n = 0;
    u32 sig_last_n = 0, sig_last_total = 0, sig_logs = 0;
    void LogDrawChanges(u32 total);
    u32 motion_frames = 0, motion_lines = 0; ///< frames with object motion (logged now and then)
    const char* dump_dir = nullptr;
    u32 jittered_frames = 0; ///< DLSS runs on a shifted frame so far
    u32 dumps_left = 0;
    int dump_next = 0;       ///< the number of the next dumped frame
    int dump_display = -1;   ///< the dumped frame waiting for its display pass, or -1
    // Draws into the scene depth: shifted, not shifted (both between the frame start and DLSS),
    // and after DLSS before the next frame start (diagnostics, logged now and then).
    mutable u32 shifted_draws = 0, plain_draws = 0, late_draws = 0;
    // Before DLSS: geometry draws into another depth image of the scene's size (shifted too), and
    // geometry draws without depth into a color image of that size (not shifted: diagnostics).
    mutable u32 side_draws = 0, flat_draws = 0;
    mutable u32 side_logs = 0, flat_logs = 0;
    mutable u64 side_vs[8] = {}, flat_vs[8] = {};
    u32 stat_lines = 0;
    u32 requested_dumps = 0; ///< F12 dumps so far (RequestDump)
    // Why the camera goes missing (diagnostics). Vertex constants seen since the last run, and how
    // far they got through OnConstants' checks; runs since the frame start.
    u32 const_calls = 0, const_depth = 0, const_size = 0, const_persp = 0, const_world = 0;
    u32 runs_this_frame = 0;
    u32 gap_logs = 0;
    u32 const_copied = 0, const_direct = 0, const_gpu = 0; ///< scene-size constants by route
    int const_dump = 0;   ///< frames whose scene constants are printed (diagnostics)
    u32 const_dumped = 0; ///< buffers printed this frame
    u32 const_dump_sets = 0;
    bool odd_seen = false;        ///< the first scene constants this frame without 1/width, 1/height
    double odd_x = 0, odd_y = 0;  ///< what they held there, times the width and height
    // Since the last stats line: times the camera was lost after a steady stretch, frames without
    // a camera, frames DLSS was paused, frames it ran without the shift, second runs in one frame.
    u32 stat_losses = 0, stat_nocam = 0, stat_paused = 0, stat_unshifted = 0, stat_double = 0;
    u32 stat_loose = 0, loose_logs = 0; ///< frames whose camera came without 1/width, 1/height
    u32 stat_cuts = 0, cut_logs = 0;    ///< camera cuts (a new shot): DLSS history restarted
};

} // namespace Vulkan::Dlss
