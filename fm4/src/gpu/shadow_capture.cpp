#include "gpu/shadow_capture.h"
#include "app/dev_tools.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <fm4setup/dlss.h>
#include <fm4setup/install_layout.h>
#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/system/interfaces/graphics.h>
#if defined(_WIN32)
#include <rex/ui/d3d12/d3d12_provider.h>
#endif
#if FM4_RENDERER_HAS_VULKAN
#include <rex/ui/vulkan/host_extensions.h>
#include <rex/ui/vulkan/provider.h>
#include "vulkan/create_device.h"
#endif
#include <rex/ui/keybinds.h>
#include <rex/ui/presenter.h>
#include <rex/ui/ui_event.h>
#include <rex/ui/window.h>
#include <rex/ui/window_listener.h>

#include "app/achievements_page.h"
#include "app/crash_handler.h"
#include "app/first_run_resolution.h"
#include "app/install_paths.h"
#include "app/user_settings.h"
#include "capture/frame_recorder.h"
#include "game/aspect.h"
#include "game/benchmark.h"
#include "game/camera_cuts.h"
#include "game/frame_probe.h"



#include "game/loop_rate.h"
#include "game/paint_room.h"
#include "game/panorama.h"
#include "game/scene_tiling.h"
#include "game/stutter_log.h"
#include "gpu/cpu_read_trace.h"
#include "gpu/display_pacing.h"
#if FM4_HAS_STREAMLINE
#include "gpu/framegen.h"
#endif
#include "gpu/frame_timing.h"
#include "gpu/hdr_display.h"
#if FM4EVER_DEV_TOOLS && defined(_WIN32)
#include "gpu/lock_report.h"
#endif
#include "gpu/motion_blur_rules.h"
#include "gpu/render_rate.h"
#include "gpu/screenshot.h"
#include "gpu/shader_loads.h"
#include "gpu/thread_profiler.h"
#include "gpu/wide_art.h"
#include "live/shadow_renderer.h"
#include "app/guide.h"
#include "app/keybind_dialog.h"
#include "app/path_text.h"

FM4_DEV_CVAR_BOOL(fm4_renderer_capture, false, "FM4",
                  "Record every executed frame into the native renderer's frame IR (observe "
                  "only; the Xenos plugin still renders)");
FM4_DEV_CVAR_INT32(fm4_renderer_report_frames, 600, "FM4",
                   "Frames between frame-recorder summaries (0 = none)");
// The developer tools (FM4EVER_DEV_TOOLS): the end-user build has none of these keys
// and settings - the hitch report, F10, Shift+F10, F9 and the GPU thread profile.
#if FM4EVER_DEV_TOOLS
// (A logging test build, FM4EVER_LOGGING_BUILD, has it on at 50 ms without a setting.)
#ifndef FM4EVER_LOGGING_SPLIT
#define FM4EVER_LOGGING_SPLIT 0  // (the split command thread on in a logging build)
#endif
#ifndef FM4EVER_LOGGING_BUILD
#define FM4EVER_LOGGING_BUILD 0
#endif
REXCVAR_DEFINE_INT32(fm4_hitch_report_ms, FM4EVER_LOGGING_BUILD ? 50 : 0, "FM4",
                     "Hitch report: log a frame slower than this many ms while the game runs at 60 "
                     "fps, with what the renderer and the GPU thread did in it against the frames "
                     "before (0 = off)");
#endif
// The command thread split in two (renderer\live\split_recording.h): the draws recorded on a thread of
// their own, the same picture. On by default everywhere: on Linux since the Steam Deck, where crowded races were limited
// by the command thread; on Windows (the command thread limited 1080p and 1440p there too). In every
// build, no menu row: a switch for diagnosis (false: one thread, as before).
#define FM4_SPLIT_COMMAND_THREAD_DEFAULT true
REXCVAR_DEFINE_BOOL(fm4_split_command_thread, FM4_SPLIT_COMMAND_THREAD_DEFAULT, "FM4",
                    "Record the native renderer's draws on a thread of their own, beside the GPU command "
                    "thread (the same picture; false: one thread, as before)")
    .lifecycle(rex::cvar::Lifecycle::kRequiresRestart);
FM4_DEV_CVAR_INT32(fm4_renderer_dump_frame, 0, "FM4",
                   "Write the recorded packet of this frame to frame-<N>.fpk next to the log "
                   "(0 = none)");
FM4_DEV_CVAR_INT32(fm4_renderer_dump_count, 1, "FM4",
                   "fm4_renderer_dump_frame: also the frames after it, this many in all")
    .range(1, 600);

FM4_DEV_CVAR_INT32(fm4_renderer_dump_min_draws, 0, "FM4",
                   "Write the packet of the frame after the first one with at least this many "
                   "draws (0 = none); e.g. 1500 for a race frame");
FM4_DEV_CVAR_INT32(fm4_renderer_dump_on_resolve_format, -1, "FM4",
                   "Write the first frame with a resolve to this xenos::TextureFormat to "
                   "frame-<N>.fpk (e.g. 32 = k_16_16_16_16_FLOAT, the car select's reflection "
                   "bake); every frame keeps its memory bytes until then (slow). -1 = none");
FM4_DEV_CVAR_INT32(fm4_renderer_verify_draws, 0, "FM4",
                   "Every Nth recorded draw, check each captured register against the live "
                   "register file (0 = never)");

REXCVAR_DEFINE_BOOL(fm4_renderer_shadow, false, "FM4",
                    "Run the native D3D12 renderer alongside Xenos (Shadow mode): it renders every "
                    "draw and compares its frames with Xenos's; Xenos still presents");
REXCVAR_DEFINE_BOOL(fm4_renderer_shadow_chain, false, "FM4",
                    "Shadow mode: later draws read the native renderer's own resolves instead of "
                    "Xenos's");
REXCVAR_DEFINE_INT32(fm4_renderer_shadow_compare_frames, 60, "FM4",
                     "Shadow mode: compare the frontbuffer with Xenos's every N frames (0 = never)");
FM4_DEV_CVAR_INT32(fm4_renderer_shadow_image_frame, 0, "FM4",
                   "Shadow mode: write this frame's frontbuffer (ours and Xenos's) as BMPs next "
                   "to the log (0 = none)");

FM4_DEV_CVAR_INT32(fm4_renderer_shadow_image_every, 0, "FM4",
                   "Shadow mode: also write every Nth frame's frontbuffers as BMPs (0 = none)");
FM4_DEV_CVAR_INT32(fm4_renderer_shadow_image_every_first, 0, "FM4",
                   "Shadow mode: fm4_renderer_shadow_image_every starts at this frame");
FM4_DEV_CVAR_DOUBLE(fm4_renderer_shadow_image_below, 0.0, "FM4",
                    "Shadow mode: also write the first 3 compared frames below this PSNR (dB) "
                    "as BMPs (0 = off)");

REXCVAR_DEFINE_BOOL(fm4_renderer_present, false, "FM4",
                    "Show the native D3D12 renderer's frames instead of Xenos's (implies "
                    "fm4_renderer_shadow with chaining; Xenos renders nothing unless "
                    "fm4_renderer_authoritative is off)");
FM4_DEV_CVAR_BOOL(fm4_renderer_present_debug_swap_red_blue, false, "FM4",
                  "Native presentation check: show the native frames with red and blue swapped");
FM4_DEV_CVAR_INT32(fm4_renderer_present_image_frame, 0, "FM4",
                   "Native presentation, debugging: write the image the presenter shows of this "
                   "frame - after the side fade, the performance overlay and the game's gamma "
                   "ramp, widened to the shape it is shown at - as present-<N>.bmp next to the "
                   "log (0 = none)");
FM4_DEV_CVAR_INT32(fm4_renderer_present_image_every, 0, "FM4",
                   "Native presentation, debugging: also write every Nth frame's presented image "
                   "as present-<N>.bmp (0 = none)");
FM4_DEV_CVAR_INT32(fm4_renderer_present_image_first, 0, "FM4",
                   "Native presentation, debugging: fm4_renderer_present_image_every starts at "
                   "this frame");
REXCVAR_DEFINE_BOOL(fm4_renderer_shadow_check_resolves, false, "FM4",
                    "Shadow mode: compare every resolve's output with Xenos's and log the ones "
                    "that differ (needs readback_resolve = full; slow: each check waits for the GPU)");
REXCVAR_DEFINE_BOOL(fm4_renderer_answer_occlusion_queries, true, "FM4",
                    "Native renderer (Shadow mode or presenting): answer the game's occlusion "
                    "queries (sun glare visibility) with the samples its draws pass depth tests, "
                    "instead of the SDK's fixed count (which makes the sun always visible)");
FM4_DEV_CVAR_STRING(fm4_record_sequence, "", "FM4",
                    "Offline benchmark: record consecutive frames as a frame sequence for "
                    "fpk bench - '<first>,<count>,<folder>': <count> frames from frame <first>, "
                    "or with '+<n>' as <first> from n frames after the benchmark starts "
                    "measuring (fm4_benchmark_autorun); written to <folder> (relative: to "
                    "the working folder) while the game runs. Empty = off");
FM4_DEV_CVAR_INT32(fm4_record_sequence_images, 0, "FM4",
                   "fm4_record_sequence: also write every Nth sequence frame's presented image "
                   "as live-<frame>-1.bmp into its folder, to check fpk bench's images against "
                   "(0 = none; each costs the frame a wait for the GPU)");
#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_BOOL(fm4_renderer_dump_on_f10, false, "FM4",
                    "With fm4_renderer_capture: pressing F10 in the game window writes the next "
                    "frame to frame-<N>.fpk next to the log");
REXCVAR_DEFINE_BOOL(fm4_renderer_sequence_on_key, false, "FM4",
                    "With fm4_renderer_capture: Shift+F10 (Shift and bind_frame_capture's key) in "
                    "the game window records the next fm4_renderer_sequence_seconds as a frame "
                    "sequence for fpk bench, into seq-<frame> next to the log (about 130 MB, then "
                    "4-9 MB a frame); not while one is being recorded or written, nor when it would "
                    "leave less than 5 GB free on the drive");
REXCVAR_DEFINE_DOUBLE(fm4_renderer_sequence_seconds, 5.0, "FM4",
                      "fm4_renderer_sequence_on_key: the sequence's length in seconds, as frames at "
                      "the game's frame rate when the key is pressed (at most "
                      "fm4_renderer_sequence_max_frames)");
REXCVAR_DEFINE_INT32(fm4_renderer_sequence_max_frames, 600, "FM4",
                     "fm4_renderer_sequence_on_key: the most frames a sequence records (600 = 5 s at "
                     "120 fps), so an uncapped frame rate cannot fill the drive")
    .range(1, 3600);
REXCVAR_DEFINE_INT32(fm4_debug_sequence_frame, 0, "FM4",
                     "Test aid: at this frame a fm4_renderer_sequence_on_key sequence starts as if "
                     "the key were pressed (0 = off)")
    .debug_only();
#endif
REXCVAR_DEFINE_INT32(fm4_renderer_anisotropic_filtering, 0, "FM4",
                     "Native renderer enhancement: raise texture filtering on mipmapped surfaces "
                     "(roads, terrain, cars) to at least this anisotropy - 2, 4, 8 or 16. 0 = what "
                     "the game asks for, as on the Xbox 360")
    .range(0, 16);
REXCVAR_DEFINE_STRING(fm4_motion_blur, "true", "FM4",
                      "PC GRAPHICS > MOTION BLUR: the game's own motion blur, the road's by speed and the whole "
                      "picture's in replays and the pre-race intro. true = as on the Xbox 360; races = the road's while "
                      "driving, none in replays and intros; replays = a sharp road while driving, both in replays and "
                      "intros; false = neither. Photo mode keeps its own shutter speed. Applies at once");
REXCVAR_DEFINE_BOOL(fm4_prerace_vignette, true, "FM4",
                    "ENHANCEMENTS > PRE-RACE VIGNETTE: the darkened screen edges of the camera "
                    "shots before a race starts: behind the PRE-RACE menu and the intro after "
                    "START RACE (the race world's modes 0 and 1). true = as on the Xbox 360; "
                    "false draws those frames' final composite without it. Replays, races, "
                    "photo mode and the menus keep theirs either way. Applies at once");
REXCVAR_DEFINE_INT32(fm4_renderer_resolution_scale, 1, "FM4",
                     "Native renderer enhancement (PC GRAPHICS > INTERNAL RESOLUTION): render at "
                     "this many times the Xbox 360's rows (1 = 1280x720 as on the console, 2 = "
                     "1440 rows, 3 = 2160 rows; 0 = match the display: the scale nearest its "
                     "height), and as many times its columns as covers fm4_aspect_ratio's "
                     "width in whole numbers (the same at 16:9; 2 is 3840x1440 at 3440x1440 and "
                     "5120x1440 at 32:9; 1 stays 1280x720), the frame then resampled to "
                     "its shape. With fm4_renderer_upscaler on the display's scale is used; "
                     "this value applies again with it off. From 3840x2160's pixels up the 3D "
                     "scene is drawn without the game's MSAA, from the next race "
                     "or menu scene (game\\scene_tiling.cpp). With the exact scales the columns "
                     "follow the screen's shape exactly, and 5 = 1080 rows, 6 = 1800 rows "
                     "(without them: 1440 and 2160)")
    .range(0, 6);
REXCVAR_DEFINE_BOOL(fm4_renderer_resolution_scale_replicate, false, "FM4",
                    "Test mode of fm4_renderer_resolution_scale: rasterize at 1x and run the "
                    "scaled EDRAM, resolve and texture paths (the image must look as at 1x)");
REXCVAR_DEFINE_BOOL(fm4_renderer_authoritative, true, "FM4",
                    "With fm4_renderer_present: the native renderer renders alone - Xenos skips "
                    "every draw and resolve - and writes resolves into guest memory itself, as "
                    "readback_resolve says (fast: delayed by a frame). false: Xenos also renders "
                    "(slower; for A/B comparison)");
REXCVAR_DEFINE_BOOL(fm4_renderer_pipeline_cache, true, "FM4",
                    "Native renderer: remember the pipelines (shader + state combinations) the "
                    "game uses in <cache_root>/native, and build them on worker threads at the next "
                    "start while the logos play, instead of mid-game when first drawn");
REXCVAR_DEFINE_INT32(fm4_renderer_pipeline_threads, -1, "FM4",
                     "fm4_renderer_pipeline_cache: worker threads building the stored pipelines "
                     "(-1 = a quarter of the logical processors, 1-4; 0 = none: built before the "
                     "game starts)")
    .range(-1, 16);
REXCVAR_DEFINE_STRING(fm4_renderer_pipeline_store, "pipelines", "FM4",
                      "fm4_renderer_pipeline_cache: the store's folder under <cache_root>/native "
                      "(a test run can use its own)");
#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_STRING(fm4_debug_pipeline_key_list, "", "FM4",
                      "Test runs: the pipeline key list to use instead of the one next to the "
                      "exe (a path; \"none\" = no list, as before it existed)")
    .debug_only();
REXCVAR_DEFINE_STRING(fm4_debug_pipeline_order, "cover", "FM4",
                      "Test runs: the precompile order - \"cover\" (keys that bring a shader "
                      "the driver has not compiled first, the rest after them) or \"queue\" (as "
                      "taken, the order before the cover-first one)")
    .debug_only();
#endif
#if FM4_RENDERER_HAS_VULKAN
REXCVAR_DEFINE_BOOL(fm4_vulkan_stencil_export, true, "FM4",
                    "Native renderer on Vulkan: load depth and stencil into a render target in one pass "
                    "where the GPU can write the stencil from a shader (VK_EXT_shader_stencil_export, e.g. "
                    "AMD); false: the 9-pass way every GPU has (a fallback if depth or stencil misdraws). "
                    "Read at start");
#endif
REXCVAR_DEFINE_BOOL(fm4_renderer_deferred_recording, true, "FM4",
                    "Native renderer: a worker thread makes the Direct3D 12 command list calls, "
                    "off the GPU command thread that turns the game's draws into them. false: the "
                    "command thread makes them itself (for comparison)");
REXCVAR_DEFINE_INT32(fm4_renderer_rt_idle_seconds, 15, "FM4",
                     "Native renderer: render targets no draw used for this many seconds give "
                     "their video memory back (made again when next used); 0 = all kept")
    .range(0, 3600);
REXCVAR_DEFINE_BOOL(fm4_renderer_load_scratch_growth, true, "FM4",
                    "Native renderer: the texture loads' scratch space grows to what a "
                    "submission needs (and back down later); false: a buffer per load past 64 "
                    "MB, as before (for comparison)");
REXCVAR_DEFINE_INT32(fm4_renderer_frames_ahead, 2, "FM4",
                     "Native renderer: at most this many frames of work queued on the GPU; at a "
                     "swap the renderer waits for the frame that many back (0 = no limit)")
    .range(0, 8);
REXCVAR_DEFINE_BOOL(fm4_frame_pacing_even, true, "FM4",
                    "Frame pacing: with FRAME RATE or VSYNC capping the game, a frame is shown no "
                    "sooner than a frame period after the last, so a late frame is not "
                    "followed by a short one (the intervals stay even). false: as soon as it is "
                    "drawn (for comparison)");
REXCVAR_DEFINE_BOOL(fm4_renderer_video_writeback, true, "FM4",
                    "Native renderer: a destination the game resolves the same way every frame "
                    "keeps its write-back copy in video memory; guest memory gets it only when "
                    "something reads it (the renderer's own reads take it on the GPU), with the "
                    "same bytes. false: every copy goes through the CPU's memory into guest "
                    "memory at once, as before (for comparison)");
REXCVAR_DEFINE_BOOL(fm4_renderer_writeback_no_stall, true, "FM4",
                    "Native renderer: a resolve's write-back whose copy the GPU has not made yet "
                    "does not make the renderer wait for the GPU (the same bytes reach guest "
                    "memory when the copy is made or first read). false: it waits, as before "
                    "(for comparison)");
REXCVAR_DEFINE_BOOL(fm4_real_wheels, false, "FM4",
                    "Native renderer (ENHANCEMENTS > REAL WHEELS): in races and replays "
                    "(not the menus' cars) the 3D rims stay at every speed (game\\wheel_blur.cpp keeps the game's flat rim pictures off), and a "
                    "spinning rim's spokes are drawn as copies turned over the wheel's turn during "
                    "the shown image and averaged - a motion blur that keeps the hub, lug nuts, dish "
                    "and lip. false = the Xbox 360's rim pictures. Applies at once");
REXCVAR_DEFINE_INT32(fm4_renderer_upscaler, 0, "FM4",
                     "Native renderer (PC GRAPHICS > UPSCALING), temporal upscaling "
                     "and anti-aliasing of the 3D scene: 0 = off, the game's MSAA (Xbox "
                     "360), 1 = AMD FSR (fm4_renderer_fsr_version), 2 = NVIDIA DLSS (FSR on a "
                     "GPU without it), from fm4_renderer_fsr_scene_scale. The scene is then "
                     "drawn single-sample (the game's own 1x tiling scenario), from the next "
                     "race or menu scene")
    .range(0, 2);
REXCVAR_DEFINE_STRING(fm4_renderer_fsr_version, "", "FM4",
                      "Native renderer (PC GRAPHICS > UPSCALING): the FSR version "
                      "fm4_renderer_upscaler = 1 runs, as the FidelityFX SDK names it (e.g. 3.1.5; "
                      "the log lists this GPU's at start). Empty, or one this GPU does not offer: "
                      "the newest. Applies at once");
REXCVAR_DEFINE_INT32(fm4_renderer_fsr_scene_scale, 0, "FM4",
                     "Native renderer (PC GRAPHICS > BASE RESOLUTION), FSR upscaling: with "
                     "fm4_renderer_upscaler = 1 the 3D scene is drawn at 720 rows times this "
                     "(1-3), as many columns as keeps its pixels nearest to square at "
                     "fm4_aspect_ratio's width (1280x720 times this at 16:9), and FSR scales it "
                     "up to the internal resolution (the display's with FSR). 0 = FULL; only "
                     "below the internal resolution's scale (else FULL). Applies at once")
    .range(0, 3);
REXCVAR_DEFINE_INT32(fm4_renderer_fsr_sharpness, 0, "FM4",
                     "Native renderer (PC GRAPHICS > SHARPNESS), FSR's own sharpening (RCAS) "
                     "with fm4_renderer_upscaler = 1 (DLSS has none): 0 = off, 1 = low (0.25), 2 = "
                     "medium (0.5), 3 = high (0.8, AMD's suggested value). Applies at once")
    .range(0, 3);
REXCVAR_DEFINE_STRING(fm4_dlss_dir, "", "FM4",
                      "NVIDIA DLSS: the folder with your own nvngx_dlss.dll (FM4ever ships "
                      "none; FM4ever Setup's DLSS line copies one in). Empty = dlss in the data "
                      "folder (beside FM4ever.exe when portable, else %LOCALAPPDATA%\\FM4ever\\dlss); a "
                      "relative path is against the exe's folder. With it empty, a copy beside the "
                      "exe (older builds put one there) is used when that folder has none. Read "
                      "at start");
FM4_DEV_CVAR_STRING(fm4_test_settings_script, "", "FM4",
                    "Test aid: cvars set on a wall-clock timeline once the renderer is up, as "
                    "'seconds:name=value,seconds:name=value' (e.g. 60:fm4_renderer_upscaler=2), "
                    "to switch the upscaler or other enhancements at run time in an unattended run")
    .debug_only();
FM4_DEV_CVAR_BOOL(fm4_renderer_trace_cpu_reads, false, "FM4",
                  "Diagnostic, native renderer authoritative: log which resolve output the "
                  "game's CPU code reads (guarded pages; slower)");
FM4_DEV_CVAR_INT32(fm4_debug_renderer_fail_frame, 0, "FM4",
                   "Test aid: at this frame the native renderer stops as on a lost device, and "
                   "Xenos renders and presents again (0 = off)")
    .debug_only();
FM4_DEV_CVAR_BOOL(fm4_debug_exact_scale_log, false, "FM4",
                  "Test aid: log what the fractional shape rule would pick for the output "
                  "(frame size, scale per axis) next to the scale in use; nothing changes")
    .debug_only();
FM4_DEV_CVAR_INT32(fm4_debug_remove_device_frame, 0, "FM4",
                   "Test aid: at this frame the D3D12 device is removed, as a driver reset would "
                   "(the SDK's device too when presenting; 0 = off)")
    .debug_only();

#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_INT32(fm4_profile_gpu_thread_frame, 0, "FM4",
                     "Sample the GPU command processor thread's host call stacks from this frame "
                     "on and log where it spends its time (0 = off)");
REXCVAR_DEFINE_DOUBLE(fm4_profile_gpu_thread_seconds, 10.0, "FM4",
                      "How long fm4_profile_gpu_thread_frame samples");
REXCVAR_DEFINE_DOUBLE(fm4_profile_threads_seconds, 15.0, "FM4",
                      "F9 (bind_profile): how long every thread of the process is sampled; the log "
                      "then lists each busy thread's CPU time and where it spent it ([profile])");
REXCVAR_DEFINE_DOUBLE(fm4_profile_threads_at, 0.0, "FM4",
                      "Scripted runs: start the F9 profile of every thread this many seconds after "
                      "the graphics system is set up (0 = only by the key)");
REXCVAR_DEFINE_STRING(fm4_profile_gpu_thread_focus, "", "FM4",
                      "fm4_profile_gpu_thread_frame: functions (comma-separated name substrings) "
                      "whose time is also split by the functions they call");
#endif

REXCVAR_DECLARE(std::string, log_file);
REXCVAR_DECLARE(std::string, cache_root);
REXCVAR_DECLARE(bool, present_letterbox);  // the SDK presenter's
REXCVAR_DECLARE(int32_t, fm4_renderer_base_resolution);  // app\user_settings.cpp

namespace fm4::gpu {

namespace {

// The resolution scale setting in effect: with FSR on (fm4_renderer_upscaler) the output follows
// the display - PC GRAPHICS hides INTERNAL RESOLUTION then, and its value waits for FSR off.
int ScaleSetting(bool fsr) { return fsr ? 0 : REXCVAR_GET(fm4_renderer_resolution_scale); }
// fm4_renderer_fsr_sharpness's level as FSR's sharpness (0-1): off, low, medium, high. High is the
// value AMD's FSR documentation suggests as a default.
float FsrSharpness(int level) {
  static constexpr float kSharpness[] = {0.0f, 0.25f, 0.5f, 0.8f};
  return kSharpness[std::clamp(level, 0, 3)];
}
// The scale last handed to the renderer (renderer::exec::PackScale, 0 none yet), and the renderer
// (for the display check).
std::atomic<uint64_t> g_requested_scale{0};
std::atomic<uint64_t> g_requested_scene_raster{0};  // BASE RESOLUTION's, the same way (0 / 0 FULL)
// (Set on the UI thread once the renderer is made, read on the GPU thread.)
std::atomic<renderer::live::ShadowRenderer*> g_live{nullptr};
// Whether the native renderer draws on the SDK's Vulkan device (its lost-device message says so).
std::atomic<bool> g_renderer_on_vulkan{false};
uint64_t PackedScale(fm4::settings::RenderScale scale) { return renderer::exec::PackScale(scale.x, scale.y); }
fm4::settings::RenderScale UnpackedScale(uint64_t packed) {
  return {renderer::exec::UnpackScaleX(packed), renderer::exec::UnpackScaleY(packed)};
}
fm4::settings::RenderScale RequestedScale() {
  return UnpackedScale(g_requested_scale.load(std::memory_order_relaxed));
}

// The dev build's fm4_debug_exact_scale_log: what the shape rule would pick for
// the output now, logged when it changes; drawn at only with fm4_debug_exact_scale (stages B-D).
void LogExactScale(fm4::settings::RenderScale in_use) {
  if (!REXCVAR_GET(fm4_debug_exact_scale_log)) return;
  static uint64_t logged = 0;
  uint32_t width = 0, height = 0;
  const fm4::settings::RenderScale would = fm4::settings::ExactRenderScale(&width, &height);
  const uint64_t key = PackedScale(would) ^ (uint64_t(width) << 13) ^ (uint64_t(height) << 41) ^
                       (PackedScale(in_use) * 0x9E3779B97F4A7C15ull);
  if (key == logged) return;
  logged = key;
  REXLOG_INFO("[fm4] exact scale: the frame {}x{} by the shape rule {}x{} ({}x{} pixels); "
              "in use {}x{} ({}x{})",
              width, height, would.x.ToString(), would.y.ToString(), would.x.Host(1280),
              would.y.Host(720), in_use.x.ToString(), in_use.y.ToString(), in_use.x.Host(1280),
              in_use.y.Host(720));
}

// Following the output: once a second (GPU thread, at a swap), the scale for the output and the
// ASPECT RATIO as they are now - the display mode or the window changed, or the width's setting -
// goes to the renderer if it differs.
void CheckDisplayScale() {
  static uint32_t frames = 0;
  renderer::live::ShadowRenderer* const live = g_live.load(std::memory_order_acquire);
  if (++frames % 60 || !live) return;
  const bool upscaler = REXCVAR_GET(fm4_renderer_upscaler) != 0;
  // (With ExactScales, the dev build's fm4_debug_exact_scale: the output's exact scale;
  // and INTERNAL RESOLUTION's sizes follow a window's height under MATCH DISPLAY)
  const fm4::settings::RenderScale scale = fm4::settings::RenderScaleFor(ScaleSetting(upscaler));
  const uint64_t packed = PackedScale(scale);
  // A window being sized with the exact scales: a new size
  // goes to the renderer once it has held for a second, so a drag does not make the renderer again at
  // every check. Fullscreen and borderless take theirs at once.
  static uint64_t pending = 0;
  static std::chrono::steady_clock::time_point pending_since;
  // A switch between a window and fullscreen / borderless settles the same way, for 2 s after the
  // display mode changes (follow-up): the first check after the switch still sees the
  // window's shape (game\aspect.cpp Factor re-reads it twice a second), and taking that size at once
  // made the executor twice (window -> borderless: 5280 x 2160 from the old shape, then 5200 x 2160).
  const bool fullscreen = rex::cvar::GetFlagByName("fullscreen") == "true";
  static int last_fullscreen = -1;
  static std::chrono::steady_clock::time_point mode_changed;
  const std::chrono::steady_clock::time_point checked = std::chrono::steady_clock::now();
  if (last_fullscreen != int(fullscreen)) {
    if (last_fullscreen >= 0) mode_changed = checked;
    last_fullscreen = int(fullscreen);
  }
  const bool switching = checked - mode_changed < std::chrono::seconds(2);
  if (fm4::settings::ExactScales() && (!fullscreen || switching) &&
      packed != g_requested_scale.load(std::memory_order_relaxed)) {
    const std::chrono::steady_clock::time_point now = checked;
    if (packed != pending) {
      pending = packed;
      pending_since = now;
      return;
    }
    if (now - pending_since < std::chrono::milliseconds(900)) return;  // (checks come about a second apart)
  }
  if (g_requested_scale.exchange(packed, std::memory_order_relaxed) != packed) {
    REXLOG_INFO("[fm4] internal resolution follows the display: scale {}x{} ({}x{})", scale.x.ToString(),
                scale.y.ToString(), scale.x.Host(1280), scale.y.Host(720));
    live->RequestResolutionScale(scale.x, scale.y);
  }
  LogExactScale(scale);
  // BASE RESOLUTION's raster goes with the scale and the width.
  const fm4::settings::RenderScale scene_raster = fm4::settings::SceneRasterFor(
      fm4::settings::SceneSetting(), scale);
  const uint64_t raster = PackedScale(scene_raster);
  if (g_requested_scene_raster.exchange(raster, std::memory_order_relaxed) != raster) {
    live->RequestUpscaleRaster(scene_raster.x, scene_raster.y);
  }
}

// MOTION BLUR's choice now: the setting, but ON while RUN
// BENCHMARK runs, so every run shows the same picture. Any thread.
std::atomic<int> g_motion_blur{int(fm4::motion_blur::Choice::kOn)};
fm4::motion_blur::Choice MotionBlurChoice() {
  return fm4::benchmark::Active() ? fm4::motion_blur::Choice::kOn
                                  : fm4::motion_blur::Choice(g_motion_blur.load(std::memory_order_relaxed));
}

// GPU thread: whether the frame it is about to draw has the game's motion blurs: by what the game's render
// thread noted as it began that frame, so the choice changes with the picture, at a cut or a loading screen.
bool MotionBlurHere() {
  const fm4::motion_blur::Choice choice = MotionBlurChoice();
  const int32_t mode = fm4::aspect::FrameWorldMode(), camera = fm4::aspect::FrameCamera();
  const fm4::motion_blur::Scene scene =
      fm4::motion_blur::SceneOf(mode, camera, fm4::gpu::GaragePhotoCameraRan(250));
  static int logged = -1;
  if (choice != fm4::motion_blur::Choice::kOn && logged != int(scene)) {
    logged = int(scene);
    REXLOG_INFO("[motion blur] {}: {} (world mode {}, camera {})", fm4::motion_blur::ValueOf(choice),
                scene == fm4::motion_blur::Scene::kDriving ? "driving"
                : scene == fm4::motion_blur::Scene::kPhoto ? "photo mode"
                                                           : "a replay, an intro or a menu",
                mode, camera);
  }
  return fm4::motion_blur::Drawn(choice, scene);
}

// Where PRE-RACE VIGNETTE OFF applies: the race world's pre-race scene (mode 0, the shots behind
// the PRE-RACE menu) and the intro after START RACE (mode 1, its camera shots and the countdown).
// the capture of an intro shot with the row OFF was a mode-1 frame drawn with the depth-of-field
// + vignette composite. Replays (4), photo mode (5), races (2) and menus (-1) keep it.
bool PreRaceWorldMode(int32_t mode) { return mode == 0 || mode == 1; }

// The presenter's current image (after the gamma ramp) as 8-bit R, G, B rows.

CapturePresented PresenterCapture(rex::system::IGraphicsSystem* graphics) {
  return [graphics](uint32_t* width, uint32_t* height, std::vector<uint8_t>* rgb) {
    rex::ui::Presenter* presenter = graphics->presenter();
    rex::ui::RawImage image;
    if (!presenter || !presenter->CaptureGuestOutput(image)) return false;
    *width = image.width;
    *height = image.height;
    rgb->resize(size_t(image.width) * image.height * 3);
    for (uint32_t y = 0; y < image.height; ++y) {
      const uint8_t* row = image.data.data() + y * image.stride;  // R, G, B, X
      for (uint32_t x = 0; x < image.width; ++x) {
        std::memcpy(&(*rgb)[(size_t(y) * image.width + x) * 3], row + x * 4, 3);
      }
    }
    return true;
  };
}

// The pipeline key list's file in bin\ beside FM4ever.exe (fm4setup::BinFolder; the build
// copies fm4\shipped\pipeline-keys.fm4pkey there).
constexpr const char* kPipelineKeyList = "pipeline-keys.fm4pkey";

#if FM4EVER_DEV_TOOLS
// F10 (the SDK key bind bind_frame_capture, UI thread) asks the recorder to write the next frame,
// and the native renderer (Shadow mode) to write that frame's live images - what it showed and
// Xenos's; taken at the next swap. A key event, not a key state polled at the swaps: a short press
// during slow frames (the car viewer at 28 fps) was missed.
std::atomic<bool> g_dump_requested{false};
// A held key repeats; a capture is 60-150 MB, so presses closer than this to the last are ignored.
constexpr std::chrono::seconds kDumpRepeatGap{2};

class DumpKey : public rex::system::IGpuObserver {
 public:
  DumpKey(renderer::capture::FrameRecorder* recorder, renderer::live::ShadowRenderer* shadow)
      : recorder_(recorder), shadow_(shadow) {}
  void OnSwap(const rex::system::GpuSwapInfo&) override {
    if (!g_dump_requested.exchange(false, std::memory_order_relaxed)) return;
    REXLOG_INFO("[fm4] F10: writing the next frame");
    if (recorder_) recorder_->RequestDump();
    if (shadow_) shadow_->RequestImage();
  }

 private:
  renderer::capture::FrameRecorder* recorder_;
  renderer::live::ShadowRenderer* shadow_;
};
#endif

// A panorama capture's face to be written (game\panorama.h): handed to the recorder at a swap.
class PanoramaDumps : public rex::system::IGpuObserver {
 public:
  explicit PanoramaDumps(renderer::capture::FrameRecorder* recorder) : recorder_(recorder) {}
  void OnSwap(const rex::system::GpuSwapInfo&) override {
    std::string name;
    if (fm4::panorama::TakeDumpRequest(&name)) recorder_->RequestDump(std::move(name));
  }

 private:
  renderer::capture::FrameRecorder* recorder_;
};

// The HUD's vertex shaders (the UI4 scene renderer): in a race frame everything after the final
// composite in the frontbuffer pass (frame-3000 of the opening race, pass 27, draws 2828-2879).
// The same shaders render HUD parts into small offscreen targets, which the executor leaves
// alone. How each places its vertices is read from its microcode and checked draw by draw on
// three F10 dumps:
// - text (ED90), one glyph a draw;
// - panels (D32E) and textured quads (CB12), float3 positions through rows c12-c15; one reaching
//   both screen edges - the tutorial tooltip bar (frame 2424, draws 2723-2724: x = +-50 * 0.02) -
//   stays stretched across the whole wide screen, its text centred;
// - sprites (73C8: the tachometer's redline arc, the filled turn-grade boxes; frame 12811, draws
//   1531 and 1657), as panels;
// - the minimap (A6C9), in a 193x186 viewport of its own (draws 1504-1530);
// - text box masks (0322): float3 positions through rows c0-c3, drawn into the stencil buffer
//   only, the box's text then stencil-tested against them - the options pages' description
//   box (frame 2950 of the PC GRAPHICS page, draw 1000 a 190x457 rectangle at x 1012, glyphs
//   1001-1035), the "how to play" loading screen (baseline frame 1750). Left in place, they cut
//   the squeezed text.
// - the wait popup ("Saving content" after the title):
//   a full-screen copy of the frame before it (C68A, draw 27, a 1280x720 resolve), then a
//   spinner (9621, draw 28: 2D vertices turned by c0 / c1) and its text. The copy keeps the frame
//   as wide as the one it copies; the spinner stays round, centred.
// - the livery's vinyl and decal pictures (4C0F: float3 positions, clip = x * c0 + y *
//   + c1 + z * c2 c3, a texture and a colour per vertex): PAINT CAR's layer thumbnails
//   (draws 1029-1043) and VINYL SELECT's icons (F10 5909, draws 952-1397); left alone
//   they were spread by the frame's width over their grid's cells. In no other capture.
// - the Japanese, Korean and Traditional Chinese text (4854: the bitmap fonts of
//   Media\UI\fonts, one glyph a quad, float2 positions through rows c2 / c3 / c5, a
//   Japanese capture of the brightness screen). Left alone it was stretched by the
//   frame's width about the screen's centre while the Latin text beside it was squeezed:
//   past its tiles and panels, over its button icons. No English capture draws it.
// Textured quads (CB12) also give their texture coordinates (u, v at dword 6, times c20 / c21
// plus c23): within [0, 1] they are sampled clamped at a resolution scale (Executor::DrawGuest).
std::vector<renderer::exec::HudShader> HudShaders() {
  using renderer::exec::HudPlacement;
  return {{0xED90DA6EFF5C6BCAull, HudPlacement::kGlyph, false},
          {0xD32E316E339C510Dull, HudPlacement::kRows12, true},
          {0xCB127418E23ED204ull, HudPlacement::kRows12, true, true},
          {0x73C84CE3A101035Cull, HudPlacement::kRows12, false},
          {0xA6C9A1940ABA7EDDull, HudPlacement::kViewport, false},
          {0x03226A1CCADE6DC9ull, HudPlacement::kRowsC0, false},
          {0xC68AA522FDB1B244ull, HudPlacement::kSnapshot, false},
          {0x9621AE61DEE44214ull, HudPlacement::kCentred, false},
          {0x4C0FF3E1F0E79792ull, HudPlacement::kRowsC0Basis, false},
          {0x4854C085B137BF3Cull, HudPlacement::kBitmapGlyph, false}};
}

// fm4_record_sequence, parsed once at start; null when off.
struct SequenceRequest {
  uint64_t first = 0;
  bool after_start = false;
  uint32_t count = 0;
  std::filesystem::path directory;
  int32_t images_every = 0;
};
std::unique_ptr<SequenceRequest> g_sequence;
renderer::capture::FrameRecorder* g_sequence_recorder = nullptr;
// Shift+F10 records a sequence (fm4_renderer_sequence_on_key, below; the development build only).
bool SequenceKeyOn() {
#if FM4EVER_DEV_TOOLS
  return REXCVAR_GET(fm4_renderer_capture) && REXCVAR_GET(fm4_renderer_sequence_on_key);
#else
  return false;
#endif
}

void ParseSequenceRequest() {
  const std::string spec = REXCVAR_GET(fm4_record_sequence);
  if (spec.empty()) return;
  const size_t a = spec.find(','), b = a == std::string::npos ? a : spec.find(',', a + 1);
  if (b == std::string::npos) {
    REXLOG_ERROR("[sequence] fm4_record_sequence '{}': expected <first>,<count>,<folder>", spec);
    return;
  }
  auto request = std::make_unique<SequenceRequest>();
  std::string first = spec.substr(0, a);
  request->after_start = !first.empty() && first[0] == '+';
  if (request->after_start) first.erase(0, 1);
  request->first = std::strtoull(first.c_str(), nullptr, 10);
  request->count = uint32_t(std::strtoul(spec.substr(a + 1, b - a - 1).c_str(), nullptr, 10));
  request->directory = std::filesystem::absolute(std::filesystem::path(spec.substr(b + 1)));
  request->images_every = std::max(0, REXCVAR_GET(fm4_record_sequence_images));
  if (!request->count || (!request->after_start && !request->first)) {
    REXLOG_ERROR("[sequence] fm4_record_sequence '{}': no frames", spec);
    return;
  }
  REXLOG_INFO("[sequence] {} frames from {}{} into {}{}", request->count,
              request->after_start ? "the benchmark's start + " : "frame ", request->first,
              fm4::PathText(request->directory),
              request->images_every ? fmt::format(", live images every {} frames", request->images_every)
                                    : std::string());
  g_sequence = std::move(request);
}

// sequence.txt's lines: how the recording is made (the renderer's settings when it starts);
// `request` is fm4_record_sequence's value, or the key's ("key,<frames>,<folder>").
std::string SequenceInfo(const std::string& request, int32_t images_every) {
  const bool upscaler = REXCVAR_GET(fm4_renderer_upscaler) != 0;
  std::string info = "# A frame sequence for fpk bench\n";
  info += "format=1\n";
  info += fmt::format("request={}\n", request);
  // The guest draws the scene single-sample with an upscaler on or at 4K internal resolution
  // (game\scene_tiling.cpp), with its MSAA otherwise: a sequence serves the scene it was made with.
  info += fmt::format("scene={}\n", upscaler || fm4::game::SceneSingleSample() ? "single" : "msaa");
  info += fmt::format("upscaler={}\n", REXCVAR_GET(fm4_renderer_upscaler));
  info += fmt::format("fsr_scene_scale={}\n", REXCVAR_GET(fm4_renderer_fsr_scene_scale));
  // (Whole numbers, as fpk bench reads them; "p/q" for a fractional raster.)
  const fm4::settings::RenderScale scene_raster =
      UnpackedScale(g_requested_scene_raster.load(std::memory_order_relaxed));
  info += fmt::format("scene_raster_x={}\n", scene_raster.x.ToString());
  info += fmt::format("scene_raster_y={}\n", scene_raster.y.ToString());
  info += fmt::format("fsr_sharpness={}\n", REXCVAR_GET(fm4_renderer_fsr_sharpness));
  info += fmt::format("fsr_version={}\n", REXCVAR_GET(fm4_renderer_fsr_version));
  const uint64_t requested_packed = g_requested_scale.load(std::memory_order_relaxed);
  const fm4::settings::RenderScale requested_scale =
      requested_packed ? UnpackedScale(requested_packed) : fm4::settings::RenderScale{0u, 0u};
  info += fmt::format("resolution_scale={}\n", requested_scale.y.ToString());
  info += fmt::format("resolution_scale_x={}\n", requested_scale.x.ToString());
  info += fmt::format("resolution_scale_y={}\n", requested_scale.y.ToString());
  info += fmt::format("anisotropy={}\n", REXCVAR_GET(fm4_renderer_anisotropic_filtering));
  // A sequence recorded on the key: as the scene has it then. One set up at the start: the setting (not OFF = on).
  const bool live_blur = fm4::motion_blur::Drawn(
      MotionBlurChoice(), fm4::motion_blur::SceneOf(fm4::gpu::GameWorldMode(), 0, fm4::gpu::GaragePhotoCameraRan(250)));
  info += fmt::format("motion_blur={}\n",
                      (request.starts_with("key") ? live_blur : MotionBlurChoice() != fm4::motion_blur::Choice::kOff) ? 1 : 0);
  // PRE-RACE VIGNETTE OFF removes it in the pre-race scene only.
  info += fmt::format("vignette={}\n",
                      !REXCVAR_GET(fm4_prerace_vignette) && PreRaceWorldMode(fm4::gpu::GameWorldMode())
                          ? 0
                          : 1);
  // REAL WHEELS also changes what the game draws (game\wheel_blur.cpp keeps the 3D rims); it
  // applies in races and replays only.
  info += fmt::format("real_wheels={}\n",
                      REXCVAR_GET(fm4_real_wheels) && fm4::gpu::GameHasRaceWorld() ? 1 : 0);
  info += fmt::format("answer_occlusion_queries={}\n",
                      REXCVAR_GET(fm4_renderer_answer_occlusion_queries) ? 1 : 0);
  const renderer::exec::HdrOutput hdr = HdrOutputNow();
  info += fmt::format("hdr={}\nhdr_paper_white={}\nhdr_peak={}\nhdr_knee={}\n", hdr.enabled ? 1 : 0,
                      hdr.paper_white_nits, hdr.peak_nits, hdr.knee);
  info += fmt::format("vsync={}\n", rex::cvar::GetFlagByName("d3d12_present_vsync"));
  info += fmt::format("fullscreen={}\nfullscreen_mode={}\nwindow={}x{}\n",
                      rex::cvar::GetFlagByName("fullscreen"),
                      rex::cvar::GetFlagByName("fullscreen_mode"),
                      rex::cvar::GetFlagByName("window_width"),
                      rex::cvar::GetFlagByName("window_height"));
  info += fmt::format("aspect_ratio={}\n", rex::cvar::GetFlagByName("fm4_aspect_ratio"));
  info += fmt::format("perf_overlay={}\n", rex::cvar::GetFlagByName("fm4_perf_overlay"));
  std::string hud;
  for (const renderer::exec::HudShader& s : HudShaders()) {
    hud += fmt::format("{}{:016X}:{}:{}:{}", hud.empty() ? "" : ",", s.hash, int(s.placement),
                       s.full_width_stretches ? 1 : 0, s.texcoords_c20 ? 1 : 0);
  }
  info += "hud_shaders=" + hud + "\n";
  info += fmt::format("live_images_every={}\n", images_every);
  return info;
}

#if FM4EVER_DEV_TOOLS
// Shift+F10 (fm4_renderer_sequence_on_key): a few seconds recorded as a frame sequence,
// so a moving problem - pop-in, flicker, a stutter - can be stepped through offline (fpk
// bench). The key is read by a window input listener above the SDK's key binds, which
// match the key alone and would take it for F10 (bind_frame_capture). Shift+F10 is
// Windows' context-menu shortcut, but SDL handles WM_KEYDOWN / WM_SYSKEYDOWN itself
// without passing them on (SDL_windowsevents.c), so no WM_CONTEXTMENU or menu mode
// follows; Shift alone drives nothing (the keyboard pad's binds match their modifiers
// exactly, mnk_input_driver.cpp). The press (UI thread) is taken at the next swap
// (SequenceKey); nothing runs at the swaps while no key is pressed but that flag's check.
std::atomic<bool> g_sequence_requested{false};
constexpr size_t kSequenceKeyZOrder = 1;
// What a sequence may leave free on its drive (the player is short on disk); and its size as
// estimated before it starts, from the recordings so far: the first
// frame ~130 MB, then ~4 MB a frame with the scene single-sample (an upscaler on), ~9 MB with the
// game's 4x MSAA - the estimate takes a little more.
constexpr uint64_t kSequenceMinFree = 5ull << 30;
constexpr uint64_t kSequenceFirstBytes = 160ull << 20, kSequenceFrameBytes = 10ull << 20;

class SequenceKeyListener final : public rex::ui::WindowInputListener {
 public:
  void OnKeyDown(rex::ui::KeyEvent& e) override {
    if (!Matches(e)) return;
    e.set_handled(true);  // not F10's frame as well
    if (!e.prev_state()) g_sequence_requested.store(true, std::memory_order_relaxed);
  }
  void OnKeyUp(rex::ui::KeyEvent& e) override {
    if (Matches(e)) e.set_handled(true);
  }

 private:
  static bool Matches(const rex::ui::KeyEvent& e) {
    if (!e.is_shift_pressed() || e.is_ctrl_pressed() || e.is_alt_pressed()) return false;
    const std::string key = rex::cvar::GetFlagByName("bind_frame_capture");  // none without F10
    return e.virtual_key() == rex::ui::ParseVirtualKey(key.empty() ? "F10" : key);
  }
};
SequenceKeyListener g_sequence_key_listener;

class SequenceKey : public rex::system::IGpuObserver {
 public:
  SequenceKey(renderer::capture::FrameRecorder* recorder, std::filesystem::path logs)
      : recorder_(recorder),
        logs_(std::move(logs.make_preferred())),  // log_file's '/' as '\'
        debug_frame_(uint64_t(std::max(0, REXCVAR_GET(fm4_debug_sequence_frame)))) {}
  void OnSwap(const rex::system::GpuSwapInfo&) override {
    bool start = g_sequence_requested.exchange(false, std::memory_order_relaxed);
    if (debug_frame_ && recorder_->frames() == debug_frame_) {
      REXLOG_INFO("[sequence] fm4_debug_sequence_frame: the key at frame {}", debug_frame_);
      start = true;
    }
    if (start) Start();
  }

 private:
  void Start() {
    if (recorder_->SequenceBusy()) {
      REXLOG_INFO("[sequence] Shift+F10: a sequence is still being recorded or written; not started");
      return;
    }
    const double measured = GameFrameRate();
    const double fps = measured >= 1.0 ? measured : 60.0;
    const double seconds = std::clamp(REXCVAR_GET(fm4_renderer_sequence_seconds), 0.05, 60.0);
    const uint32_t cap = uint32_t(std::max(1, REXCVAR_GET(fm4_renderer_sequence_max_frames)));
    const uint32_t count = uint32_t(std::clamp<double>(std::round(seconds * fps), 1.0, double(cap)));
    const uint64_t first = recorder_->frames() + 2;
    const std::filesystem::path directory = logs_ / ("seq-" + std::to_string(first));
    const uint64_t estimate = kSequenceFirstBytes + uint64_t(count) * kSequenceFrameBytes;
    std::error_code ec;
    std::filesystem::create_directories(logs_, ec);
    const std::filesystem::space_info space = std::filesystem::space(logs_, ec);
    const double gb = 1024.0 * 1024.0 * 1024.0;
    if (ec || space.available < estimate + kSequenceMinFree) {
      REXLOG_WARN("[sequence] Shift+F10: not recorded - {} frames take up to {:.1f} GB, and the "
                  "drive of {} {} (at least {:.0f} GB must stay free)",
                  count, estimate / gb, fm4::PathText(logs_),
                  ec ? "could not be checked" : fmt::format("has {:.1f} GB free", space.available / gb),
                  kSequenceMinFree / gb);
      return;
    }
    const std::string request = fmt::format("key,{},{}", count, fm4::PathText(directory));
    if (!recorder_->RequestSequence(first, count, directory, SequenceInfo(request, 0))) {
      REXLOG_WARN("[sequence] Shift+F10: the recorder did not take the sequence");
      return;
    }
    // The spot and camera it starts at (game\panorama.h), as F10's frame-<N>.spot.json.
    std::filesystem::create_directories(directory, ec);
    fm4::panorama::WriteSpot(directory / ("frame-" + std::to_string(first) + ".fpk"), first);





    REXLOG_INFO("[sequence] Shift+F10: recording {} frames ({:.1f} s at {:.0f} frames/s{}) from "
                "frame {} into {}: up to {:.1f} GB, {:.1f} GB free",
                count, count / fps, fps, measured >= 1.0 ? "" : ", not measured yet", first,
                fm4::PathText(directory), estimate / gb, space.available / gb);
  }

  renderer::capture::FrameRecorder* recorder_;
  std::filesystem::path logs_;
  uint64_t debug_frame_;
};
#endif

renderer::live::ShadowRenderer* InstallShadowRenderer(rex::system::IGraphicsSystem* graphics,
                                                      rex::memory::Memory* memory) {
  renderer::live::ShadowRenderer::Options options;
  options.memory = memory;
  options.chain = REXCVAR_GET(fm4_renderer_shadow_chain);
  options.compare_every_frames = uint32_t(std::max(0, REXCVAR_GET(fm4_renderer_shadow_compare_frames)));
  options.report_every_frames = uint32_t(std::max(0, REXCVAR_GET(fm4_renderer_report_frames)));
  // The split command thread: on Linux the recording thread alone on a core of its own (on the Steam
  // Deck the faster placement); on Windows placed by the system.
#if defined(__linux__)
  options.split_recording = REXCVAR_GET(fm4_split_command_thread) ? 2 : 0;
#else
  options.split_recording = REXCVAR_GET(fm4_split_command_thread) ? 1 : 0;
#endif
#if FM4EVER_DEV_TOOLS
  options.hitch_ms = std::max(0, REXCVAR_GET(fm4_hitch_report_ms));
#if FM4EVER_LOGGING_BUILD
  // And every frame's times beside the log, a set per session: the command thread's and the GPU's
  // (the pass CSV), the game's own threads' (game\frame_probe.h), and on Linux the Steam Deck's
  // clocks and power ten times a second.
  {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char stamp[32] = {};
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
    const std::string base =
        fm4::PathText(fm4::install_paths::LogsDir(REXCVAR_GET(log_file)) / (std::string("fm4-frames-") + stamp));
    options.pass_csv = base + "-pass.csv";
    fm4::game::probe::LogTo(base);
    REXLOG_INFO("[fm4ever] LOGGING TEST BUILD: frames over {} ms are logged as [hitch] lines, every prune of "
                "the renderer's tables with its time, and every frame's times and the device's clocks into "
                "{}-pass.csv, -game.csv and -clocks.csv",
                int(options.hitch_ms), base);
#if FM4EVER_LOGGING_SPLIT
    // The command thread split in two, the recording thread alone on a core.
    options.split_recording = 2;
    options.split_csv = base + "-split.csv";
    REXLOG_INFO("[fm4ever] LOGGING TEST BUILD with the command thread split in two: both threads' "
                "times into {}-split.csv",
                base);
#endif
  }
#endif
#endif
  options.image_frame = uint64_t(std::max(0, REXCVAR_GET(fm4_renderer_shadow_image_frame)));
  options.image_every_frames = uint32_t(std::max(0, REXCVAR_GET(fm4_renderer_shadow_image_every)));
  options.image_every_first =
      uint64_t(std::max(0, REXCVAR_GET(fm4_renderer_shadow_image_every_first)));
  options.image_below_psnr = REXCVAR_GET(fm4_renderer_shadow_image_below);
  options.check_resolves = REXCVAR_GET(fm4_renderer_shadow_check_resolves);
  options.answer_occlusion_queries = REXCVAR_GET(fm4_renderer_answer_occlusion_queries);
  options.anisotropy = uint32_t(std::max(0, REXCVAR_GET(fm4_renderer_anisotropic_filtering)));
  options.motion_blur_here = [] { return MotionBlurHere(); };
  options.vignette = REXCVAR_GET(fm4_prerace_vignette);
  // The pre-race shots (world modes 0 and 1, PreRaceWorldMode), by the frame the GPU
  // executes (game\aspect.h FrameWorldMode).
  options.vignette_here = [] { return PreRaceWorldMode(fm4::aspect::FrameWorldMode()); };
  const fm4::settings::RenderScale render_scale =
      fm4::settings::RenderScaleFor(ScaleSetting(REXCVAR_GET(fm4_renderer_upscaler) != 0));
  options.resolution_scale.x = render_scale.x;
  options.resolution_scale.y = render_scale.y;
  g_requested_scale.store(PackedScale(render_scale), std::memory_order_relaxed);
  options.resolution_scale.replicate = REXCVAR_GET(fm4_renderer_resolution_scale_replicate);
  // BASE RESOLUTION's steps at the screen's shape are rational rasters.
  options.resolution_scale.rational_rasters = fm4::settings::ExactScales();
  // The end-user build makes no folder for them (DIAGNOSTIC LOG OFF writes nothing).
  options.image_directory = fm4::install_paths::LogsDir(REXCVAR_GET(log_file), FM4EVER_DEV_TOOLS);
  // The pipeline store lives under the install's cache folder as Fm4App resolved it (cache_root when
  // set, else the install's own: an install FM4Ever Setup made leaves cache_root empty, and the
  // store was off there): without one, pipelines are built when first drawn.
  if (REXCVAR_GET(fm4_renderer_pipeline_cache)) {
    const std::filesystem::path& cache_root = fm4::install_paths::CacheRoot();
    if (!cache_root.empty() && !REXCVAR_GET(fm4_renderer_pipeline_store).empty()) {
      options.pipeline_store = std::filesystem::path(cache_root) / "native" /
                               REXCVAR_GET(fm4_renderer_pipeline_store);
    } else {
      REXLOG_WARN("[fm4] fm4_renderer_pipeline_cache needs cache_root in the config; pipelines "
                  "are built when first drawn");
    }
  }
  options.pipeline_threads = REXCVAR_GET(fm4_renderer_pipeline_threads);
  // The key list shipped in bin\: the pipelines other
  // sessions drew, built as soon as the game creates their shaders (gpu\shader_loads.h). The
  // pipeline cache logs whether it was read, and from where ("[pipelines] key list").
  if (REXCVAR_GET(fm4_renderer_pipeline_cache)) {
    options.pipeline_key_list = fm4setup::BinFolder(rex::filesystem::GetExecutableFolder()) / kPipelineKeyList;
#if FM4EVER_DEV_TOOLS
    const std::string key_list = REXCVAR_GET(fm4_debug_pipeline_key_list);
    if (key_list == "none") {
      options.pipeline_key_list.clear();
    } else if (!key_list.empty()) {
      options.pipeline_key_list = std::filesystem::path(key_list);
    }
    options.pipeline_cover_first = REXCVAR_GET(fm4_debug_pipeline_order) != "queue";
#endif
    options.take_shader_loads = [](std::vector<renderer::exec::ShaderLoad>& loads) {
      fm4::gpu::shader_loads::Take(loads);
    };
    // The list holds the keys of every setting its sessions used (MSAA 1x / 2x / 4x, motion vector
    // variants of the upscalers); the ones these settings draw are built first.
    options.likely_pipelines = [] {
      return std::pair<uint32_t, bool>(fm4::game::SceneSampleCounts(),
                                       REXCVAR_GET(fm4_renderer_upscaler) != 0);
    };
  }
  options.deferred_recording = REXCVAR_GET(fm4_renderer_deferred_recording);
  options.video_writeback = REXCVAR_GET(fm4_renderer_video_writeback);
  options.writeback_no_stall = REXCVAR_GET(fm4_renderer_writeback_no_stall);
  options.frames_ahead = uint32_t(REXCVAR_GET(fm4_renderer_frames_ahead));
  options.render_target_idle_seconds = uint32_t(REXCVAR_GET(fm4_renderer_rt_idle_seconds));
  options.load_scratch_growth = REXCVAR_GET(fm4_renderer_load_scratch_growth);
  options.swap_period_ms = [] {
    return REXCVAR_GET(fm4_frame_pacing_even) ? fm4::game::GameLoopFramePeriodMs() : 0.0;
  };
  options.real_wheels = REXCVAR_GET(fm4_real_wheels);
  options.real_wheels_here = [] { return fm4::gpu::GameHasRaceWorld(); };  // races and replays



  options.upscaler = uint32_t(std::clamp(REXCVAR_GET(fm4_renderer_upscaler), 0, 2));
  options.fsr_version = REXCVAR_GET(fm4_renderer_fsr_version);
  options.fsr_sharpness = FsrSharpness(REXCVAR_GET(fm4_renderer_fsr_sharpness));
  const fm4::settings::RenderScale scene_raster = fm4::settings::SceneRasterFor(
      fm4::settings::SceneSetting(), render_scale);
  options.upscale_raster_x = scene_raster.x;
  options.upscale_raster_y = scene_raster.y;
  g_requested_scene_raster.store(PackedScale(scene_raster), std::memory_order_relaxed);
  // The player's own DLSS runtime: the data root's dlss\ unless fm4_dlss_dir says
  // otherwise; NGX's logs with FM4ever's (not created here: the end-user build without a log writes none).
  options.dlss_folder = fm4setup::DlssFolder(rex::filesystem::GetExecutableFolder(), REXCVAR_GET(fm4_dlss_dir));
  options.dlss_exe_fallback = REXCVAR_GET(fm4_dlss_dir).empty();  // a folder named by hand: that one only
  options.ngx_logs = fm4::install_paths::LogsDir(REXCVAR_GET(log_file), false);
  // UPSCALING offers DLSS on a GeForce RTX with the player's own nvngx_dlss.dll,
  // told once the renderer's probe knows (from its own thread unless DLSS is in use).
  options.dlss_info = [](const renderer::exec::DlssInfo& info) {
    fm4::settings::SetDlss(info.available, info.version);
#if FM4_HAS_STREAMLINE
    fm4::framegen::SetDlssAvailable(info.available);  // frame generation follows DLSS
#endif
  };
  options.frame_cut = [] { return fm4::camera_cuts::FrameIsCut(); };
  options.game_present_interval = [] { return fm4::gpu::GamePresentInterval(); };
  options.game_requested_interval = [] { return fm4::gpu::GameRequestedPresentInterval(); };
  options.game_frame_steps = [] { return fm4::gpu::GameFrameSteps(); };
  if (REXCVAR_GET(fm4_renderer_trace_cpu_reads)) {
    if (CpuReadTrace* trace = CpuReadTrace::Install(memory)) {
      options.on_writeback = [trace](uint32_t address, uint32_t length, uint64_t frame,
                                     bool delayed) {
        trace->OnWriteback(address, length, frame, delayed);
      };
      options.on_swap = [trace](uint64_t frame) { trace->OnSwap(frame); };
    }
  }
  // What each frame cost: the performance overlay's GPU / CPU, and the benchmark's
  // recorder while it records.
  options.on_frame_stats = [](const renderer::live::ShadowRenderer::FrameStats& s) {
    NotePerfOverlayFrameCost(s.gpu_ms, s.cpu_ms);
    fm4::first_run::OnFrame(s.gpu_ms);  // A new install's opening race measured
    fm4::display_pacing::NoteGpuFrame(s.gpu_ms);  // How early VSYNC ON's frames arrive
    fm4::game::probe::GpuFrame(s.frame);  // The game's threads per frame (dev build)
    // The [stutter] line for a late frame, every build.
    fm4::stutter::Frame frame;
    frame.frame = s.frame;
    frame.wall_ms = s.wall_ms;
    frame.cpu_ms = s.cpu_ms;
    frame.gpu_wait_ms = s.gpu_wait_ms;
    frame.pipelines_built = s.pipelines_built;
    frame.pipeline_waits = s.pipeline_waits;
    frame.readback_waits = s.readback_waits;
    frame.touch_waits = s.touch_waits;
    frame.touch_wait_ms = s.touch_wait_ms;
    frame.textures_new = s.textures_new;
    frame.texture_create_ms = s.texture_create_ms;
    frame.gpu_ms = s.gpu_ms;
    fm4::stutter::OnFrame(frame);
    if (!fm4::benchmark::Recording()) return;
    fm4::benchmark::OnFrameCost(
        {s.wall_ms, s.cpu_ms, s.record_ms, s.submit_ms, s.gpu_ms, s.draws});
  };
  // Ultrawide: frames whose 3D views the guest rendered widened (squeezed) are shown that much
  // wider (fm4\src\game\aspect.cpp).
  options.display_aspect_factor = [] { return fm4::aspect::FrameFactor(); };
  options.side_visibility = [] { return fm4::aspect::SideVisibility(); };
  options.on_frame_presented = [] {
    fm4::aspect::OnGpuSwap();
    CheckDisplayScale();
  };
  // The HUD's vertex shaders (HudShaders, with what each is).
  options.hud_shaders = HudShaders();
  options.hud_area = [] { return fm4::aspect::HudArea(); };
  // Frame sequence recording (the key's): what each frame was drawn with
  // goes to the recorder, and some frames' presented images into the sequence's folder. Unset
  // without either.
  if (g_sequence || SequenceKeyOn()) {
    options.on_sequence_frame = [](const renderer::ir::SequenceFrame& f) {
      if (g_sequence_recorder && g_sequence_recorder->SequenceFrameNow()) {
        g_sequence_recorder->NoteSequenceFrame(f);






      }
    };
    if (g_sequence && g_sequence->images_every > 0) {
      options.sequence_image = [every = uint64_t(g_sequence->images_every)](uint64_t frame) {
        return g_sequence_recorder && g_sequence_recorder->SequenceHas(frame) &&
               (frame - g_sequence_recorder->sequence_first()) % every == 0;
      };
      options.sequence_image_directory = g_sequence->directory;
    }
  }
  options.wide_art = LoadWideArt();
  options.title_aspect_factor = [] { return fm4::aspect::TitleFactor(); };  options.menu_scene = [] { return fm4::aspect::FrameIsMenuScene(); };
  options.on_menu_picture = [](bool picture) { fm4::aspect::OnMenuPicture(picture); };
  options.on_loading_layout = [](bool layout) { fm4::aspect::OnLoadingLayout(layout); };
  options.paint_scene = [] { return fm4::aspect::FrameIsPaintScene(); };
  // The paint room's room change (game\paint_room.cpp): the scene held over the load.
  options.scene_hold = [] {
    const fm4::paint_room::HoldRequest r = fm4::paint_room::SceneHold();
    renderer::exec::SceneHoldRequest request;
    request.hold = r.hold;
    request.measure = r.measure;
    request.fade_seconds = r.fade_seconds;
    request.prepare = r.prepare;
    return request;
  };
  options.on_scene_hold = [](const renderer::exec::SceneHoldReport& report) {
    fm4::paint_room::OnSceneHold(report.pictures, report.measured ? report.cells : nullptr);
  };
  // The performance overlay (fm4_perf_overlay; frame_timing.cpp counted this swap already).
  options.overlay_text = [](std::vector<std::string>* lines) { return PerfOverlayLines(lines); };
  // The blurred backdrop of the in-game guide (app\guide.h) and of the KEY BINDINGS screen
  // (app\keybind_dialog.h, no darkening: the screen draws its own scrim). The guide's
  // reach and darkening while it is in (over the screen too), at the stronger of the two.
  options.backdrop = [] {
    const fm4::guide::Backdrop g = fm4::guide::BackdropNow();
    const fm4::keybind_dialog::Backdrop k = fm4::keybind_dialog::BackdropNow();
    renderer::live::ShadowRenderer::Options::Backdrop r;
    if (g.strength > 0.0f || k.strength <= 0.0f) {
      r.strength = std::max(g.strength, k.strength);
      r.radius = g.radius;
      r.dim = g.dim;
    } else {
      r.strength = k.strength;
      r.radius = k.radius;
      r.dim = 0.0f;
    }
    return r;
  };
  options.on_backdrop = [](float strength) {
    fm4::guide::BackdropShown(strength);
    fm4::keybind_dialog::BackdropShown(strength);
  };
  // It keeps to the window's corner in 16:9 scenes too; stretched frames (no bars)
  // have it there already.
  options.output_aspect = [] {
    return REXCVAR_GET(present_letterbox) ? fm4::settings::OutputAspect() : 0.0f;
  };
  // HDR output (PC DISPLAY > HDR): on with fm4_hdr on an HDR display with HDR on - on
  // Vulkan where the presenter's surface offers an HDR10 swap chain, its answer passed on here first
  // (gpu\hdr_display.cpp); the presenter's own overlays (notifications) at the same paper
  // white, and the HDR metadata (Vulkan) from the peak and the paper white.
  options.hdr_output = [graphics] {
    rex::ui::Presenter* presenter = graphics->presenter();
    if (presenter && g_renderer_on_vulkan.load(std::memory_order_relaxed)) {
      // The display query saw Windows HDR or the display change: the presenter asks its surface
      // again at its next paint (the window's events ask for that as well).
      if (TakeVulkanSurfaceRecheck()) presenter->RequestSurfaceHdr10Recheck();
      using SurfaceHdr10 = rex::ui::Presenter::SurfaceHdr10;
      const SurfaceHdr10 surface = presenter->surface_hdr10();
      NoteVulkanSurfaceHdr10(surface == SurfaceHdr10::kYes ? 1 : surface == SurfaceHdr10::kNo ? 0 : -1);
    }
    const renderer::exec::HdrOutput hdr = HdrOutputNow();
    if (presenter) {
      presenter->SetHdr10UiWhiteNits(hdr.paper_white_nits);
      presenter->SetHdr10ContentNits(hdr.peak_nits, hdr.paper_white_nits);
    }
    return hdr;
  };
  // Frame generation in races (PC GRAPHICS > FRAME GENERATION; gpu\framegen.h): its
  // inputs made while it is on the swap chain, each frame known by its game step (the latency
  // markers' frame too).
  options.frame_id = [] { return uint64_t(fm4::gpu::GameStepOfGpuFrame()); };
#if FM4_HAS_STREAMLINE
  options.frame_generation = [] { return fm4::framegen::InputsWanted(); };
  options.on_frame_generation_inputs = [](const renderer::exec::FrameGenInputs& inputs,
                                          uint64_t frame_id) {
    fm4::framegen::SetInputs(inputs, frame_id);
  };
  // Where it runs (the benchmark's replay too): a race's world - races,
  // replays (the benchmark's included), the pre-race scenes and the results - but not photo mode,
  // whose picture builds up from many frames of one still camera, nor the menus (no world).
  options.frame_generation_here = [] {
    const int32_t mode = fm4::gpu::GameWorldMode();
    return mode >= 0 && mode != 5;
  };
  options.frame_generation_shown = [] { return fm4::framegen::ShownFrameRate() > 0.0; };
#endif
  options.present_image_frame =
      uint64_t(std::max(0, REXCVAR_GET(fm4_renderer_present_image_frame)));
  options.present_image_every = uint32_t(std::max(0, REXCVAR_GET(fm4_renderer_present_image_every)));
  options.present_image_first = uint64_t(std::max(0, REXCVAR_GET(fm4_renderer_present_image_first)));
  options.capture_presented = PresenterCapture(graphics);
  options.screenshot = SaveScreenshot;
  options.debug_fail_frame = uint64_t(std::max(0, REXCVAR_GET(fm4_debug_renderer_fail_frame)));
  options.debug_remove_device_frame = uint64_t(std::max(0, REXCVAR_GET(fm4_debug_remove_device_frame)));
  // A lost device cannot be recovered from: the SDK's backend shares it and ends the process
  // without a word right after (measured with fm4_debug_remove_device_frame). End it ourselves,
  // with a crash report and a message (none for the scripted test).
  options.on_device_removed = [](const std::string& report) {
    const bool test = REXCVAR_GET(fm4_debug_remove_device_frame) > 0;
    const bool vulkan = g_renderer_on_vulkan.load(std::memory_order_relaxed);
    fm4::crash_handler::Fatal(
        vulkan ? "the Vulkan device was lost" : "the Direct3D 12 device was lost", report,
        L"The graphics driver stopped responding, so Forza Motorsport 4 has to close.\n\n"
#if FM4EVER_DEV_TOOLS
        L"Your progress up to the last save is kept. A report (fm4-crash-<date>.txt) was saved in "
        L"the logs folder; updating the graphics driver may help if this happens again.",
#else
        L"Your progress up to the last save is kept. Updating the graphics driver may help if "
        L"this happens again. With Options > DIAGNOSTICS > DIAGNOSTIC LOG on, the log in the "
        L"logs folder says what happened.",
#endif
        vulkan ? 0xFFFFFFFCu /* VK_ERROR_DEVICE_LOST */ : 0x887A0005u /* DXGI_ERROR_DEVICE_REMOVED */, test);
  };
  if (REXCVAR_GET(fm4_renderer_present)) {
    // Presenting through the SDK's presenter needs its Direct3D 12 device and queue - or, on its
    // Vulkan backend (gpu_backend "vulkan"), its Vulkan device and queue.
    bool shared = false;
#if defined(_WIN32)
    auto* provider = dynamic_cast<rex::ui::d3d12::D3D12Provider*>(graphics->provider());
    shared = provider && provider->GetDevice() && provider->GetDirectQueue();
    if (shared) {
      options.shared_device = provider->GetDevice();
      options.shared_queue = provider->GetDirectQueue();
    }
#endif
#if FM4_RENDERER_HAS_VULKAN
    auto* vulkan = dynamic_cast<rex::ui::vulkan::VulkanProvider*>(graphics->provider());
    if (!shared && vulkan && vulkan->vulkan_device()) {
      const rex::ui::vulkan::VulkanDevice& device = *vulkan->vulkan_device();
      const uint32_t family = device.queue_family_graphics_compute();
      rex::ui::vulkan::VulkanDevice::Queue& queue = *device.queue_families()[family].queues[0];
      renderer::vulkan::SharedDevice& s = options.vulkan_shared;
      s.instance = device.vulkan_instance()->instance();
      s.physical_device = device.physical_device();
      s.device = device.device();
      s.queue_family = family;
      s.queue = queue.queue;
      s.queue_mutex = &queue.mutex;
      // A transfer-only family's queue, where the SDK made one (vulkan_enable_all_features): the
      // renderer's reads of write-back copies go there.
      for (uint32_t i = 0; i < device.queue_families().size(); ++i) {
        const rex::ui::vulkan::VulkanDevice::QueueFamily& f = device.queue_families()[i];
        if ((f.queue_flags & VK_QUEUE_TRANSFER_BIT) && !(f.queue_flags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) &&
            !f.queues.empty()) {
          s.transfer_family = i;
          s.transfer_queue = f.queues[0]->queue;
          s.transfer_mutex = &f.queues[0]->mutex;
          break;
        }
      }
      s.all_features = rex::cvar::GetFlagByName("vulkan_enable_all_features") == "true";
      const rex::ui::vulkan::VulkanDevice::Extensions& e = device.extensions();
      for (const auto& [on, name] : {std::pair{e.ext_EXT_robustness2, "VK_EXT_robustness2"},
                                     std::pair{e.ext_EXT_custom_border_color, "VK_EXT_custom_border_color"},
                                     std::pair{e.ext_EXT_shader_stencil_export, "VK_EXT_shader_stencil_export"},
                                     std::pair{e.ext_EXT_conditional_rendering, "VK_EXT_conditional_rendering"},
                                     std::pair{e.ext_EXT_sample_locations, "VK_EXT_sample_locations"},
                                     std::pair{e.ext_EXT_depth_bias_control, "VK_EXT_depth_bias_control"},
                                     // Only while FM4_VULKAN_PIPELINE_STATS is set (a test aid).
                                     std::pair{e.ext_KHR_pipeline_executable_properties,
                                               "VK_KHR_pipeline_executable_properties"},
                                     // Where the device has it (the renderer's wrap, unless FM4_VULKAN_WRAP_PS says otherwise).
                                     std::pair{e.ext_KHR_fragment_shader_barycentric,
                                               "VK_KHR_fragment_shader_barycentric"}}) {
        if (on) s.extensions.push_back(name);
      }
      // The renderer's own, through the SDK (PrepareVulkanDlss: NGX's for DLSS).
      for (const std::string& name : device.host_extensions()) {
        if (std::find(s.extensions.begin(), s.extensions.end(), name) == s.extensions.end()) s.extensions.push_back(name);
      }
      s.stencil_export = REXCVAR_GET(fm4_vulkan_stencil_export);
      shared = true;
      g_renderer_on_vulkan.store(true, std::memory_order_relaxed);
      // HDR through its presenter where the surface offers HDR10 (had it off).
      SetHdrPresenterVulkan(true);
    }
#endif
    if (shared) {
      options.present = true;
      options.authoritative = REXCVAR_GET(fm4_renderer_authoritative);
      // The GPU plugin's cvar (defined in its DLL): looked up by name.
      const std::string readback = rex::cvar::GetFlagByName("readback_resolve");
      using Readback = renderer::live::ShadowRenderer::Options::Readback;
      options.readback = readback == "full"   ? Readback::kFull
                         : readback == "none" ? Readback::kNone
                                              : Readback::kDelayed;
      options.debug_swap_red_blue = REXCVAR_GET(fm4_renderer_present_debug_swap_red_blue);
    } else {
#if FM4_RENDERER_HAS_VULKAN
      REXLOG_ERROR("[fm4] native presentation needs the Direct3D 12 or the Vulkan backend; Xenos presents");
#else
      REXLOG_ERROR("[fm4] native presentation needs the Direct3D 12 backend; Xenos presents");
#endif
    }
  }
  // Called by the graphics system until it is destroyed: lives until static destruction.
  static std::unique_ptr<renderer::live::ShadowRenderer> shadow;
  shadow = std::make_unique<renderer::live::ShadowRenderer>(options);
  if (!shadow->Initialize()) {
    REXLOG_ERROR("[fm4] shadow renderer: initialization failed");
    shadow.reset();
    return nullptr;
  }
  // The game's shader creations, from now on (it creates its front end's at boot).
  if (shadow->WantsShaderLoads()) fm4::gpu::shader_loads::Enable();
  if (!graphics->AddObserver(shadow.get())) {
    REXLOG_ERROR("[fm4] shadow renderer: the GPU plugin does not support observers");
    return nullptr;
  }
  // The enhancements change live (My Profile > Options > PC GRAPHICS sets these cvars); the
  // renderer applies them between frames. Callbacks run on the setter's thread: only hand over.
  renderer::live::ShadowRenderer* live = shadow.get();
  g_live.store(live, std::memory_order_release);
  if (const std::string script = REXCVAR_GET(fm4_test_settings_script); !script.empty()) {
    std::thread([script] {
      const auto start = std::chrono::steady_clock::now();
      size_t at = 0;
      while (at < script.size()) {
        size_t end = script.find(',', at);
        if (end == std::string::npos) end = script.size();
        const std::string entry = script.substr(at, end - at);
        at = end + 1;
        const size_t colon = entry.find(':'), equals = entry.find('=');
        if (colon == std::string::npos || equals == std::string::npos || equals < colon) continue;
        std::this_thread::sleep_until(start + std::chrono::milliseconds(
                                                  int64_t(std::atof(entry.substr(0, colon).c_str()) * 1000)));
        const std::string name = entry.substr(colon + 1, equals - colon - 1);
        const std::string value = entry.substr(equals + 1);
        REXLOG_INFO("[test] {} = {}", name, value);
        rex::cvar::SetFlagByName(name, value);
      }
    }).detach();
  }
  // UPSCALING offers the FSR versions this GPU can run.
  std::vector<std::string> fsr_versions;
  for (const renderer::exec::FsrVersion& v : live->fsr_versions()) fsr_versions.push_back(v.name);
  fm4::settings::SetFsrVersions(std::move(fsr_versions));
  // (DLSS: options.dlss_info.)
  auto to_int = [](std::string_view value) {
    int result = 0;
    std::from_chars(value.data(), value.data() + value.size(), result);
    return result;
  };
  rex::cvar::RegisterChangeCallback(
      "fm4_renderer_anisotropic_filtering", [live, to_int](std::string_view, std::string_view value) {
        live->RequestAnisotropy(uint32_t(std::clamp(to_int(value), 0, 16)));
      });
  rex::cvar::RegisterChangeCallback(
      "fm4_real_wheels", [live](std::string_view, std::string_view value) {
        live->RequestRealWheels(value == "true" || value == "1");
      });
  g_motion_blur.store(int(fm4::motion_blur::ChoiceOf(REXCVAR_GET(fm4_motion_blur))), std::memory_order_relaxed);
  rex::cvar::RegisterChangeCallback("fm4_motion_blur", [](std::string_view, std::string_view value) {
    g_motion_blur.store(int(fm4::motion_blur::ChoiceOf(value)), std::memory_order_relaxed);
  });
  rex::cvar::RegisterChangeCallback(
      "fm4_prerace_vignette", [live](std::string_view, std::string_view value) {
        live->RequestVignette(value == "true" || value == "1");
      });
  rex::cvar::RegisterChangeCallback(
      "fm4_renderer_upscaler", [live, to_int](std::string_view, std::string_view value) {
        const bool fsr = to_int(value) != 0;  // FSR or DLSS
        live->RequestUpscaler(uint32_t(std::clamp(to_int(value), 0, 2)));
        // The display's scale with FSR on, the INTERNAL RESOLUTION setting without.
        const fm4::settings::RenderScale scale = fm4::settings::RenderScaleFor(ScaleSetting(fsr));
        g_requested_scale.store(PackedScale(scale), std::memory_order_relaxed);
        live->RequestResolutionScale(scale.x, scale.y);
      });
  rex::cvar::RegisterChangeCallback(
      "fm4_renderer_fsr_version", [live](std::string_view, std::string_view value) {
        live->RequestFsrVersion(std::string(value));
      });
  rex::cvar::RegisterChangeCallback(
      "fm4_renderer_fsr_sharpness", [live, to_int](std::string_view, std::string_view value) {
        live->RequestFsrSharpness(FsrSharpness(to_int(value)));
      });
  rex::cvar::RegisterChangeCallback(
      "fm4_renderer_fsr_scene_scale", [live, to_int](std::string_view, std::string_view value) {
        // (With the exact scales it counts only while fm4_renderer_base_resolution was never chosen.)
        if (fm4::settings::ExactScales() && REXCVAR_GET(fm4_renderer_base_resolution) >= 0) return;
        const fm4::settings::RenderScale raster = fm4::settings::SceneRasterFor(
            fm4::settings::ExactScales() ? fm4::settings::SceneSetting() : std::clamp(to_int(value), 0, 3),
            RequestedScale());
        g_requested_scene_raster.store(PackedScale(raster), std::memory_order_relaxed);
        live->RequestUpscaleRaster(raster.x, raster.y);
      });
  rex::cvar::RegisterChangeCallback(
      "fm4_renderer_base_resolution", [live, to_int](std::string_view, std::string_view value) {
        // BASE RESOLUTION with the exact scales; without them it waits.
        if (!fm4::settings::ExactScales()) return;
        const int step = to_int(value);
        const fm4::settings::RenderScale raster = fm4::settings::SceneRasterFor(
            step >= 0 ? std::min(step, 5) : fm4::settings::SceneSetting(), RequestedScale());
        g_requested_scene_raster.store(PackedScale(raster), std::memory_order_relaxed);
        live->RequestUpscaleRaster(raster.x, raster.y);
      });
  rex::cvar::RegisterChangeCallback(
      "fm4_renderer_resolution_scale", [live, to_int](std::string_view, std::string_view value) {
        if (REXCVAR_GET(fm4_renderer_upscaler) != 0) return;  // FSR: the display's (ScaleSetting)
        const fm4::settings::RenderScale scale = fm4::settings::RenderScaleFor(to_int(value));
        g_requested_scale.store(PackedScale(scale), std::memory_order_relaxed);
        live->RequestResolutionScale(scale.x, scale.y);
      });
  return shadow.get();
}

}  // namespace

void InstallShadowCapture(rex::system::IGraphicsSystem* graphics, rex::memory::Memory* memory,
                          rex::ui::Window* window) {
#if !defined(_WIN32)
  // The Linux build has FSR (3.1, the Vulkan backend's) but no DLSS (Direct3D 12's; PC GRAPHICS does not offer it):
  // DLSS from a Windows config would only draw the scene without the game's MSAA (game\scene_tiling.cpp).
  if (REXCVAR_GET(fm4_renderer_upscaler) == 2) {
    REXLOG_INFO("[fm4] NVIDIA DLSS is not in the Linux build: UPSCALING off");
    rex::cvar::SetFlagByName("fm4_renderer_upscaler", "0");
  }
#endif
  ParseSequenceRequest();
  // Before the native renderer: a swap is counted before the renderer draws the overlay.
  InstallFrameTiming(graphics);
#if FM4_HAS_STREAMLINE
  fm4::framegen::InstallMarkers(graphics);  // the latency markers
#endif
#if FM4EVER_DEV_TOOLS
  if (REXCVAR_GET(fm4_profile_gpu_thread_frame) > 0 && graphics) {
    static std::unique_ptr<ThreadProfiler> profiler;
    profiler = std::make_unique<ThreadProfiler>(uint64_t(REXCVAR_GET(fm4_profile_gpu_thread_frame)),
                                                REXCVAR_GET(fm4_profile_gpu_thread_seconds),
                                                REXCVAR_GET(fm4_profile_gpu_thread_focus));
    graphics->AddObserver(profiler.get());
  }
  // for a measuring session by hand: the step probe (fm4_debug_step_probe: the
  // game thread's frame times from now on, its stacks at each F9) and the wait counters
  // (fm4_debug_wait_report).
  {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char stamp[32] = {};
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
    fm4::game::probe::InstallStepProbe(fm4::PathText(
        fm4::install_paths::LogsDir(REXCVAR_GET(log_file)) / (std::string("fm4-steps-") + stamp)));
  }
#if defined(_WIN32)
  lock_report::Install(graphics);
#endif
  // F9: what every thread does for a while (a hitch, a slow screen); a key event, so a press in a
  // slow frame counts. With the step probe on, the game's threads are also sampled densely.
  static constexpr auto kProfile = [] {
    const double seconds = std::clamp(REXCVAR_GET(fm4_profile_threads_seconds), 1.0, 120.0);
    StartProcessProfile(seconds);
    fm4::game::probe::ProfileStarted(seconds);
  };
  rex::ui::RegisterBind("bind_profile", "F9",
                        "Profile every thread for fm4_profile_threads_seconds (log, [profile])", [] {
                          kProfile();
                        });
  if (const double at = REXCVAR_GET(fm4_profile_threads_at); at > 0) {
    std::thread([at] {
      std::this_thread::sleep_for(std::chrono::duration<double>(at));
      kProfile();
    }).detach();
  }
#endif
  renderer::live::ShadowRenderer* shadow = nullptr;
  if ((REXCVAR_GET(fm4_renderer_shadow) || REXCVAR_GET(fm4_renderer_present)) && graphics &&
      memory) {
    // The display's HDR capability (logged now and on every change), for HDR output.
    StartHdrDisplay();
    // A new install's INTERNAL RESOLUTION by the graphics card, before the renderer takes it.
    fm4::first_run::Start(graphics);
    shadow = InstallShadowRenderer(graphics, memory);
  }
  // After the renderer: the key taken at a swap goes to the renderer's next frame.
  if (graphics) InstallScreenshots(graphics, shadow, PresenterCapture(graphics));
  // A frame sequence (fm4_record_sequence) records with the recorder too, capture or not.
  const bool capture = REXCVAR_GET(fm4_renderer_capture);
  if (!capture && !g_sequence) return;
  if (!graphics) {
    REXLOG_ERROR("[fm4] renderer capture: no graphics system");
    return;
  }
  renderer::capture::FrameRecorder::Options options;
  if (capture) {
    options.report_every_frames = uint32_t(std::max(0, REXCVAR_GET(fm4_renderer_report_frames)));
    options.dump_frame = uint64_t(std::max(0, REXCVAR_GET(fm4_renderer_dump_frame)));
    options.dump_count = uint32_t(std::max(1, REXCVAR_GET(fm4_renderer_dump_count)));
    options.dump_min_draws = uint32_t(std::max(0, REXCVAR_GET(fm4_renderer_dump_min_draws)));
    options.dump_on_resolve_format = REXCVAR_GET(fm4_renderer_dump_on_resolve_format);
    options.verify_every_draws = uint32_t(std::max(0, REXCVAR_GET(fm4_renderer_verify_draws)));
  }
  if (g_sequence) {
    options.sequence_count = g_sequence->count;
    options.sequence_first = g_sequence->first;
    options.sequence_after_start = g_sequence->after_start;
    options.sequence_start = [] { return fm4::benchmark::Recording(); };
    options.sequence_directory = g_sequence->directory;
    options.sequence_info =
        SequenceInfo(REXCVAR_GET(fm4_record_sequence), g_sequence->images_every);
  }
  if (g_sequence || SequenceKeyOn()) {
    // Rendering for the guest with write-backs, the live executor's resolves list their destination
    // as it was (ShadowRenderer::OnDraw): the sequence's do too.
    options.sequence_destination_before = shadow && shadow->Presenting() &&
                                          REXCVAR_GET(fm4_renderer_authoritative) &&
                                          rex::cvar::GetFlagByName("readback_resolve") != "none";
  }
  options.memory = memory;
  options.dump_directory = fm4::install_paths::LogsDir(REXCVAR_GET(log_file));  // F10's frame-<N>.fpk
  // A frame-<N>.fpk gets the spot it was taken at next to it (frame-<N>.spot.json); a panorama
  // capture's faces go back to the capture (game\panorama.h).
  options.on_written = [](const std::filesystem::path& path, uint64_t frame, const std::string& name) {
    if (name.empty()) {
      fm4::panorama::WriteSpot(path, frame);



    } else {
      fm4::panorama::OnDumpWritten(name, path);
    }
  };

  // The graphics system calls the recorder until it is destroyed, so the recorder lives until
  // static destruction, after the app (and its graphics system) are gone.
  static std::unique_ptr<renderer::capture::FrameRecorder> recorder;
  recorder = std::make_unique<renderer::capture::FrameRecorder>(options);
  if (!graphics->AddObserver(recorder.get())) {
    REXLOG_ERROR("[fm4] renderer capture: the GPU plugin does not support observers");
    return;
  }
  if (g_sequence || SequenceKeyOn()) g_sequence_recorder = recorder.get();
  if (!capture) return;  // the sequence only: no F10, no panoramas
#if FM4EVER_DEV_TOOLS
  if (SequenceKeyOn()) {
    static std::unique_ptr<SequenceKey> sequence_key;
    sequence_key = std::make_unique<SequenceKey>(recorder.get(), options.dump_directory);
    graphics->AddObserver(sequence_key.get());
    if (window) window->AddInputListener(&g_sequence_key_listener, kSequenceKeyZOrder);
    REXLOG_INFO("[fm4] renderer capture: Shift+F10 records {} s as a frame sequence (at most {} "
                "frames)",
                REXCVAR_GET(fm4_renderer_sequence_seconds),
                REXCVAR_GET(fm4_renderer_sequence_max_frames));
  }
#endif
  // A panorama capture's faces (game\panorama.h): each written when the capture asks.
  static std::unique_ptr<PanoramaDumps> panorama_dumps;
  panorama_dumps = std::make_unique<PanoramaDumps>(recorder.get());
  graphics->AddObserver(panorama_dumps.get());
#if FM4EVER_DEV_TOOLS
  if (REXCVAR_GET(fm4_renderer_dump_on_f10)) {
    static std::unique_ptr<DumpKey> dump_key;
    dump_key = std::make_unique<DumpKey>(recorder.get(), shadow);
    graphics->AddObserver(dump_key.get());
    rex::ui::RegisterBind("bind_frame_capture", "F10",
                          "Write the next frame to frame-<N>.fpk next to the log (bug reports)", [] {
                            static std::chrono::steady_clock::time_point last{};
                            const auto now = std::chrono::steady_clock::now();
                            if (now - last < kDumpRepeatGap) return;
                            last = now;
                            g_dump_requested.store(true, std::memory_order_relaxed);
                            // The frame file holds the game's frame only: with My Profile's
                            // ACHIEVEMENTS page up a screenshot shows the page too.
                            if (fm4::achievements_page::Showing()) RequestScreenshot();
                          });
    REXLOG_INFO("[fm4] renderer capture: F10 writes the next frame");
    // Test aid (the mod author's homespace tooling; fm4_debug_panorama_key): a
    // 360-degree panorama at the followed car (or fm4_debug_panorama's spots), six views written
    // as packets.
    if (fm4::panorama::KeyEnabled()) {
      rex::ui::RegisterBind("bind_panorama", "F11",
                            "Capture a 360-degree panorama here: six views written as "
                            "panorama\\*.fpk next to the log (homespaces)",
                            [] { fm4::panorama::Request(); });
      REXLOG_INFO("[fm4] renderer capture: F11 captures a 360-degree panorama");
    }
  }
#endif
  REXLOG_INFO("[fm4] renderer capture: recording frames (report every {}, dump frame {})",
              options.report_every_frames, options.dump_frame);
}

uint32_t InternalResolutionArea() {
  const uint64_t requested = g_requested_scale.load(std::memory_order_relaxed);
  const fm4::settings::RenderScale scale =
      requested ? UnpackedScale(requested)
                : fm4::settings::RenderScaleFor(ScaleSetting(REXCVAR_GET(fm4_renderer_upscaler) != 0));
  // Whole multiples of 1280x720's pixels, rounded down at a fractional scale.
  return (scale.x * scale.y).floor();
}

int64_t InternalResolutionPixels() {
  const uint64_t requested = g_requested_scale.load(std::memory_order_relaxed);
  const fm4::settings::RenderScale scale =
      requested ? UnpackedScale(requested)
                : fm4::settings::RenderScaleFor(ScaleSetting(REXCVAR_GET(fm4_renderer_upscaler) != 0));
  return int64_t(scale.x.Host(1280)) * scale.y.Host(720);
}

bool NativeRendererPresenting() {
  renderer::live::ShadowRenderer* const live = g_live.load(std::memory_order_acquire);
  return live && live->Presenting();
}

void SavePipelineCaches() {
  if (renderer::live::ShadowRenderer* const live = g_live.load(std::memory_order_acquire)) live->SavePipelineCaches();
}

PendingPipelines PipelinesPending() {
  renderer::live::ShadowRenderer* const live = g_live.load(std::memory_order_acquire);
  if (!live || !live->Presenting()) return {};
  const renderer::live::ShadowRenderer::PendingPipelines pending = live->PipelinesPending();
  return {pending.keys, pending.swap};
}

void HoldForPipelines(bool on) {
  if (renderer::live::ShadowRenderer* const live = g_live.load(std::memory_order_acquire)) {
    live->RequestPipelineHold(on);
  }
}

void ExactWritebacks(bool on) {
  if (renderer::live::ShadowRenderer* const live = g_live.load(std::memory_order_acquire)) {
    live->RequestExactWritebacks(on);
  }
  // The SDK's emulated GPU reads its setting at every resolve (the native renderer, authoritative,
  // makes none there). The settings' value is kept and put back; nothing writes it to a file.
  static std::mutex mutex;
  static std::string saved;
  static bool forced = false;
  std::lock_guard lock(mutex);
  if (on == forced) return;
  if (on) {
    saved = rex::cvar::GetFlagByName("readback_resolve");
    rex::cvar::SetFlagByName("readback_resolve", "full");
  } else {
    rex::cvar::SetFlagByName("readback_resolve", saved);
  }
  forced = on;
}

void PrepareVulkanDlss() {
#if FM4_RENDERER_HAS_VULKAN
  // The folder as InstallShadowCapture gives it (it sets it again there): NGX's extensions are asked
  // for only with a DLSS file in it.
  renderer::exec::SetDlssLocation(
      fm4setup::DlssFolder(rex::filesystem::GetExecutableFolder(), REXCVAR_GET(fm4_dlss_dir)),
      fm4::install_paths::LogsDir(REXCVAR_GET(log_file), false), REXCVAR_GET(fm4_dlss_dir).empty());
  rex::ui::vulkan::HostExtensions extensions;
  extensions.instance = [] { return renderer::vulkan::DlssInstanceExtensions(); };
  extensions.device = [](VkInstance instance, VkPhysicalDevice physical_device) {
    return renderer::vulkan::DlssDeviceExtensions(instance, physical_device);
  };
  rex::ui::vulkan::SetHostExtensions(extensions);
#endif
}

#if FM4EVER_DEV_TOOLS
void RequestFrameDump() { g_dump_requested.store(true, std::memory_order_relaxed); }
void RequestFrameSequence() { g_sequence_requested.store(true, std::memory_order_relaxed); }
#endif

}  // namespace fm4::gpu
