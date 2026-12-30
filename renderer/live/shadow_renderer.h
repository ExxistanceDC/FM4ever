// ShadowRenderer: the native executor inside the running game (plan P6, Shadow mode). An
// IGpuObserver that renders every draw and resolve Xenos executes with the D3D12 executor - from
// the live register file, the shaders and guest memory (versioned by its own MemoryTracker) - and
// every N frames compares the frontbuffer it resolved with the one Xenos resolved. Xenos still
// presents; nothing is written to guest memory.
//
// By default draws read what Xenos resolved into guest memory (each pass validated from Xenos's
// inputs, like `fpk render`); with `chain` they read the executor's own resolves.
//
// Authoritative (with presentation): Xenos renders nothing - the observer claims every draw
// (RendersDraws) - and the executor's resolve output goes into guest memory as the SDK's
// readback_resolve would put Xenos's: delayed ("fast") by a frame for destinations resolved
// again within 8 frames, per pass, else synchronously. Nothing is compared with Xenos then.
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// The SDK's device and queue the renderer shares (native D3D12 objects, passed through to the
// D3D12 backend).
struct ID3D12Device;
struct ID3D12CommandQueue;

#include <rex/system/interfaces/gpu_observer.h>

#include "exec/executor.h"
#include "vulkan/create_device.h"
#include "gfx/gpu_profiler.h"
#include "exec/hud.h"
#include "exec/scale.h"
#include "exec/upscale.h"
#include "ir/frame_packet.h"
#include "ir/frame_sequence.h"
#include "live/command_core.h"
#include "live/split_recording.h"

namespace rex::memory {
class Memory;
}

namespace renderer::capture {
class MemoryTracker;
}
namespace renderer::d3d12 {
class Device;
}  // namespace renderer::d3d12
namespace renderer::exec {
class Executor;
class PipelineCache;
}  // namespace renderer::exec

namespace renderer::live {

class ShadowRenderer : public rex::system::IGpuObserver {
 public:
  // What one frame cost, from swap to swap (Options::on_frame_stats).
  struct FrameStats {
    uint64_t frame = 0;
    double wall_ms = 0;    // since the last swap
    double cpu_ms = 0;     // the command processor thread's own CPU time in it
    double record_ms = 0;  // recording the frame's draws
    double submit_ms = 0;  // ending the frame: submit, present hand-off
    // GPU time of the renderer's submissions that completed in it (timestamps at their start and
    // end; the game frame and the upscaler, which are drawn in these submissions). A submission
    // completes a frame or so after it is made.
    double gpu_ms = 0;
    double draws = 0;
    // In the same frame: the wait at the swap for the GPU (Options::frames_ahead); pipelines built
    // on the draw thread and draws that waited for a precompile; the executor's CPU read-backs that
    // waited for the GPU; the guest's first touches of delayed write-backs and their wait (any
    // thread); new textures and their creation time.
    double gpu_wait_ms = 0;
    double pipelines_built = 0, pipeline_waits = 0;
    double readback_waits = 0;
    double touch_waits = 0, touch_wait_ms = 0;
    double textures_new = 0, texture_create_ms = 0;
  };

  struct Options {
    rex::memory::Memory* memory = nullptr;
    bool chain = false;
    uint32_t compare_every_frames = 60;  // 0 = never
    uint32_t report_every_frames = 600;  // 0 = never
    // Hitch report: a frame slower than this (ms) while the game runs at 60 fps is logged with what
    // it did against the frames before it (0 = never).
    double hitch_ms = 0;
    // The per-frame pass CSV's file when FM4_DEBUG_GPU_PASS_CSV names none (a logging test build's;
    // development builds only).
    std::string pass_csv;
    // A logging test build's command thread split in two (development builds only, the
    // environment's FM4_DEBUG_SPLIT_* override): 0 off, 1 on (the recording thread on the command
    // thread's SMT sibling on Linux), 2 on with the recording thread alone on a core; and the
    // FM4_DEBUG_SPLIT_CSV file when the environment names none.
    uint32_t split_recording = 0;
    std::string split_csv;
    uint64_t image_frame = 0;           // write the renderer's / Xenos's frontbuffer of this frame (0 = none)
    uint32_t image_every_frames = 0;     // and of every Nth frame (0 = none)
    uint64_t image_every_first = 0;      // from this frame on
    double image_below_psnr = 0;         // also write the first few frames below this PSNR (0 = off)
    std::filesystem::path image_directory;
    bool debug_layer = false;
    // Native presentation: render on this device and queue (the SDK's, both required) and supply
    // each frame to the backend's presenter instead of Xenos's (GetSwapSource).
    ID3D12Device* shared_device = nullptr;
    ID3D12CommandQueue* shared_queue = nullptr;
    // Or the SDK's Vulkan device and queue (ulkan_shared.device set; vulkan\create_device.h):
    // the renderer on its Vulkan backend, in a build that has it (FM4_RENDERER_HAS_VULKAN).
    vulkan::SharedDevice vulkan_shared;
    bool present = false;
    bool debug_swap_red_blue = false;  // presented frames with red and blue exchanged (a check)
    // Compare every resolve's output with Xenos's (needs readback_resolve = full; each check
    // waits for the GPU) and log the ones that differ.
    bool check_resolves = false;
    // Answer the guest's occlusion queries (PM4_EVENT_WRITE_ZPD) with the samples the renderer's draws
    // passed, written into guest memory after the frame's flush; the backends answer a fixed
    // count (the SDK's ROV path cannot count depth-tested samples).
    bool answer_occlusion_queries = false;
    // With present: render alone (Xenos skips every draw) and write resolves into guest memory:
    // none, delayed ("fast" / "some") or synchronous ("full"), as the readback_resolve cvar says.
    bool authoritative = false;
    enum class Readback { kNone, kDelayed, kFull } readback = Readback::kDelayed;
    // Delayed write-backs kept in video memory: a destination resolved the same way
    // every frame gets its previous copy in guest memory only when something reads it - the
    // executor's own uploads take it on the GPU, the guest's first touch copies it in. false: every
    // copy goes to the CPU's memory and into guest memory at once (as before; A/B).
    bool video_writeback = true;
    // Write-backs whose copy the GPU has not made yet do not hold up the command processor:
    // the executor's uploads leave an exact write-back's range as the shared memory holds
    // it, and a delayed write-back whose previous copy is not made yet lands when made or
    // first read. false: both waited for the GPU (~10 ms at 4K each time; A/B).
    bool writeback_no_stall = true;
    // Enhancements (0 = the baseline). Anisotropic filtering of
    // mipmapped surfaces: at least 2, 4, 8 or 16.
    uint32_t anisotropy = 0;
    // Whether the frame about to be drawn has the game's motion blurs (Executor::set_game_motion_blur),
    // asked before every frame's first draw. Unset: always, the baseline.
    std::function<bool()> motion_blur_here;
    // The game's vignette (Executor::set_vignette; true = the baseline). false removes it
    // where vignette_here says, asked before every frame's first draw (unset: everywhere).
    bool vignette = true;
    std::function<bool()> vignette_here;
    // Resolution scale (1 = the baseline).
    exec::ResolutionScale resolution_scale;
    // Pipeline precompile (exec\pipeline_cache.h): the pipeline store's folder (empty: none -
    // pipelines are built when first drawn) and its worker threads (-1 automatic, 0 none).
    std::filesystem::path pipeline_store;
    int32_t pipeline_threads = -1;
    // The key list shipped with the program (empty: none), and the shaders the game
    // created since the last call (appended; at every swap, while a list is loaded).
    std::filesystem::path pipeline_key_list;
    std::function<void(std::vector<exec::ShaderLoad>&)> take_shader_loads;
    // The precompile workers' order (PipelineCache::Options::cover_first).
    bool pipeline_cover_first = true;
    // What the settings in effect draw, asked before the first precompile and at every swap: the
    // scene's sample counts (bit n: 1 << n samples) and whether temporal upscaling draws motion
    // vector variants. Listed keys outside them are precompiled after the others (PipelineCache::
    // SetLikely). Unset: every listed key counts.
    std::function<std::pair<uint32_t, bool>()> likely_pipelines;
    // The executor's Direct3D 12 calls are logged and replayed into the command list by a worker
    // thread (d3d12\command_list.h), off the command processor thread.
    bool deferred_recording = true;
    // The real-wheel blur: a spinning rim's spokes are drawn
    // as turned copies and averaged (Executor::set_real_wheels); needs the game to keep the 3D rim at
    // speed (fm4_real_wheels, game\wheel_blur.cpp).
    bool real_wheels = false;
    // Where REAL WHEELS applies, asked at every frame (races and replays, not the menus'
    // cars); unset: everywhere.
    std::function<bool()> real_wheels_here;




    // Temporal upscaling of the scene (exec\upscale.h): 0 off, 1 FSR -
    // at this version (an fsr_versions() name, e.g. "3.1.5"; empty or
    // one not offered: the newest), 2 DLSS (FSR where the GPU lacks it).
    uint32_t upscaler = 0;
    std::string fsr_version;
    // Where the player's nvngx_dlss.dll is looked for (exec::SetDlssLocation), and the
    // folder NGX writes its own logs into. Empty: the data root's dlss\, the exe folder's logs\.
    // dlss_exe_fallback: a copy beside the exe is used when the folder has none.
    std::filesystem::path dlss_folder, ngx_logs;
    bool dlss_exe_fallback = true;
    // Whether DLSS can run on this GPU, and its runtime's version (PC GRAPHICS > UPSCALING offers it
    // only when it can): told once known - in Initialize while `upscaler` is DLSS or the GPU is not
    // an NVIDIA one, else from the probe's own thread a few seconds later (NGX's start
    // kept off the game's start).
    std::function<void(const exec::DlssInfo&)> dlss_info;
    // FSR's own sharpening (RCAS), 0-1; 0 = off.
    float fsr_sharpness = 0;
    // FSR upscaling: the scene drawn at this many host pixels per guest pixel, below the resolution
    // scale, and FSR scaling it up to the scale (0 or not below the scale: native anti-aliasing).
    exec::Ratio upscale_raster_x = exec::Ratio(0), upscale_raster_y = exec::Ratio(0);
    // Whether the game's camera cut to the frame being swapped (frame
    // sequences' records, will reset its history there); asked at each swap.
    std::function<bool()> frame_cut;
    // The game's present interval in vblanks (2: it runs at 30 by design); asked at each swap.
    // None: 1.
    std::function<uint32_t()> game_present_interval;
    // The present interval the game itself asked for: 2 in replays, photo mode and the
    // menus' scenes even when FRAME RATE draws them every vblank; what tells a race from
    // the rest (frame_is_race_). Asked at each swap. None: game_present_interval.
    std::function<uint32_t()> game_requested_interval;
    // The game time the frame being swapped advanced from the one shown before, in the game's
    // vblank steps (2 at a steady 30; 3 or 4 when the game's render thread dropped frames to keep
    // up); asked at each swap, for frame sequences. 0 or none: unknown.
    std::function<uint32_t()> game_frame_steps;
    // Authoritative: called after each resolve's bytes went into guest memory (command processor
    // thread) - address, length, this frame, and whether they were the previous copy (delayed).
    std::function<void(uint32_t address, uint32_t length, uint64_t frame, bool delayed)>
        on_writeback;
    // Called at every swap with the frame just finished (command processor thread).
    std::function<void(uint64_t frame)> on_swap;
    // Frame pacing: the period the game is paced to now, in ms (0: none - unlimited).
    // A frame is handed to the presenter no sooner than that after the last one (less a small
    // slack): an early frame - the loop catching up after a late one - waits instead of being shown
    // short. Asked at every swap. None: no pacing.
    std::function<double()> swap_period_ms;
    // The frames of work the GPU may have queued at a swap (0: no limit).
    uint32_t frames_ahead = 2;
    // Render targets unused for this many seconds give their memory back (0: all kept), and
    // whether the texture loads' scratch space may grow (switches to compare).
    uint32_t render_target_idle_seconds = 15;
    bool load_scratch_growth = true;
    // When set, called at every swap with what the frame that ended cost (the hitch report's
    // counters; command processor thread; the benchmark's recorder).
    std::function<void(const FrameStats&)> on_frame_stats;
    // Presenting: how much wider than the guest's 16:9 the frame being swapped is to be shown
    // (anamorphic ultrawide: the guest rendered its 3D views squeezed by this factor); 1 = as is.
    // Asked once per frame: at its first HUD draw (Executor::set_hud_squeeze_source), else at the
    // swap. on_frame_presented follows every swap (command processor thread).
    std::function<float()> display_aspect_factor;
    std::function<void()> on_frame_presented;
    // How visible the sides of such a wide frame are (outside its centred 16:9 part), 0-1: they
    // are faded to black around loading screens (Executor::FadeSwapSides). Asked at the swap.
    std::function<float()> side_visibility;
    // The game's HUD vertex shaders, drawn squeezed and anchored in a wide frame
    // (Executor::set_hud_shaders), and how much wider than 16:9 the HUD area may be (asked once a
    // frame, with display_aspect_factor; 1 = the centred 16:9 strip).
    std::vector<exec::HudShader> hud_shaders;
    std::function<float()> hud_area;
    // Whether the frame has a menu's 3D scene (Executor::set_menu_scene_source), and at every swap
    // whether its 2D layer brought a full-screen picture (the screen then stays 16:9).
    std::function<bool()> menu_scene;
    std::function<void(bool)> on_menu_picture;
    // At every swap: whether the frame was laid out as the race loading screen
    // (Executor::loading_layout_in_frame).
    std::function<void(bool)> on_loading_layout;
    // Whether that menu scene is PAINT CAR's (Executor::set_paint_scene_source).
    std::function<bool()> paint_scene;
    // The scene held while the game changes a menu's room (exec\scene_hold.h;
    // Executor::set_scene_hold_source): asked once per frame at its first tone-map draw; the report
    // told the frame's state and every measurement (command processor thread). Unset: off.
    std::function<exec::SceneHoldRequest()> scene_hold;
    std::function<void(const exec::SceneHoldReport&)> on_scene_hold;
    // Wider versions of full-screen pictures (Executor::set_wide_art); each executor gets a copy.
    std::vector<exec::WideArtImage> wide_art;
    // How much wider than 16:9 the title screen is shown, once its car panels have wide art
    // (Executor::set_title_squeeze_source). Unset or 1 = 16:9, as before.
    std::function<float()> title_aspect_factor;
    // Presenting: text over the presented image's top-right corner (the performance overlay),
    // asked at every swap - its lines (Executor::DrawOverlayText), false for none. Drawn into the
    // copy handed to the presenter, after the side fade: never into the frame, guest memory,
    // captures or the shadow-<N>-ours images. "{RENDER}" in a line becomes the resolution the
    // scene is drawn at and the upscaler in use.
    std::function<bool(std::vector<std::string>* lines)> overlay_text;
    // The in-game guide's blurred backdrop (Executor::BlurBackdrop), asked at the swap: how far it is
    // faded in (0 none: nothing runs), the blur's reach as a share of the frame's height and the darkening.
    // `on_backdrop` is told at each swap the strength the frame was blurred with (0 when it was not).
    struct Backdrop {
      float strength = 0.0f, radius = 0.0f, dim = 0.0f;
    };
    std::function<Backdrop()> backdrop;
    std::function<void(float strength)> on_backdrop;
    // The window's shape the presenter fits frames into (width / height), asked with overlay_text:
    // a frame with the text that would be shown with bars (a 16:9 scene on an ultrawide display)
    // is presented at the window's shape, black around it, so the text keeps to the window's corner
    // in every scene. Unset or 0: the frame's own shape.
    std::function<float()> output_aspect;
    // Presenting: HDR output (exec\hdr.h), asked at every swap for the next frame -
    // whether its images are made for an HDR10 display, with which paper white and peak. None, or
    // `enabled` false: SDR, the Xbox 360's image. The frame's image is then the HDR picture
    // (Executor::ComposeHdr, under the side fade and the overlay) as an HDR10 signal
    // (GpuSwapSource::hdr10); present-<N>.bmp and screenshots show it mapped back to SDR, and
    // present-<N>-hdr.ppm holds its 10-bit PQ codes.
    std::function<exec::HdrOutput()> hdr_output;
    // Presenting: frame generation (exec\framegen.h), asked at every swap for the next
    // frame - whether race frames carry its inputs (the HUD-less copy, GpuSwapSource::hudless_resource,
    // and the scene's depth, motion vectors and camera, given to on_frame_generation_inputs with the
    // frame's identity). None or false: nothing of it is made.
    std::function<bool()> frame_generation;
    std::function<void(const exec::FrameGenInputs& inputs, uint64_t frame_id)>
        on_frame_generation_inputs;
    // Whether the frame being swapped is one frame generation may run on (asked at every swap; the
    // app's rule: races and replays, not photo mode or the menus). None: the frames the game
    // presents every vblank. A menu's 3D scene never is.
    std::function<bool()> frame_generation_here;
    // Whether generated frames are being shown now: the overlay's upscaler then reads "DLSS FG".
    std::function<bool()> frame_generation_shown;
    // The identity of the frame being swapped (GpuSwapSource::frame_id: the app's frame generation
    // and latency markers match the presenter's presents to it), asked at every swap; none: 0.
    std::function<uint64_t()> frame_id;
    // Presenting, debugging: the image the presenter shows of frame `present_image_frame`, and of
    // every `present_image_every`th frame (0 = none) from `present_image_first` on, widened to the
    // shape it is shown at, as present-<N>.bmp in image_directory. `capture_presented` reads the
    // presenter's current image (8-bit R, G, B rows: after the side fade, the overlay and the
    // game's gamma ramp); it is asked at the next swap, when the presenter has the frame.
    uint64_t present_image_frame = 0;
    uint32_t present_image_every = 0;
    uint64_t present_image_first = 0;
    std::function<bool(uint32_t* width, uint32_t* height, std::vector<uint8_t>* rgb)>
        capture_presented;
    // Presenting: receives the frame after a RequestScreenshot as the presenter shows it - read
    // with capture_presented, widened like present_image_* - but without the overlay, which that
    // one frame leaves out (command processor thread, at the swap after it).
    std::function<void(uint32_t width, uint32_t height, std::vector<uint8_t> rgb)> screenshot;
    // The D3D12 device was removed (a driver reset, a GPU fault or hang): called once, on the
    // thread that noticed, with Device::RemovalReport. With a shared device the SDK's backend is
    // gone too, and it ends the process silently right after (measured), so this is the last
    // chance to tell the player.
    std::function<void(const std::string& report)> on_device_removed;
    // Test aids (0 = off): at this frame's swap, stop as on a lost device (Xenos renders and
    // presents again), or remove the D3D12 device (ID3D12Device5::RemoveDevice, as a driver reset).
    uint64_t debug_fail_frame = 0;
    uint64_t debug_remove_device_frame = 0;
    // Frame sequence recording (ir\frame_sequence.h; command processor thread):
    // at every swap, what the renderer asked the game and drew the frame with, once decided (the
    // frontbuffer and occlusion fields are the recorder's). `sequence_image`: whether a frame's
    // presented image (before the presenter's gamma ramp) is written as live-<frame>-1.bmp into
    // `sequence_image_directory` (at the next swap). Unset: nothing is asked or written.
    std::function<void(const ir::SequenceFrame&)> on_sequence_frame;
    std::function<bool(uint64_t frame)> sequence_image;
    std::filesystem::path sequence_image_directory;
  };

  explicit ShadowRenderer(Options options);
  ~ShadowRenderer() override;
  bool Initialize();
  // After Initialize: a key list is loaded, so Options::take_shader_loads is called.
  bool WantsShaderLoads() const;

  void OnIndirectBufferBegin(uint32_t guest_physical_address, uint32_t dwords,
                             uint32_t depth) override;
  void OnIndirectBufferEnd(uint32_t depth) override;
  void OnDraw(const rex::system::GpuDrawInfo& info) override;
  void OnSwap(const rex::system::GpuSwapInfo& swap) override;
  void OnVizQuery(uint32_t id, bool end) override;
  bool OnOcclusionQuery(uint32_t sample_counts_address, bool end) override;
  bool GetSwapSource(rex::system::GpuSwapSource& source) override;
  // Authoritative: claims the draw, and writes the resolve it just rendered into guest memory.
  bool RendersDraws() override;
  // The command processor is about to sleep: the work recorded so far goes to the
  // GPU (Executor::SubmitBeforeWait), which then works while the command processor waits.
  void OnCommandProcessorWait(WaitReason reason) override;
  // The split command thread (FM4_DEBUG_SPLIT_RECORDING) keeps its register copy from the lines the
  // SDK names as written (GpuDrawInfo::written_register_lines).
  bool WantsWrittenRegisterLines() override { return recording_ != nullptr; }
  // Writes the next frame's frontbuffers (the renderer's, and Xenos's unless authoritative) as BMPs;
  // command processor thread.
  void RequestImage() { requested_image_frame_ = frame_ + 1; }
  // Whether the presenter shows this renderer's frames (else Xenos's); and a screenshot of the
  // next frame prepared for it (Options::screenshot), from any thread.
  bool Presenting() const { return options_.present && !failed_; }
  void RequestScreenshot() { screenshot_requested_.store(true, std::memory_order_relaxed); }
  // Every write-back exact for a while, as readback = kFull, whatever Options::readback says: the
  // game's BigShot reads the same destination after a run of identical resolves, where a delayed
  // write-back would hand it the copy before. From any thread; from the next resolve.
  void RequestExactWritebacks(bool on) { exact_writebacks_.store(on, std::memory_order_relaxed); }
  // What the backend keeps on disk and added since written now (gfx::Device::SavePipelineCaches;
  // the window's close, before the process's quick exit skips every destructor). From any thread.
  void SavePipelineCaches() {
    if (gfx::Device* device = device_.get()) device->SavePipelineCaches(true);
  }
  // The precompile's keys the settings draw that are not built yet (exec::PipelineCache::
  // LikelyPending) as of the last swap, and that swap's count since the start (a race's
  // hand-over waits on its loading screen until none are left). {0, 0} before the first swap. From
  // any thread.
  struct PendingPipelines {
    uint32_t keys = 0;
    uint32_t swap = 0;
  };
  PendingPipelines PipelinesPending() const {
    const uint64_t packed = pending_pipelines_.load(std::memory_order_acquire);
    return {uint32_t(packed), uint32_t(packed >> 32)};
  }
  // While on, the precompile workers run at normal priority (the hand-over's hold), from the next
  // swap. From any thread.
  void RequestPipelineHold(bool on) { pipeline_hold_.store(on, std::memory_order_relaxed); }
  // Enhancement changes (the in-game PC SETTINGS menu), from any thread; applied at the start of
  // the next swap. A new resolution scale replaces the executor (its EDRAM, textures and
  // pipelines are rebuilt: a hitch, and a frame drawn from what guest memory holds).
  void RequestAnisotropy(uint32_t max) { requested_anisotropy_.store(max); }
  void RequestVignette(bool on) { requested_vignette_.store(on ? 1 : 0); }
  // (Rational, exec::PackScale; the executor runs whole scales only earlier)
  void RequestResolutionScale(exec::Ratio x, exec::Ratio y) { requested_scale_.store(exec::PackScale(x, y)); }
  // Whether the last frame drawn was a race (see frame_is_race_); GPU thread.
  bool FrameIsRace() const { return frame_is_race_; }
  void RequestRealWheels(bool on) { requested_real_wheels_.store(on ? 1 : 0); }
  // 0 off, 1 FSR, 2 DLSS (it engages on a single-sample scene, from the next race).
  void RequestUpscaler(uint32_t mode) { requested_upscaler_.store(mode); }
  // Options::fsr_version; a new one replaces FSR's contexts at the next frame.
  void RequestFsrVersion(std::string name) {
    std::lock_guard lock(requested_mutex_);
    requested_fsr_version_ = std::move(name);
  }
  // Options::fsr_sharpness, from the next frame (FSR's contexts stay).
  void RequestFsrSharpness(float sharpness) {
    std::lock_guard lock(requested_mutex_);
    requested_fsr_sharpness_ = sharpness;
  }
  // The FSR versions this GPU can run, newest first (from Initialize; empty without FSR's DLLs).
  const std::vector<exec::FsrVersion>& fsr_versions() const { return fsr_versions_; }
  // Options::upscale_raster_x / _y, from the next frame.
  void RequestUpscaleRaster(exec::Ratio x, exec::Ratio y) {
    requested_upscale_raster_.store(exec::PackScale(x, y));
  }

 private:
  class GuestMemory;
  // Creates the executor for options_ (Initialize, and a new resolution scale).
  bool CreateExecutor();
  // The changes Request* asked for (command processor thread, between frames).
  void ApplyRequestedSettings();
  std::atomic<uint32_t> requested_anisotropy_{kNoRequest};
  std::atomic<uint32_t> requested_vignette_{kNoRequest};
  bool motion_blur_here_ = true;  // the last frame's motion_blur_here (its changes logged)
  bool vignette_off_here_ = false;  // the vignette removed in the last frame (its changes logged)
  std::atomic<uint64_t> requested_scale_{kNoRequest64};
  std::atomic<uint32_t> requested_real_wheels_{kNoRequest};
  bool real_wheels_here_ = true;  // Options::real_wheels_here at the last frame (its changes logged)
  std::atomic<uint32_t> requested_upscaler_{kNoRequest};
  std::atomic<uint64_t> requested_upscale_raster_{kNoRequest64};
  static constexpr uint32_t kNoRequest = ~0u;
  static constexpr uint64_t kNoRequest64 = ~0ull;  // the packed scales (exec::PackScale)
  std::mutex requested_mutex_;
  std::optional<std::string> requested_fsr_version_;  // under requested_mutex_
  std::optional<float> requested_fsr_sharpness_;      // under requested_mutex_
  std::vector<exec::FsrVersion> fsr_versions_;
  // The DLSS probe on its own thread (Options::dlss_info); joined before the device goes.
  std::thread dlss_probe_;
  // Options::fsr_version's id in fsr_versions_ (the newest's for none; 0 when there are none).
  uint64_t FsrVersionId() const;
  // The executor's scene raster and its pipelines from Options::upscale_raster_x / _y.
  void ApplyUpscaleRaster();
  // Whether the executor is made with the EDRAM model's rational-raster shaders at a whole scale
  // (Options::resolution_scale.rational_rasters allows them): while an upscaler is on, so BASE
  // RESOLUTION's steps never make it again; made again when this changes.
  // executor_rational_: as it was made.
  bool NeedsRationalRasters() const;
  bool executor_rational_ = false;
  bool TracingViz() const;
  // The sample counters the executor measured, into guest memory.
  void WriteSampleCounts();
  bool ImageEveryFrame() const {
    return options_.image_every_frames && frame_ >= options_.image_every_first &&
           frame_ % options_.image_every_frames == 0;
  }
  void Compare(const rex::system::GpuSwapInfo& swap);
  void Report();
  // check_resolves: the last resolve's output against what Xenos wrote (it has executed it by the
  // next draw or swap).
  void CheckPendingResolve();
  struct PendingResolveCheck {
    uint32_t address = 0, length = 0;
    size_t draw = 0;
    uint32_t copy_dest_info = 0, copy_control = 0, source_info = 0;
  };
  bool resolve_check_pending_ = false;
  PendingResolveCheck resolve_check_;
  uint32_t resolve_checks_logged_ = 0;
  std::unordered_map<uint32_t, uint32_t> resolve_check_logged_at_;  // by destination address

  Options options_;
  std::unique_ptr<gfx::Device> device_;
  d3d12::Device* d3d12_ = nullptr;  // device_, when it is Direct3D 12's
  // Pipelines per resolution scale, kept across executors (destroyed after the executor).
  std::unique_ptr<exec::PipelineCache> pipeline_cache_;
  std::vector<exec::ShaderLoad> shader_loads_;  // Options::take_shader_loads' at each swap
  std::unique_ptr<exec::Executor> executor_;
  std::unique_ptr<capture::MemoryTracker> tracker_;
  std::unique_ptr<GuestMemory> guest_memory_;
  std::vector<ir::MemoryRef> refs_;
  // Guest memory this frame's resolves wrote: a frontbuffer outside it was not rendered here
  // (a CPU-filled loading screen, say) and is not compared.
  std::vector<std::pair<uint32_t, uint32_t>> resolved_;
  uint32_t low_images_ = 0;
  uint64_t requested_image_frame_ = 0;
  uint64_t viz_trace_frame_ = 0;  // 0 until the first viz or occlusion query
  uint32_t sample_counts_logged_ = 0;
  bool failed_ = false;
  void DeviceLost();
  bool authoritative() const { return options_.present && options_.authoritative && !failed_; }
  // Authoritative: the resolve OnDraw rendered, to write back in RendersDraws; destinations by
  // their key (address, length, pass in the frame) with the frame each was last resolved in and
  // how (its signature), and this frame's passes per destination.
  bool writeback_pending_ = false;
  bool draw_reached_executor_ = false;  // the last OnDraw went to the executor (RepeatDraw)
  uint64_t writeback_signature_ = 0;  // of the pending resolve
  float frame_wide_ = 1.0f;           // the swapped frame's display_aspect_factor
  float frame_side_visibility_ = 1.0f;  // its side fade (Options::side_visibility)
  uint64_t last_draw_shaders_ = 0;    // shader pair of the last draw before it
  struct LastResolve {
    uint64_t frame = 0;
    uint64_t signature = 0;
  };
  std::unordered_map<uint64_t, LastResolve> writeback_last_frame_;
  // Keys not resolved for 600 frames, their readback buffers freed a few a frame.
  std::deque<uint64_t> stale_readbacks_;
  static constexpr size_t kStaleReadbacksPerFrame = 4;
  std::unordered_map<uint64_t, uint32_t> writeback_passes_;
  // Since the last report: destinations (address, length) written back exactly, and why - first
  // resolve of that pass, a gap since the last one, or resolved another way.
  struct ExactReadbacks {
    uint32_t first = 0, gap = 0, changed = 0;
    uint64_t last_gap = 0;
  };
  std::unordered_map<uint64_t, ExactReadbacks> exact_readbacks_;
  // present_image_*: the frame whose presented image is written at the next swap (0 = none), and
  // how much wider it is shown; the overlay's lines this frame.
  void WritePresentedImage();
  // FM4_DEBUG_PRESENT_SEQUENCE (test aid): the last swap's image, cropped, as
  // present-seq-<frame>-1.bmp.
  void WriteSequenceImages();
  // The last swap's image, cropped to (x, y, width, height) of the texture (0 width or height: to
  // its edge), as <directory>\<prefix><frame>-1.bmp (exec::SwapImageRgb8).
  void WriteSwapImages(const std::filesystem::path& directory, const char* prefix, uint32_t x,
                       uint32_t y, uint32_t width, uint32_t height);
  uint64_t present_image_pending_ = 0;
  float present_image_stretch_ = 1.0f;
  std::vector<std::string> overlay_lines_;
  // The presenter's image, widened `stretch` times (linear between columns): 8-bit R, G, B rows.
  // An HDR10 frame is read from hdr_image_ and mapped back to SDR; `pq`, if given, gets its 10-bit
  // PQ codes (R, G, B rows, widened alike; empty for an SDR frame).
  bool ReadPresented(float stretch, uint32_t* width, uint32_t* height, std::vector<uint8_t>* rgb,
                     std::vector<uint16_t>* pq = nullptr);
  // HDR output: what the executor draws the current frame with (Options::hdr_output), the gamma
  // ramp the HDR picture reproduces (the guest's last, as GpuSwapInfo gives it: PWL then table),
  // and the last swap's HDR10 image (null for SDR), read at the next swap.
  exec::HdrOutput hdr_;
  bool framegen_ = false;  // Options::frame_generation, as the executor has it
  std::vector<uint32_t> gamma_ramp_;
  bool gamma_ramp_pwl_ = true;
  exec::HdrLinearTable hdr_linear_ = exec::HdrLinearTableFromPwl(nullptr);
  void UpdateGammaRamp(const rex::system::GpuSwapInfo& swap, bool pwl);
  gfx::Resource* hdr_image_ = nullptr;
  float hdr_image_paper_white_ = 200.0f, hdr_image_peak_ = 1000.0f;
  uint32_t hdr_failures_logged_ = 0;
  // Screenshots: requested; the frame prepared without the overlay, handed over at the next swap.
  void WriteScreenshot();
  std::atomic<bool> screenshot_requested_{false};
  bool screenshot_pending_ = false;
  float screenshot_stretch_ = 1.0f;
  // The frame prepared at the last swap for GetSwapSource (valid until the next swap).
  bool swap_ready_ = false;
  uint32_t presented_width_ = 0, presented_height_ = 0;  // of the texture last presented (logged)
  rex::system::GpuSwapSource swap_source_;
  gfx::Resource* swap_resource_ = nullptr;  // swap_source_'s texture
  // swap_source_'s texture, view format and mapping, as the API's presenter takes them.
  void SetSwapResource(const exec::Textures::BoundTextureInfo& texture);
  // The one per-frame frame kind: a race is a frame the game asked to present every vblank that is
  // not a menu's 3D scene.
  bool frame_is_race_ = true;
  // Whether frame generation may run on the frame (Options::frame_generation_here).
  bool framegen_frame_ = true;
  // The game steps the last swapped frame advanced (Options::game_frame_steps; 0 unknown), for
  // frame sequences.
  uint32_t frame_steps_ = 0;
  // GetSwapSource: the last swap and the game's frame time, smoothed (the upscaler's frame time).
  std::chrono::steady_clock::time_point last_swap_time_{};
  // Frame pacing (Options::swap_period_ms): when the last frame went to the presenter, and the
  // waits so far (for the report).
  std::chrono::steady_clock::time_point last_handed_{};
  // The fence of each recent swap's submission (Options::frames_ahead).
  static constexpr uint32_t kSwapFences = 8;
  std::array<uint64_t, kSwapFences> swap_fences_{};
  void PaceSwap();
  void* pace_timer_ = nullptr;  // a high-resolution waitable timer (HANDLE)
  // FM4_DEBUG_DRAW_DIGEST=<file> (test aid): per frame, a 64-bit digest of each draw's values
  // the game's code computed - its shaders, primitive, index count and the float constants its shaders read - for
  // comparing the guest's behaviour between two builds of its code. Fetch constants
  // and other addresses are left out: where the game's allocators put things differs from run to run.
  std::FILE* draw_digest_ = nullptr;
  std::vector<uint64_t> draw_digests_;
  // FM4_DEBUG_CAMERA_CSV (test aid): the file, and the swapped frame's main camera.
  std::FILE* camera_csv_ = nullptr;
  std::FILE* camera_views_ = nullptr;
  std::string camera_views_text_;
  bool camera_valid_ = false;
  double camera_eye_[3] = {}, camera_forward_[3] = {};
  std::chrono::steady_clock::time_point camera_swap_{};
  double swap_interval_ms_ = 1000.0 / 60.0;
  // The indirect buffers being executed (innermost last): a draw's object identity.
  std::vector<uint32_t> buffers_;
  // Resolve write-backs made once the GPU has made the copy, by the destination range they write
  // (RendersDraws). Exact ones: every write-back that would wait for the
  // GPU - its range is read-watched (Memory::WatchPhysicalMemoryReads) until it lands, at the next
  // resolve or swap after the GPU made it, or at the first touch of the range by the guest or by
  // host code (the SDK's read-watch callback, any thread: the copy is waited for there). Unguarded
  // ones (a test aid, FM4_DEBUG_LATE_CHANGED=1): destinations resolved by a changed pass.
  // late_writebacks_ is guarded by the global critical region (the callback's lock); late_count_
  // mirrors its size for lock-free checks.
  // Video ones (readback.video): delayed write-backs whose copy stays in video memory.
  // They do not land when the GPU has made them: the executor's uploads of the range take the
  // copy on the GPU (PrepareUpload), and a touch copies it into the CPU's reach (`host`, filled
  // by snapshot_reader_ outside the lock) and lands it.
  struct LateWriteback {
    exec::Executor::LateReadback readback;
    uint64_t base_key;
    // Guest ranges [begin, end) a newer write-back has written since: left alone when this lands.
    std::vector<std::pair<uint32_t, uint32_t>> superseded;
    bool guarded = false;  // read-watched
    std::shared_ptr<std::vector<uint8_t>> host;  // a video copy's bytes, once read
    // The copy of the newest resolve there (an exact write-back): the shared memory holds the same
    // bytes where nothing newer took the range over (HeldParts). Not so for a previous
    // copy (a delayed write-back), whose resolve was followed by a newer one.
    bool in_shared = false;
    // A video copy no longer in its key's slot (LandReadbackSlot): its bytes are in
    // readback.buffer alone, and uploads take them from there.
    bool detached = false;
    uint64_t added_frame = 0;  // frame_ when added (FM4_DEBUG_SPLIT_STATS: the touches' age)
  };
  static constexpr size_t kMaxDetached = 32;  // detached copies pending at once (256 KB each here)
  uint64_t detached_peak_ = 0;  // the most detached copies pending at once in the session
  std::vector<LateWriteback> late_writebacks_;
  std::atomic<size_t> late_count_{0};
  // The oldest pending copy's fence (of those in readback buffers).
  std::atomic<uint64_t> late_min_fence_{UINT64_MAX};
  // Whether one of them in a readback buffer is unguarded (not read-watched): a guest read would
  // not wait for it, so when it lands is what the guest sees (RendersDraws reads the fence anew).
  std::atomic<bool> late_unguarded_{false};
  void LateChanged();  // global critical region held: late_count_ and late_min_fence_ anew
  bool first_touch_ = false;  // exact write-backs land at the first touch (set in Initialize)
  bool video_writeback_ = false;  // Options::video_writeback, with first_touch_
  std::atomic<bool> exact_writebacks_{false};  // RequestExactWritebacks
  // PipelinesPending (swap count << 32 | keys) and RequestPipelineHold, with what the last swap
  // applied of it.
  std::atomic<uint64_t> pending_pipelines_{0};
  uint32_t pending_swaps_ = 0;
  std::atomic<bool> pipeline_hold_{false};
  bool pipeline_hold_applied_ = false;
  std::unique_ptr<gfx::BufferReader> snapshot_reader_;
  // Keys (destination and pass) whose video copy something other than the executor's uploads
  // touched: their copies go to readback buffers from then on, so a CPU reader does not wait for
  // a copy every frame (global critical region; cpu_read_count_ mirrors the size). Each with when
  // it was read: a key not read for kCpuReadExpiry goes back to video copies (the front
  // end's read of a destination kept its later, unread uses in a race on readback copies, whose
  // previous copy was then waited for, ~10 ms, every few frames). A read after that marks it again.
  std::unordered_map<uint64_t, std::chrono::steady_clock::time_point> cpu_read_keys_;
  std::atomic<size_t> cpu_read_count_{0};
  std::atomic<uint64_t> cpu_read_generation_{0};  // changes with cpu_read_keys_
  static constexpr std::chrono::seconds kCpuReadExpiry{10};
  std::unordered_set<uint64_t> cpu_read_seen_;  // command processor thread's copy
  uint64_t cpu_read_seen_generation_ = 0;
  // Delayed write-backs of large destinations the CPU has not read make no copy
  // at all - the shared memory holds their bytes, which a read of the range (watched, as for the
  // video copies) takes from there (LateReadback::shared). The destinations (base keys) anything
  // other than the executor's uploads ever touched, for good (global critical region; the command
  // processor's copy in cpu_read_ever_seen_, refreshed with cpu_read_seen_), and the keys skipped
  // now. FM4_DEBUG_WRITEBACK_SKIP=0 (test aid) makes every copy as before.
  static constexpr uint32_t kSkipMinBytes = 256 * 1024, kSkipAfter = 120;
  std::unordered_map<uint64_t, uint32_t> delayed_runs_;  // delayed write-backs in a row, by key
  bool skip_writebacks_ = true;
  // A destination resolved in short bursts with gaps between them (the livery editor's
  // decal bake: ~10 frames at a time) never makes kSkipAfter delayed write-backs in a row, and every
  // burst starts with exact ones (a copy and a submission each). Such a key makes no copy either -
  // exact or delayed - once it has been written back kSkipAfterTotal times in all and nothing but the
  // executor's uploads ever touched its destination (touched_ever_: any touch, copy or not, for good).
  // FM4_DEBUG_WRITEBACK_SKIP_BURSTS=0 (test aid): stage 12's rule alone, as before.
  static constexpr uint32_t kSkipAfterTotal = 8;
  std::unordered_map<uint64_t, uint32_t> writeback_totals_;  // write-backs in all, by key
  bool skip_bursts_ = true;
  std::unordered_set<uint64_t> touched_ever_;       // base keys (global critical region)
  std::unordered_set<uint64_t> touched_ever_seen_;  // the command processor's copy (RefreshCpuReads)
  // Which command processor waits submit the recorded work first (bit 0: a
  // WAIT_REG_MEM that sleeps, bit 1: an empty ring). FM4_DEBUG_SUBMIT_AT_WAIT=<bits> (test aid);
  // 0 = never, as before.
  uint32_t submit_at_wait_ = 3;
  std::unordered_set<uint64_t> cpu_read_ever_;
  std::unordered_set<uint64_t> cpu_read_ever_seen_;
  std::unordered_set<uint64_t> skipped_keys_;
  void RefreshCpuReads();  // command processor thread: cpu_read_seen_ / cpu_read_ever_seen_ anew
  void ExpireCpuReads();  // command processor thread
  // MemorySource::PrepareUpload for guest memory: pending write-backs in readback buffers over
  // [begin, end) land; the parts video ones hold are listed.
  void HeldParts(uint32_t begin, uint32_t end, std::vector<exec::MemorySource::HeldPart>* held);
  // The write-backs whose copies the GPU has made (command processor thread).
  void WriteLateWritebacks();
  // Pending write-backs overlapping [begin, end) land now, their copies waited for (any thread;
  // why: 0 a touch, 1 the key's next copy reuses the buffer, 2 everything).
  // kUpload: only the ones in readback buffers (PrepareUpload takes video ones on the GPU).
  enum class LandReason { kTouch, kSlot, kAll, kUpload };
  void LandLateWritebacks(uint32_t begin, uint32_t end, LandReason why);
  static void ProvideGuestMemory(void* context, uint32_t physical_address, uint32_t length);
  // Before a copy into the key's next readback slot: a pending write-back holding it lands (all of
  // the key's: before its buffers are freed).
  void LandReadbackSlot(uint64_t key, bool all_slots = false);
  // A new pending write-back (its range watched first if guarded) - older ones in its range give
  // way (SupersedeLateWritebacks).
  // `in_shared`: LateWriteback::in_shared.
  void AddLateWriteback(exec::Executor::LateReadback late, uint64_t base_key, bool guarded,
                        bool in_shared = false);
  // A write-back of [begin, end) went in: pending late write-backs inside it are dropped, those
  // reaching past it skip that part when they land (they hold older bytes). `except`: the one
  // just added for that range. Global critical region held.
  void SupersedeLateWritebacks(uint32_t begin, uint32_t end, const LateWriteback* except = nullptr);
  // Global critical region held: the bytes of `w` into guest memory, but what was superseded.
  void LandLocked(const LateWriteback& w);
  // Global critical region held: the read watch of these ranges ends where no pending guarded
  // write-back still covers a page.
  void UnwatchUncovered(const std::vector<std::pair<uint32_t, uint32_t>>& ranges);
  // The renderer stops: pending write-backs land if the device works, else are dropped.
  void FinishLateWritebacks(bool land);
  std::atomic<uint32_t> command_thread_{0};  // the command processor's id (each swap), for the log
  // This renderer's own observer calls in progress (command processor thread only): inside them
  // the executor may be mid-draw, so a touch there must not submit (LandLateWritebacks).
  uint32_t observer_depth_ = 0;
  struct ObserverScope {
    explicit ObserverScope(uint32_t& depth) : depth(depth) { ++depth; }
    ~ObserverScope() { --depth; }
    uint32_t& depth;
  };
#if defined(__linux__)
  CommandCore command_core_;  // the command thread on a physical core of its own (Linux)
#endif
  struct FirstTouchStats {
    std::atomic<uint64_t> touch_landed{0}, touch_wait_ns{0}, slot_landed{0}, cp_landed{0};
    // Video copies read into the CPU's reach, and how long that took.
    std::atomic<uint64_t> video_read{0}, video_read_ns{0};
    // The SDK's read-watch calls (page protection: mprotect on Linux), and their time.
    std::atomic<uint64_t> watch_calls{0}, watch_ns{0};
    // The touches that landed write-backs and their wait, never reset (the frame's counters).
    std::atomic<uint64_t> touches_all{0}, touch_wait_all_ns{0};
  } first_touch_stats_;
  // options_.memory->WatchPhysicalMemoryReads, counted and timed (first_touch_stats_).
  void WatchReads(uint32_t address, uint32_t length, bool watch);
  uint64_t frame_ = 0;
  size_t draw_index_ = 0;

  // Hitch report (Options::hitch_ms): per-frame changes of the counters below, from a baseline
  // taken after each swap, and the last frames' values for what is typical.
  struct FrameCounters {
    double wall_ms = 0, cpu_ms = 0, record_ms = 0, submit_ms = 0, writeback_ms = 0;
    double draws = 0, resolves = 0, uploads = 0, upload_mb = 0, readbacks = 0, readback_waits = 0;
    double flushes = 0, textures_new = 0, texture_loads = 0, pipelines_built = 0, pipeline_waits = 0;
    double texture_create_ms = 0, texture_first_load_ms = 0;
    std::array<double, exec::Executor::kPhaseCount> phase_ms{};
  };
  struct CounterBaseline {
    std::chrono::steady_clock::time_point time{};
    uint64_t cpu_ticks = 0;  // QueryThreadCycleTime
    std::chrono::nanoseconds record{0}, submit{0}, writeback{0};
    uint64_t draws = 0, resolves = 0;
    exec::Executor::Stats executor;
    uint32_t textures = 0, texture_loads = 0, pipelines_built = 0, pipeline_waits = 0;
    int64_t texture_create_ns = 0, texture_first_load_ns = 0;
    std::chrono::nanoseconds gpu_wait{0};
    uint64_t touches = 0, touch_wait_ns = 0;
  };
  std::chrono::nanoseconds gpu_wait_all_{0};  // the waits at the swap for the GPU, never reset
  CounterBaseline TakeCounterBaseline() const;
  // The frame that just ended against the baseline; logged when it is a hitch.
  void CheckHitch();
  bool hitch_baseline_valid_ = false;
  CounterBaseline hitch_baseline_;
  std::deque<FrameCounters> recent_frames_;  // the last kHitchHistory frames
  static constexpr size_t kHitchHistory = 120;
  uint32_t hitches_logged_ = 0;
  std::chrono::steady_clock::time_point last_hitch_log_{};

  // FM4_DEBUG_GPU_PASS_CSV=<file> (test aid): every frame's GPU time per kind of work
  // (gfx\gpu_profiler.h) beside its command-thread counters, one row a frame once the GPU is done
  // with it. A profiler per executor (its fences start again with a new one).
  struct PassFrame {
    FrameCounters counters;
    double ahead_wait_ms = 0;
    bool counted = false;
    std::array<double, size_t(gfx::GpuPass::kCount)> gpu{};
    std::map<uint32_t, double> tagged;  // FM4_DEBUG_GPU_TAGS: ms by tag << 8 | pass
  };
  void CollectGpuPasses();
  std::FILE* tag_csv_ = nullptr;  // <pass CSV>.tags.csv: frame, tag, pass, ms (FM4_DEBUG_GPU_TAGS)
  size_t tag_labels_written_ = 0;
  std::string tag_labels_path_;
  std::FILE* pass_csv_ = nullptr;
  std::unique_ptr<gfx::GpuProfiler> pass_profiler_;
  std::map<uint64_t, PassFrame> pass_frames_;

  // FM4_DEBUG_SPLIT_STATS=<file> (test aid):
  // one CSV row a frame of what a command thread split in two would have to order or carry - the
  // frame's resolves, whether each destination was read-watched already, the kinds of write-back,
  // the guest's touches of pending write-backs by their age, the app's hooks the executor asked
  // mid-frame, and the tracker's guest writes to pages recent draws read. Read-only.
  void WriteSplitStats();
  std::FILE* split_csv_ = nullptr;
  struct SplitFrame {
    uint32_t resolves = 0, dest_watched = 0, dest_unwatched = 0;
    uint32_t wb_sync = 0, wb_first_touch = 0, wb_video = 0, wb_no_stall = 0, wb_copyless = 0;
    uint64_t hooks = 0;
  } split_frame_;
  std::atomic<uint64_t> split_frame_now_{0};  // frame_, for other threads
  std::array<std::atomic<uint64_t>, 3> split_touches_{};  // touches landing write-backs 0 / 1 / 2+ frames old
  std::atomic<uint64_t> split_touch_wait_ns_{0};

  // FM4_DEBUG_SPLIT_RECORDING=1 (test aid; live\split_recording.h): the command thread
  // split in two. Draws go to a recording thread that runs the executor on its own
  // copy of the register file; this thread (the "packet thread") keeps the versioning,
  // and drains the queue - waits until the recording thread has finished it - at every
  // resolve (which then runs here, its write-back as without the split), every swap,
  // and before anything else touches the executor. Authoritative presentation only.
  std::unique_ptr<SplitQueue> recording_;
  // The register file as last handed over (packet thread), and the recording thread's copy.
  std::unique_ptr<rex::graphics::RegisterFile> recording_shadow_, recording_mirror_;
  bool recording_synced_ = false;  // both hold the whole file (from the first draw on)
  std::vector<uint16_t> recording_inline_lines_;  // a resolve's lines (RecordingLines without an item)
  std::vector<uint32_t> recording_inline_values_;
  bool recording_queued_ = false;  // the last OnDraw went to the queue (RendersDraws)
  bool recording_inline_ = false;  // the last OnDraw ran here, the recording thread idle
  // The changed lines of `info` (from the lines the SDK says were written) into the packet thread's
  // copy, and into `item` - or, with none (the recording thread idle), into its copy directly.
  void RecordingLines(const rex::system::GpuDrawInfo& info, SplitItem* item);
  // Waits for the recording thread; a device it lost is lost here (DeviceLost).
  void RecordingDrain();
  // The recording thread: one item.
  void RecordingItem(SplitItem& item);
  // After each draw (RendersDraws's start, or the recording thread's): the write-backs whose copies
  // the GPU has made land.
  void LandMadeWritebacks();
  // RendersDraws for the resolve OnDraw just rendered: its output into guest memory.
  bool WriteBackResolve();
  std::atomic<bool> recording_lost_{false};  // the recording thread's executor failed
  std::atomic<uint64_t> recording_cow_reads_{0};  // ranges read from copy-on-write copies
  // GuestMemory::Unchanged asks the tracker from the recording thread: with the packet thread's
  // versioning, under this lock.
  std::mutex recording_tracker_mutex_;
  int32_t recording_placement_ = 1;  // FM4_DEBUG_SPLIT_CORE (Linux): 1 the sibling, 2 a core alone
  std::atomic<int32_t> recording_tid_{0};
  // FM4_DEBUG_SPLIT_VERIFY=<n>: every nth queued draw carries the whole register file, compared
  // with the recording thread's copy; every memory version a frame's queued draws read is hashed
  // at the draw and again before the recording thread draws it. Counted in recording_verify_.
  uint32_t recording_verify_every_ = 0;
  uint64_t recording_draws_ = 0;
  std::unordered_set<uint64_t> recording_hashed_;  // this frame's versions hashed (packet thread)
  std::atomic<uint64_t> recording_landings_{0};    // write-backs landed (LandLocked), for the checks
  struct RecordingVerify {
    // Registers: draws checked; mismatching registers in the executor's window (0x2000-0x4927) and
    // outside it, and the CPU's ring write pointer (CP_RB_WPTR, counted apart: see RecordingItem).
    std::atomic<uint64_t> draws{0}, bad_window{0}, bad_other{0}, write_pointer{0};
    // Memory versions checked, and those whose bytes changed in between: with a write-back landing
    // or a collision in between, or neither (an error).
    std::atomic<uint64_t> ranges{0}, bad{0}, bad_landing{0}, bad_collision{0};
    std::atomic<uint32_t> logged{0};
  } recording_verify_;
  // The recording thread's CPU time at its last frame-end item (time stamp counter ticks).
  std::atomic<uint64_t> recording_cpu_ticks_{0};
  // FM4_DEBUG_SPLIT_CSV=<file>: one row a frame of both threads' time (packet thread).
  void RecordingFrameStats();
  std::FILE* recording_csv_ = nullptr;
  uint64_t recording_frame_draws_ = 0, recording_frame_inline_ = 0;
  uint64_t recording_line_bytes_ = 0;
  uint64_t recording_handover_ticks_ = 0;  // this frame's draws handed over (packet thread, TSC)
  uint64_t recording_inline_ticks_ = 0;    // its resolves run here, write-backs included
  uint64_t recording_packet_cpu_ = 0, recording_rec_cpu_ = 0;  // at the last swap
  uint64_t recording_collisions_ = 0;                            // pages, at the last swap
  std::chrono::steady_clock::time_point recording_last_swap_{};
  // Since the last report: frames, both threads' busy time, waits, collisions (ms, counts).
  struct RecordingTotals {
    uint64_t frames = 0, draws = 0, inline_draws = 0, drains = 0, drain_waits = 0, full_waits = 0;
    uint64_t wakes = 0, sleeps = 0, collisions = 0, line_bytes = 0;
    double packet_ms = 0, packet_wait_ms = 0, record_ms = 0, record_cpu_ms = 0;
    double handover_ms = 0, inline_ms = 0;
  } recording_totals_;

  // Since the last report.
  struct Totals {
    uint64_t frames = 0, draws = 0, resolves = 0, skipped = 0;
    std::chrono::nanoseconds record{0}, submit{0};
    // GetSwapSource waiting for the worker to submit the frame to the queue.
    std::chrono::nanoseconds present_wait{0};
    // Frame pacing: frames held back for an even interval, and how long in all.
    uint32_t paced = 0;
    std::chrono::nanoseconds pace_wait{0};
    // Waits at the swap for the GPU (Options::frames_ahead), and how long in all.
    uint32_t ahead_waits = 0;
    std::chrono::nanoseconds ahead_wait{0};
    std::chrono::nanoseconds versioning{0};  // part of record: memory ranges and their versions
    std::chrono::nanoseconds writeback{0};   // resolves into guest memory (authoritative)
    std::chrono::nanoseconds writeback_submit{0};  // of which submissions for first-touch copies
    uint32_t compares = 0, not_ours = 0, presented = 0;
    uint32_t resolves_checked = 0, resolves_differing = 0;
    uint32_t sample_counts_written = 0;
    uint32_t late_writebacks = 0;
    uint32_t late_superseded = 0;  // late write-backs partly overwritten by a newer one
    uint32_t first_touch = 0;      // exact write-backs made late, landing at the first touch
    uint32_t video = 0;            // delayed write-backs kept in video memory
    uint32_t no_stall = 0;         // previous copies not made yet, left to land
    uint32_t copyless = 0;         // write-backs without a copy
    // Video copies detached at a slot's reuse instead of read, the most pending
    // at once, and the reuses that read one as before because kMaxDetached were pending.
    uint32_t detached = 0, detach_fallbacks = 0;
    uint64_t detached_peak = 0;
    double psnr_sum = 0, psnr_min = 1e9;
    size_t differing_max = 0;
  } totals_;
  // When the last report was made (its frames' wall time: the frame time the report gives).
  std::chrono::steady_clock::time_point last_report_{};
};

}  // namespace renderer::live
