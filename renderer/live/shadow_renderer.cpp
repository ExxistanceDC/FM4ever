#include "live/shadow_renderer.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <utility>

#include <fmt/format.h>
#include <xxhash.h>
#if defined(_WIN32)
#include <intrin.h>
#else
#include <x86intrin.h>
#endif

#include <rex/graphics/register_file.h>
#include <rex/graphics/registers.h>
#include <rex/logging.h>
#include <rex/memory.h>
#include <rex/system/thread_state.h>
#include <rex/system/xmemory.h>
#include <rex/thread/mutex.h>

#include "capture/memory_tracker.h"
#if defined(_WIN32)
#include "d3d12/device.h"  // the escape hatch: the SDK's device and queue, the swap image hand-off
#endif
#include "exec/executor.h"
#if defined(_WIN32)
#include "d3d12/native.h"
#endif
#include "exec/pipeline_cache.h"
#include "exec/draw_transforms.h"
#include "exec/frontbuffer.h"
#include "exec/wide_art.h"
#include "exec/path_text.h"

#if defined(_WIN32)
// After d3d12/device.h (windows.h, dxgi).
#include <psapi.h>
#else
#include <unistd.h>

#include "app/win32_shim.h"  // timers and the clock (fm4\src\app)
#endif

namespace renderer::live {

using Clock = std::chrono::steady_clock;
using rex::graphics::RegisterFile;

namespace {
// OnDraw times every draw with the CPU's (invariant) time stamp counter, cheaper than the OS clock
// three times a draw: nanoseconds per tick, measured once.
double NsPerTick() {
  static const double ns_per_tick = [] {
    const Clock::time_point t0 = Clock::now();
    const uint64_t c0 = __rdtsc();
    while (Clock::now() - t0 < std::chrono::milliseconds(10)) {
    }
    const Clock::time_point t1 = Clock::now();
    const uint64_t c1 = __rdtsc();
    return std::chrono::duration<double, std::nano>(t1 - t0).count() / double(c1 - c0);
  }();
  return ns_per_tick;
}
std::chrono::nanoseconds TicksToNs(uint64_t ticks) {
  return std::chrono::nanoseconds(int64_t(double(ticks) * NsPerTick()));
}
}  // namespace

// The observer's register pointer is the command processor's RegisterFile::values, the class's
// only member.
static_assert(std::is_standard_layout_v<RegisterFile> &&
              sizeof(RegisterFile) == RegisterFile::kRegisterCount * sizeof(uint32_t));
static_assert(kRegisterFileDwords == RegisterFile::kRegisterCount);  // live\split_recording.h

namespace {
// The split command thread: the queued draw the recording thread is drawing (its queue number; 0 on any
// other thread or between draws), and the ranges it reads put together from copy-on-write copies for it (kept until
// its next draw: the executor holds the pointers within a draw).
thread_local uint32_t t_queued_draw = 0;
struct Assembled {
  uint32_t address = 0, length = 0;
  std::vector<uint8_t> bytes;
};
thread_local std::vector<Assembled> t_assembled;
thread_local size_t t_assembled_used = 0;
}  // namespace

// Guest memory as the executor's memory source: at OnDraw time it holds exactly what the draw
// reads (the version the tracker just returned). With the split command thread a queued draw is
// drawn later: where the guest has written since, the bytes come from the tracker's copies of the
// pages as they were (copy-on-write).
class ShadowRenderer::GuestMemory : public exec::MemorySource {
 public:
  GuestMemory(rex::memory::Memory& memory, capture::MemoryTracker& tracker, ShadowRenderer& owner)
      : memory_(memory), tracker_(tracker), owner_(owner) {}
  const uint8_t* Bytes(const ir::MemoryRef& ref) override {
    // Only committed physical memory (a garbage fetch constant can point anywhere).
    if (!ref.length || memory_.GetPhysicalHeap()->QueryRangeAccess(
                           ref.address, ref.address + ref.length - 1) ==
                           rex::memory::PageAccess::kNoAccess) {
      return nullptr;
    }
    if (t_queued_draw && !tracker_.queue_copies_empty()) {
      // The live bytes with the copies over them (nothing lands here: the executor's Prepare / PrepareUpload come
      // next, and refresh the live parts after them).
      if (t_assembled_used == t_assembled.size()) t_assembled.emplace_back();
      Assembled& a = t_assembled[t_assembled_used];
      if (tracker_.QueuedBytes(ref.address, ref.length, t_queued_draw, &a.bytes)) {
        a.address = ref.address;
        a.length = ref.length;
        ++t_assembled_used;
        owner_.recording_cow_reads_.fetch_add(1, std::memory_order_relaxed);
        return a.bytes.data();
      }
    }
    return memory_.TranslatePhysical(ref.address);
  }
  // The tracker still versions the resolve destination as the resolve left it. (Split: asked on the
  // recording thread, later than the draw: answered as of the draw, the copies of pages the guest
  // wrote since giving their stamps from then.)
  bool Unchanged(uint32_t address, uint32_t length, uint64_t version) override {
    if (owner_.recording_) {
      std::lock_guard lock(owner_.recording_tracker_mutex_);
      // (On the recording thread the pages are not marked: the mark is the packet thread's newest queued draw,
      // which would take a copy made before it versioned them for its own.)
      if (tracker_.Version(address, length, t_queued_draw == 0) == version) return true;
      return t_queued_draw && !tracker_.queue_copies_empty() &&
             tracker_.VersionAsOf(address, length, t_queued_draw) == version;
    }
    return tracker_.Version(address, length) == version;
  }
  // A write-back still to land there (read-watched) goes in first.
  void Prepare(uint32_t address, uint32_t length) override {
    memory_.ProvidePhysicalMemory(address, length);
    RefreshAssembled(address, length);
  }
  // Write-backs kept in video memory are taken from there; the others land first.
  // Exact to the byte: a watched page's bytes outside the pending write-backs are current already.
  void PrepareUpload(uint32_t address, uint32_t length,
                     std::vector<HeldPart>* held) override {
    owner_.HeldParts(address, address + length, held);
    RefreshAssembled(address, length);
  }

 private:
  // Write-backs that just landed in [address, + length) into the draw's put-together ranges there (their live
  // parts; the copies' parts stay).
  void RefreshAssembled(uint32_t address, uint32_t length) {
    for (size_t i = 0; i < t_assembled_used; ++i) {
      Assembled& a = t_assembled[i];
      if (uint64_t(a.address) + a.length <= address || uint64_t(address) + length <= a.address) continue;
      std::vector<uint8_t> bytes;
      if (tracker_.QueuedBytes(a.address, a.length, t_queued_draw, &bytes) && bytes.size() == a.bytes.size()) {
        std::memcpy(a.bytes.data(), bytes.data(), bytes.size());  // (in place: the executor holds the pointer)
      }
    }
  }
 private:
  rex::memory::Memory& memory_;
  capture::MemoryTracker& tracker_;
  ShadowRenderer& owner_;
};

ShadowRenderer::ShadowRenderer(Options options) : options_(std::move(options)) {}
ShadowRenderer::~ShadowRenderer() {
  recording_.reset();  // the recording thread stops before what it uses goes
  if (recording_csv_) std::fclose(recording_csv_);
  if (dlss_probe_.joinable()) dlss_probe_.join();
  if (pass_csv_) std::fclose(pass_csv_);
  if (tag_csv_) std::fclose(tag_csv_);
  if (pace_timer_) CloseHandle(pace_timer_);
  if (camera_csv_) std::fclose(camera_csv_);
  if (camera_views_) std::fclose(camera_views_);
  if (draw_digest_) std::fclose(draw_digest_);
  if (split_csv_) std::fclose(split_csv_);
}

bool ShadowRenderer::Initialize() {
  if (!options_.memory) return false;
  if (options_.vulkan_shared.device) {
    // Presenting through the SDK's Vulkan backend: render on its device and queue, always from
    // the executor's own resolves.
#if FM4_RENDERER_HAS_VULKAN
    device_ = vulkan::CreateSharedDevice(options_.vulkan_shared);
#endif
    if (!device_) {
      REXLOG_ERROR("[shadow] the native renderer cannot draw on the SDK's Vulkan device");
      return false;
    }
    options_.chain = true;
  } else {
#if defined(_WIN32)
    auto d3d12 = std::make_unique<d3d12::Device>();
    d3d12_ = d3d12.get();
    if (options_.present) {
      // Presenting: the executor's frontbuffer texture goes to the SDK's presenter, so render on
      // its device and queue, and always from the executor's own resolves.
      if (!d3d12->InitializeShared(options_.shared_device, options_.shared_queue)) return false;
      options_.chain = true;
    } else if (!d3d12->Initialize(options_.debug_layer)) {
      return false;
    }
    device_ = std::move(d3d12);
#else
    // Without Direct3D 12 (the Linux build) the renderer only draws on the SDK's Vulkan device.
    REXLOG_ERROR("[shadow] the native renderer needs the SDK's Vulkan backend here");
    return false;
#endif
  }
  tracker_ = std::make_unique<capture::MemoryTracker>(*options_.memory);
  guest_memory_ = std::make_unique<GuestMemory>(*options_.memory, *tracker_, *this);
  NsPerTick();  // calibrated now, not at the first draw
  if (const char* digest = FM4_TEST_ENV("FM4_DEBUG_DRAW_DIGEST")) {
    if (*digest) draw_digest_ = std::fopen(digest, "wb");
  }
  if (const char* split = FM4_TEST_ENV("FM4_DEBUG_SPLIT_STATS")) {
    if (*split && tracker_->split_stats()) split_csv_ = std::fopen(split, "w");
    if (split_csv_) {
      std::fprintf(split_csv_,
                   "frame,draws,resolves,dest_watched,dest_unwatched,wb_sync,wb_first_touch,wb_video,"
                   "wb_no_stall,wb_copyless,touch_f0,touch_f1,touch_f2,touch_wait_ms,hooks,cow_events,"
                   "cow_pages,cow_d64,cow_d256,cow_d1024,cow_d4096,cow_dmore,cow_f0,cow_f1,cow_f2,"
                   "cow_ms1,cow_ms2,cow_ms5,cow_ms17\n");
    }
  }
  if (const char* csv = FM4_TEST_ENV("FM4_DEBUG_CAMERA_CSV")) {
    camera_csv_ = std::fopen(csv, "w");
    if (camera_csv_) {
      std::fprintf(camera_csv_, "frame,swap_ms,handed_ms,eye_x,eye_y,eye_z,forward_x,forward_y,forward_z,steps\n");
    }
    // Every view of each frame too (exec::DescribeViews), beside it: the sky and the backdrop's.
    camera_views_ = std::fopen((std::string(csv) + ".views.txt").c_str(), "w");
  }
  // The command thread's phases are timed only for a reader: the pass CSV, or
  // FM4_DEBUG_PHASE_TIMING=1 for the periodic report's (test aid).
  const char* pass_csv = FM4_TEST_ENV("FM4_DEBUG_GPU_PASS_CSV");
#if FM4EVER_DEV_TOOLS
  if (!pass_csv && !options_.pass_csv.empty()) pass_csv = options_.pass_csv.c_str();
#endif
  {
    const char* timing = FM4_TEST_ENV("FM4_DEBUG_PHASE_TIMING");
    exec::Executor::SetPhaseTiming(pass_csv != nullptr || (timing && std::strcmp(timing, "0") != 0));
  }
  if (const char* csv = pass_csv) {
    pass_csv_ = std::fopen(csv, "w");
    if (pass_csv_) {
      std::string header =
          "frame,wall_ms,cpu_ms,record_ms,submit_ms,writeback_ms,ahead_wait_ms,draws,resolves,"
          "uploads,upload_mb,texture_loads,textures_new,pipelines_built,pipeline_waits";
      for (uint32_t p = 0; p < exec::Executor::kPhaseCount; ++p) {
        header += fmt::format(",cpu_{}", exec::Executor::PhaseName(exec::Executor::Phase(p)));
      }
      header += ",gpu_total";
      for (size_t p = 0; p < size_t(gfx::GpuPass::kCount); ++p) {
        header += fmt::format(",gpu_{}", gfx::GpuPassName(gfx::GpuPass(p)));
      }
      std::fprintf(pass_csv_, "%s\n", header.c_str());
    }
    // FM4_DEBUG_GPU_TAGS (test aid): the tagged work's GPU time beside it, and
    // the tags' labels in <file>.tags.txt.
    if (pass_csv_ && gfx::GpuTagsOn()) {
      tag_csv_ = std::fopen((std::string(csv) + ".tags.csv").c_str(), "w");
      if (tag_csv_) std::fprintf(tag_csv_, "frame,tag,pass,ms\n");
      tag_labels_path_ = std::string(csv) + ".tags.txt";
    }
  }
  // The FSR versions to choose from (PC GRAPHICS > UPSCALING), before the executor takes one.
  fsr_versions_ = exec::FsrVersions(*device_);
  {
    std::string list;
    for (const exec::FsrVersion& v : fsr_versions_) list += (list.empty() ? "" : ", ") + v.name;
    REXLOG_INFO("[upscale] FSR versions on this GPU: {}", list.empty() ? "none" : list);
  }
  // DLSS only on an NVIDIA GPU (NGX is not even loaded elsewhere); GeForce RTX is NGX's answer.
  if (device_->vendor_id() == 0x10DE) {
    if (!options_.dlss_folder.empty()) {
      exec::SetDlssLocation(options_.dlss_folder, options_.ngx_logs, options_.dlss_exe_fallback);
    }
    auto probe = [this] {
      const exec::DlssInfo info = exec::DlssAvailability(*device_);
      if (info.available) {
        REXLOG_INFO("[upscale] DLSS {} on this GPU", info.version);
      } else {
        REXLOG_INFO("[upscale] DLSS not available: {}", info.why);
      }
      if (options_.dlss_info) options_.dlss_info(info);
    };
    if (options_.upscaler == 2) {
      probe();  // DLSS in use: the backend needs NGX's start anyway
    } else {
      // NGX's start (about 3 s) off the game's start: only UPSCALING's choices wait for it, and a
      // DLSS backend asked for meanwhile (CreateDlssBackend waits).
      exec::DlssProbePending();
      dlss_probe_ = std::thread(probe);
    }
  } else if (options_.dlss_info) {
    options_.dlss_info(exec::DlssInfo{});
  }
  // Before the executor: the stored pipelines start precompiling while the game boots.
  pipeline_cache_ = std::make_unique<exec::PipelineCache>(
      *device_, exec::PipelineCache::Options{options_.pipeline_store, options_.pipeline_threads,
                                              options_.pipeline_key_list,
                                              options_.pipeline_cover_first});
  if (options_.likely_pipelines) {
    const auto [samples, motion] = options_.likely_pipelines();
    pipeline_cache_->SetLikely(samples, motion);
  }
  if (!CreateExecutor()) return false;
  // Exact write-backs at the first touch: not with the CPU read trace, which guards the
  // written-back pages itself (on_writeback); FM4_DEBUG_WRITEBACK_WAIT=1: waited for, as before.
  first_touch_ = authoritative() && options_.readback != Options::Readback::kNone &&
                 !options_.on_writeback && !FM4_TEST_ENV("FM4_DEBUG_WRITEBACK_WAIT");
  if (first_touch_) {
    options_.memory->SetPhysicalMemoryReadWatchCallback(&ProvideGuestMemory, this);
  }
  // Delayed write-backs in video memory: they rely on the same read watches.
  video_writeback_ = first_touch_ && options_.video_writeback;
  if (const char* skip = FM4_TEST_ENV("FM4_DEBUG_WRITEBACK_SKIP")) skip_writebacks_ = std::atoi(skip) != 0;
  if (const char* bursts = FM4_TEST_ENV("FM4_DEBUG_WRITEBACK_SKIP_BURSTS")) skip_bursts_ = std::atoi(bursts) != 0;
  if (const char* at_wait = FM4_TEST_ENV("FM4_DEBUG_SUBMIT_AT_WAIT")) {
    submit_at_wait_ = uint32_t(std::strtoul(at_wait, nullptr, 0)) & 3;
  }
  if (video_writeback_) {
    snapshot_reader_ = device_->CreateBufferReader();
  }
  if (authoritative()) {
    REXLOG_INFO("[shadow] delayed write-backs: {}",
                video_writeback_ ? "kept in video memory, into guest memory when read"
                                 : "copied into guest memory every resolve");
  }
  // The command thread split in two (live\split_recording.h): Options::split_recording (the app's
  // fm4_split_command_thread), unless the development build's test aid FM4_DEBUG_SPLIT_RECORDING says.
  bool split_on = options_.split_recording != 0;
  if (const char* split = FM4_TEST_ENV("FM4_DEBUG_SPLIT_RECORDING")) split_on = *split && std::strcmp(split, "0") != 0;
  if (split_on) {
    if (!authoritative()) {
      REXLOG_WARN("[split] the split command thread needs the native renderer presenting alone: off");
    } else if (draw_digest_ || split_csv_) {
      REXLOG_WARN("[split] the split command thread does not go with "
                  FM4_TEST_NOTE("FM4_DEBUG_DRAW_DIGEST or FM4_DEBUG_SPLIT_STATS") ": off");
    } else {
      recording_shadow_ = std::make_unique<RegisterFile>();
      recording_mirror_ = std::make_unique<RegisterFile>();
      std::memset(recording_shadow_->values, 0, sizeof(recording_shadow_->values));
      std::memset(recording_mirror_->values, 0, sizeof(recording_mirror_->values));
      // 512 draws: most passes between two resolves fit, so the packet thread rarely waits for
      // room (stage 0: copies a guest write would need stay rare at that lag).
      recording_ = std::make_unique<SplitQueue>(512, 1000.0 / NsPerTick());
      // FM4_DEBUG_SPLIT_WAKE=<batch>:<recording thread's spin, us>:<packet thread's spin, us>.
      SplitQueue::Tuning tuning;
      if (const char* wake = FM4_TEST_ENV("FM4_DEBUG_SPLIT_WAKE")) {
        unsigned batch = tuning.wake_batch;
        std::sscanf(wake, "%u:%lf:%lf", &batch, &tuning.consumer_spin_us, &tuning.producer_spin_us);
        tuning.wake_batch = batch;
      }
      recording_->set_tuning(tuning);
      if (const char* verify = FM4_TEST_ENV("FM4_DEBUG_SPLIT_VERIFY")) {
        recording_verify_every_ = uint32_t(std::strtoul(verify, nullptr, 0));
      }
      if (options_.split_recording == 2) recording_placement_ = 2;
      if (const char* core = FM4_TEST_ENV("FM4_DEBUG_SPLIT_CORE")) {
        recording_placement_ = std::strcmp(core, "core") == 0 ? 2 : std::strcmp(core, "off") == 0 ? 0 : 1;
      }
      const char* csv = FM4_TEST_ENV("FM4_DEBUG_SPLIT_CSV");
      if (!csv && !options_.split_csv.empty()) csv = options_.split_csv.c_str();
      if (csv && *csv) {
        recording_csv_ = std::fopen(csv, "w");
        if (recording_csv_) {
          std::fprintf(recording_csv_,
                       "frame,wall_ms,draws,queued,inline,drains,drain_waits,full_waits,max_depth,wakes,"
                       "packet_cpu_ms,packet_spin_ms,packet_sleep_ms,packet_busy_ms,record_cpu_ms,"
                       "record_spin_ms,record_sleep_ms,record_busy_ms,record_sleeps,line_kb,collisions,"
                       "verify_draws,reg_bad_window,reg_bad_other,mem_ranges,mem_bad,mem_bad_landing,"
                       "mem_bad_collision,reg_write_pointer,handover_ms,inline_ms,full_wait_ms\n");
        }
      }
      tracker_->EnableQueueCollisions(&recording_->finished());
      recording_->Start(
          [this] { recording_tid_.store(int32_t(GetCurrentThreadId()), std::memory_order_release); },
          [this](SplitItem& item) { RecordingItem(item); });
#if defined(__linux__)
      const char* placement = recording_placement_ == 2   ? "; the recording thread alone on a core"
                              : recording_placement_ == 1 ? "; the recording thread on the command thread's sibling"
                                                          : "; the recording thread not placed";
#else
      const char* placement = "";
#endif
      REXLOG_INFO("[split] the command thread split in two: draws recorded "
                  "on their own thread, drained at every resolve and swap; wake batch {}, spins {:.0f} / "
                  "{:.0f} us{}{}",
                  tuning.wake_batch, tuning.consumer_spin_us, tuning.producer_spin_us,
                  recording_verify_every_
                      ? fmt::format("; verifying (registers every {} draws, memory versions)",
                                    recording_verify_every_)
                      : std::string(),
                  placement);
    }
  }
  static constexpr const char* kReadback[] = {"none", "delayed", "full"};
  REXLOG_INFO("[shadow] native executor on {} ({}{}), {}; enhancements: {}", device_->adapter_name(),
              options_.chain ? "chained" : "from Xenos's resolves",
              options_.present ? ", presenting" : "",
              authoritative() ? fmt::format("authoritative (Xenos renders nothing; resolves into "
                                            "guest memory: {})",
                                            kReadback[size_t(options_.readback)])
                              : fmt::format("comparing every {} frames", options_.compare_every_frames),
              [this] {
                std::string list;
                if (options_.resolution_scale.scaled()) {
                  list = fmt::format("resolution {}x{}{}", options_.resolution_scale.x.ToString(),
                                     options_.resolution_scale.y.ToString(),
                                     options_.resolution_scale.replicate
                                         ? " (replicate: rasterized at 1x, a test mode)"
                                         : "");
                }
                if (options_.anisotropy > 1) {
                  list += fmt::format("{}anisotropic filtering {}x", list.empty() ? "" : ", ",
                                      std::bit_floor(options_.anisotropy));
                }
                return list.empty() ? std::string("none (Xbox 360 baseline)") : list;
              }());
  return true;
}

bool ShadowRenderer::WantsShaderLoads() const {
  return options_.take_shader_loads && pipeline_cache_ && pipeline_cache_->WantsShaderLoads();
}

bool ShadowRenderer::CreateExecutor() {
  // The pipelines at this scale outlive the executor; a scale not used yet starts precompiling
  // the stored ones in the background now.
  // Options::resolution_scale.rational_rasters says rational scene rasters are allowed; the executor
  // gets the EDRAM model's shaders for them only while an upscaler is on (NeedsRationalRasters).
  exec::ResolutionScale scale = options_.resolution_scale;
  scale.rational_rasters = NeedsRationalRasters();
  auto executor = std::make_unique<exec::Executor>(*device_, scale, &pipeline_cache_->Get(scale));
  if (!executor->Initialize()) return false;
  executor_rational_ = scale.rational_rasters;
  executor->set_deferred_recording(options_.deferred_recording);
  executor->set_render_target_idle_seconds(options_.render_target_idle_seconds);
  executor->set_load_scratch_growth(options_.load_scratch_growth);
  executor->set_upscale_mode(options_.upscaler, FsrVersionId());
  executor->set_upscale_sharpness(options_.fsr_sharpness);
  executor->set_memory_source(guest_memory_.get());
  executor->set_chain(options_.chain);
  executor->set_capture_resolves(false);
  executor->set_anisotropy(options_.anisotropy);
  executor->set_game_motion_blur(options_.game_motion_blur);
  executor->set_vignette(!vignette_off_here_);
  executor->set_hud_shaders(options_.hud_shaders);
  executor->set_hud_area(1.0f);
  if (options_.hud_area) executor->set_hud_area_source(options_.hud_area);
  if (options_.menu_scene) executor->set_menu_scene_source(options_.menu_scene);
  if (options_.paint_scene) executor->set_paint_scene_source(options_.paint_scene);
  if (options_.scene_hold) executor->set_scene_hold_source(options_.scene_hold, options_.on_scene_hold);
  // A copy: a new resolution scale makes a new executor, which needs the art too (moved into the
  // first one, it was gone after a scale change: the mode select screen fell back to 16:9).
  if (!options_.wide_art.empty()) executor->set_wide_art(options_.wide_art);
  if (options_.title_aspect_factor) executor->set_title_squeeze_source(options_.title_aspect_factor);
  executor->set_hud_squeeze_source([this] {
    if (split_csv_) ++split_frame_.hooks;
    return options_.display_aspect_factor ? options_.display_aspect_factor() : 1.0f;
  });
  // FM4_DEBUG_SPLIT_STATS: the app's hooks the executor asks while it records, counted.
  if (split_csv_) {
    auto counted = [this](auto source) {
      return [this, source] {
        ++split_frame_.hooks;
        return source();
      };
    };
    if (options_.hud_area) executor->set_hud_area_source(counted(options_.hud_area));
    if (options_.menu_scene) executor->set_menu_scene_source(counted(options_.menu_scene));
    if (options_.paint_scene) executor->set_paint_scene_source(counted(options_.paint_scene));
    if (options_.scene_hold) {
      executor->set_scene_hold_source(counted(options_.scene_hold), options_.on_scene_hold);
    }
    if (options_.title_aspect_factor) {
      executor->set_title_squeeze_source(counted(options_.title_aspect_factor));
    }
  }
  executor->set_hdr(hdr_);
  executor->set_hdr_linear_table(hdr_linear_);
  executor->set_frame_generation(framegen_);
  if (pass_csv_) {
    // The old executor (and its lists) are gone by now; its frames not collected are dropped.
    pass_frames_.clear();
    pass_profiler_ = std::make_unique<gfx::GpuProfiler>(*device_);
    if (pass_profiler_->Initialize()) {
      executor->set_profiler(pass_profiler_.get());
      executor->ProfileFrame(uint32_t(frame_ + 1));
    } else {
      REXLOG_WARN("[shadow] " FM4_TEST_NOTE("FM4_DEBUG_GPU_PASS_CSV: ") "GPU timestamps unavailable");
      pass_profiler_.reset();
    }
  }
  executor_ = std::move(executor);
  // The recent swaps' fences were the old executor's: the new one counts from the start, and
  // waiting for an old value waited for a submission that never comes (the game froze at a change
  // of INTERNAL RESOLUTION).
  swap_fences_.fill(0);
  ApplyUpscaleRaster();
  return true;
}

uint64_t ShadowRenderer::FsrVersionId() const {
  for (const exec::FsrVersion& v : fsr_versions_) {
    if (v.name == options_.fsr_version) return v.id;
  }
  return fsr_versions_.empty() ? 0 : fsr_versions_.front().id;
}

// A whole scale takes the EDRAM model's rational shaders (edram.hlsli FRACTIONAL) only
// while an upscaler is on: BASE RESOLUTION's steps between whole sizes need them, and
// with them on for every step a change of BASE RESOLUTION never makes the executor again
// - which would start the upscaler again too, 2-3 s with DLSS. With the fraction tables
// they cost 0.04-0.10 ms of GPU time at the same picture; without an upscaler a whole
// scale keeps the whole-number shaders. A rational scale has them whatever this says.
bool ShadowRenderer::NeedsRationalRasters() const {
  const exec::ResolutionScale& scale = options_.resolution_scale;
  return scale.whole() && scale.rational_rasters && options_.upscaler && !scale.replicate;
}

void ShadowRenderer::ApplyUpscaleRaster() {
  const exec::ResolutionScale& scale = options_.resolution_scale;
  const exec::Ratio raster_x = options_.upscale_raster_x, raster_y = options_.upscale_raster_y;
  // Only below the scale (the pipelines at that raster are precompiled alongside the scale's), and
  // only with an upscaler on: the executor draws at the scene raster only then (upscale_active),
  // and without one a second pipeline set nothing draws would precompile the whole key list
  // (cold, twice the driver's work in every load). Turned on later, the upscaler change
  // applies it again (ApplyRequestedSettings).
  if (options_.upscaler && raster_x && raster_y && !scale.replicate && raster_x <= scale.x &&
      raster_y <= scale.y && (raster_x < scale.x || raster_y < scale.y)) {
    executor_->set_scene_raster(raster_x, raster_y, &pipeline_cache_->Alongside(raster_x, raster_y));
  } else {
    executor_->set_scene_raster(exec::Ratio(0), exec::Ratio(0), nullptr);
    pipeline_cache_->NoAlongside();
  }
}

void ShadowRenderer::ApplyRequestedSettings() {
  const uint32_t wheels = requested_real_wheels_.exchange(kNoRequest);
  if (wheels != kNoRequest && (wheels != 0) != options_.real_wheels) {
    options_.real_wheels = wheels != 0;
    REXLOG_INFO("[shadow] frame {}: real wheels {}", frame_, options_.real_wheels ? "on" : "off");
  }
  const bool here = !options_.real_wheels_here || options_.real_wheels_here();
  if (options_.real_wheels && here != real_wheels_here_) {
    REXLOG_INFO("[shadow] frame {}: real wheels {}", frame_,
                here ? "on (a race or replay)" : "off here (no race or replay)");
  }
  real_wheels_here_ = here;
  executor_->set_real_wheels(options_.real_wheels && here);









  std::optional<std::string> fsr_version;
  std::optional<float> fsr_sharpness;
  {
    std::lock_guard lock(requested_mutex_);
    fsr_version.swap(requested_fsr_version_);
    fsr_sharpness.swap(requested_fsr_sharpness_);
  }
  if (fsr_sharpness && *fsr_sharpness != options_.fsr_sharpness) {
    options_.fsr_sharpness = *fsr_sharpness;
    executor_->set_upscale_sharpness(options_.fsr_sharpness);
    REXLOG_INFO("[shadow] frame {}: FSR sharpness {:.2f}", frame_, options_.fsr_sharpness);
  }
  if (fsr_version && *fsr_version != options_.fsr_version) {
    const uint64_t before = FsrVersionId();
    options_.fsr_version = *fsr_version;
    if (FsrVersionId() != before) {
      executor_->set_upscale_mode(options_.upscaler, FsrVersionId());
      REXLOG_INFO("[shadow] frame {}: FSR version {}", frame_,
                  fsr_version->empty() ? std::string("the newest") : *fsr_version);
    }
  }
  const uint32_t upscaler = requested_upscaler_.exchange(kNoRequest);
  if (upscaler != kNoRequest && upscaler != options_.upscaler) {
    options_.upscaler = upscaler;
    executor_->set_upscale_mode(upscaler, FsrVersionId());
    ApplyUpscaleRaster();  // the scene raster's pipelines exist only with an upscaler on
    REXLOG_INFO("[shadow] frame {}: upscaler {}", frame_,
                upscaler == 1 ? "FSR" : upscaler == 2 ? "DLSS" : "off");
  }
  const uint64_t upscale_raster = requested_upscale_raster_.exchange(kNoRequest64);
  if (upscale_raster != kNoRequest64 &&
      upscale_raster != exec::PackScale(options_.upscale_raster_x, options_.upscale_raster_y)) {
    options_.upscale_raster_x = exec::UnpackScaleX(upscale_raster);
    options_.upscale_raster_y = exec::UnpackScaleY(upscale_raster);
    ApplyUpscaleRaster();
    // (An executor made below for another reason applies it, and logs.)
    if (NeedsRationalRasters() == executor_rational_) {
      REXLOG_INFO("[shadow] frame {}: upscaling {}", frame_,
                  executor_->scene_raster_x()
                      ? fmt::format("from {}x{}", executor_->scene_raster_x().Host(1280),
                                    executor_->scene_raster_y().Host(720))
                      : std::string("off (native anti-aliasing)"));
    }
  }
  const uint32_t anisotropy = requested_anisotropy_.exchange(kNoRequest);
  if (anisotropy != kNoRequest && anisotropy != options_.anisotropy) {
    // Sampler tables are cached by their descriptions: the next draws simply use new ones.
    options_.anisotropy = anisotropy;
    executor_->set_anisotropy(anisotropy);
    REXLOG_INFO("[shadow] frame {}: anisotropic filtering {}", frame_,
                anisotropy > 1 ? fmt::format("{}x", std::bit_floor(anisotropy))
                               : std::string("off (Xbox 360 baseline)"));
  }
  const uint32_t motion_blur = requested_motion_blur_.exchange(kNoRequest);
  if (motion_blur != kNoRequest && (motion_blur != 0) != options_.game_motion_blur) {
    options_.game_motion_blur = motion_blur != 0;
    executor_->set_game_motion_blur(options_.game_motion_blur);
    REXLOG_INFO("[shadow] frame {}: the game's motion blur {}", frame_,
                options_.game_motion_blur ? "on (Xbox 360 baseline)" : "off");
  }
  const uint32_t vignette = requested_vignette_.exchange(kNoRequest);
  if (vignette != kNoRequest && (vignette != 0) != options_.vignette) {
    options_.vignette = vignette != 0;
    REXLOG_INFO("[shadow] frame {}: the game's vignette {}", frame_,
                options_.vignette ? "on (Xbox 360 baseline)" : "off where it applies");
  }
  // The vignette removed this frame: the setting OFF, and where it applies (the
  // pre-race scene).
  const bool vignette_off =
      !options_.vignette && (!options_.vignette_here || options_.vignette_here());
  if (vignette_off != vignette_off_here_) {
    vignette_off_here_ = vignette_off;
    executor_->set_vignette(!vignette_off);
    if (!options_.vignette) {
      REXLOG_INFO("[shadow] frame {}: the game's vignette {}", frame_,
                  vignette_off ? "removed (before the race starts)" : "drawn (not before the race starts)");
    }
  }
  const uint64_t requested_scale = requested_scale_.exchange(kNoRequest64);
  exec::ResolutionScale scale = options_.resolution_scale;
  if (requested_scale != kNoRequest64 && !options_.resolution_scale.replicate) {
    scale.x = exec::UnpackScaleX(requested_scale);
    scale.y = exec::UnpackScaleY(requested_scale);
    // A rational scale is drawn on either backend (C).
    if (!scale.valid()) scale = options_.resolution_scale;
  }
  // A new scale, or UPSCALING went on or off above (a whole scale has the rational-raster
  // shaders only while an upscaler is on; BASE RESOLUTION alone never comes here).
  const bool new_scale = !(scale.x == options_.resolution_scale.x && scale.y == options_.resolution_scale.y);
  if (!new_scale && NeedsRationalRasters() == executor_rational_) return;
  // Between frames. The scale is part of the EDRAM layout, the scaled resolves and every
  // pipeline, so a new executor replaces the old one (released first: both at once would need
  // twice the memory). Guest-visible results do not depend on the scale (1x bytes in guest
  // memory, occlusion counts in guest samples).
  // The SDK must be done with the old executor's images first (a crash after resizing
  // the window): its presentation of them is on the shared queue after the renderer's last submission, so its
  // fence does not cover it (Flush only waits for that submission when nothing new was recorded):
  // the whole queue is waited for. Releasing them earlier crashed in the driver at the next
  // present, or faulted the GPU (DEVICE_HUNG).
  const auto start = Clock::now();
  executor_->Flush();
  device_->WaitIdle();
  WriteSampleCounts();
  // The old executor's readback buffers: pending write-backs land now (their copies are done).
  FinishLateWritebacks(true);
  const uint64_t samples = executor_->sample_total();
  const exec::ResolutionScale previous = options_.resolution_scale;
  hdr_image_ = nullptr;  // the old executor's texture
  executor_.reset();
  options_.resolution_scale = scale;
  if (!CreateExecutor()) {
    REXLOG_ERROR("[shadow] resolution {}x{}: the executor failed to initialize; back to {}x{}",
                 scale.x.ToString(), scale.y.ToString(), previous.x.ToString(), previous.y.ToString());
    options_.resolution_scale = previous;
    if (!CreateExecutor()) {
      failed_ = true;
      REXLOG_ERROR("[shadow] the executor cannot be recreated; the shadow renderer stops");
      return;
    }
  }
  executor_->set_sample_total(samples);
  // Readback buffers and pending checks belonged to the old executor.
  writeback_last_frame_.clear();
  writeback_passes_.clear();
  delayed_runs_.clear();
  writeback_totals_.clear();
  writeback_pending_ = false;
  resolve_check_pending_ = false;
  REXLOG_INFO("[shadow] frame {}: resolution {}x{} ({}x{}){} - executor recreated in {:.0f} ms", frame_,
              options_.resolution_scale.x.ToString(), options_.resolution_scale.y.ToString(),
              options_.resolution_scale.x.Host(1280), options_.resolution_scale.y.Host(720),
              new_scale ? "" : executor_rational_ ? ", upscaling on" : ", upscaling off",
              std::chrono::duration<double, std::milli>(Clock::now() - start).count());
}

void ShadowRenderer::CheckPendingResolve() {
  if (!resolve_check_pending_) return;
  resolve_check_pending_ = false;
  const PendingResolveCheck& c = resolve_check_;
  std::vector<uint8_t> ours;
  if (!executor_->ReadSharedMemory(c.address, c.length, &ours)) return;
  const uint8_t* xenos = options_.memory->TranslatePhysical(c.address);
  if (!xenos) return;
  // Differing dwords (any bit), and bytes off by more than 16 (gross errors rather than rounding,
  // for 8-bit-per-component formats).
  size_t differing = 0, bytes_far = 0;
  for (size_t i = 0; i + 4 <= ours.size(); i += 4) {
    if (std::memcmp(&ours[i], xenos + i, 4) == 0) continue;
    ++differing;
    for (size_t b = i; b < i + 4; ++b) {
      if (std::abs(int(ours[b]) - int(xenos[b])) > 16) ++bytes_far;
    }
  }
  ++totals_.resolves_checked;
  const size_t dwords = ours.size() / 4;
  // Rounding and edge differences are expected; report resolves with more than 0.5% of bytes
  // grossly off, at most twice per destination.
  if (bytes_far * 200 <= ours.size()) return;
  ++totals_.resolves_differing;
  if (resolve_checks_logged_ >= 300 || resolve_check_logged_at_[c.address]++ >= 2) return;
  ++resolve_checks_logged_;
  using namespace rex::graphics;
  reg::RB_COPY_DEST_INFO dest;
  dest.value = c.copy_dest_info;
  reg::RB_COPY_CONTROL control;
  control.value = c.copy_control;
  REXLOG_INFO(
      "[shadow] resolve check: frame {} draw {} -> {:08X}+{:X}: {} of {} dwords differ ({:.1f}%), "
      "{} bytes by more than 16; source {} {} (info {:08X}), samples {}, dest fmt {} num {} exp {} "
      "endian {}",
      frame_ + 1, c.draw, c.address, c.length, differing, dwords,
      100.0 * double(differing) / double(std::max<size_t>(dwords, 1)), bytes_far,
      control.copy_src_select < 4 ? "color" : "depth", uint32_t(control.copy_src_select),
      c.source_info, uint32_t(control.copy_sample_select), uint32_t(dest.copy_dest_format),
      uint32_t(dest.copy_dest_number), int32_t(dest.copy_dest_exp_bias),
      uint32_t(dest.copy_dest_endian));
}

bool ShadowRenderer::TracingViz() const {
  return (viz_trace_frame_ && frame_ == viz_trace_frame_) ||
         (requested_image_frame_ && frame_ + 1 == requested_image_frame_);
}

void ShadowRenderer::OnVizQuery(uint32_t id, bool end) {
  ObserverScope scope(observer_depth_);
  if (failed_) return;
  // The first frame with viz queries, and frames written with F10, log their viz query stream.
  if (!viz_trace_frame_) viz_trace_frame_ = frame_;
  if (TracingViz()) {
    REXLOG_INFO("[shadow] viz: frame {} before draw {}: {} {:02X}", frame_ + 1, draw_index_,
                end ? "end" : "begin", id);
  }
  if (recording_) {  // in order with the draws
    SplitItem& item = recording_->Next();
    item.kind = SplitItem::Kind::kVizQuery;
    item.value = id;
    item.flag = end;
    recording_->Publish();
    return;
  }
  executor_->VizQuery(id, end);
}

bool ShadowRenderer::OnOcclusionQuery(uint32_t sample_counts_address, bool end) {
  ObserverScope scope(observer_depth_);
  if (failed_ || !options_.answer_occlusion_queries) return false;
  // The first frame with queries, and frames written with F10, log their query stream.
  if (!viz_trace_frame_) viz_trace_frame_ = frame_;
  if (TracingViz()) {
    REXLOG_INFO("[shadow] occlusion: frame {} before draw {}: {} {:08X}", frame_ + 1, draw_index_,
                end ? "end" : "begin", sample_counts_address);
  }
  if (recording_) {  // in order with the draws
    SplitItem& item = recording_->Next();
    item.kind = SplitItem::Kind::kSampleCounts;
    item.value = sample_counts_address;
    recording_->Publish();
    return true;
  }
  executor_->SampleCountEvent(sample_counts_address);
  return true;
}

// Under predicated tiling D3D gives each band of a query a 0x40-byte block (end record at +0x00,
// begin at +0x20) and sums the bands' end - begin (fm4\config\xdk_d3d_symbols.toml, sub_822A7F40).
// Each band's tiling pass writes its own pair around the test draw, which the guest scissor clips
// to the band, so the running totals add up to one count, as on the console.
void ShadowRenderer::WriteSampleCounts() {
  // FM4_DEBUG_SAMPLE_COUNTS=<first frame>,<frames>: also log every counter write of those frames.
  static const std::pair<uint64_t, uint64_t> trace = [] {
    unsigned long long first = 0, frames = 0;
    if (const char* v = FM4_TEST_ENV("FM4_DEBUG_SAMPLE_COUNTS")) std::sscanf(v, "%llu,%llu", &first, &frames);
    return std::pair<uint64_t, uint64_t>(first, frames);
  }();
  const bool traced = frame_ >= trace.first && frame_ < trace.first + trace.second;
  for (const exec::Executor::SampleCounts& c : executor_->TakeSampleCounts()) {
    options_.memory->ProvidePhysicalMemory(c.address,
                                           sizeof(rex::graphics::xenos::xe_gpu_depth_sample_counts));
    auto* counts =
        options_.memory->TranslatePhysical<rex::graphics::xenos::xe_gpu_depth_sample_counts*>(
            c.address);
    if (!counts) continue;
    // Running counters, as the GPU writes them (D3D subtracts begin from end); all in A.
    const uint32_t samples = uint32_t(c.samples);
    counts->Total_A = samples;
    counts->Total_B = 0;
    counts->ZFail_A = 0;
    counts->ZFail_B = 0;
    counts->ZPass_A = samples;
    counts->ZPass_B = 0;
    counts->StencilFail_A = 0;
    counts->StencilFail_B = 0;
    ++totals_.sample_counts_written;
    if (sample_counts_logged_ < 40 || traced) {
      if (!traced) ++sample_counts_logged_;
      REXLOG_INFO("[shadow] occlusion: frame {}: {:08X} <- running total {} samples", frame_,
                  c.address, c.samples);
    }
  }
}

void ShadowRenderer::WriteSplitStats() {
  const capture::MemoryTracker::SplitStats cow = tracker_->TakeSplitStats();
  const SplitFrame& f = split_frame_;
  std::fprintf(split_csv_,
               "%llu,%zu,%u,%u,%u,%u,%u,%u,%u,%u,%llu,%llu,%llu,%.3f,%llu,%llu,%llu,%llu,%llu,%llu,"
               "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
               (unsigned long long)frame_, draw_index_, f.resolves, f.dest_watched, f.dest_unwatched,
               f.wb_sync, f.wb_first_touch, f.wb_video, f.wb_no_stall, f.wb_copyless,
               (unsigned long long)split_touches_[0].exchange(0, std::memory_order_relaxed),
               (unsigned long long)split_touches_[1].exchange(0, std::memory_order_relaxed),
               (unsigned long long)split_touches_[2].exchange(0, std::memory_order_relaxed),
               double(split_touch_wait_ns_.exchange(0, std::memory_order_relaxed)) / 1e6,
               (unsigned long long)f.hooks, (unsigned long long)cow.events,
               (unsigned long long)cow.pages, (unsigned long long)cow.by_draws[0],
               (unsigned long long)cow.by_draws[1], (unsigned long long)cow.by_draws[2],
               (unsigned long long)cow.by_draws[3], (unsigned long long)cow.by_draws[4],
               (unsigned long long)cow.by_frames[0], (unsigned long long)cow.by_frames[1],
               (unsigned long long)cow.by_frames[2], (unsigned long long)cow.by_ms[0],
               (unsigned long long)cow.by_ms[1], (unsigned long long)cow.by_ms[2],
               (unsigned long long)cow.by_ms[3]);
  if ((frame_ & 255) == 0) std::fflush(split_csv_);
  split_frame_ = {};
}

void ShadowRenderer::OnIndirectBufferBegin(uint32_t guest_physical_address, uint32_t, uint32_t) {
  buffers_.push_back(guest_physical_address);  // always: the upscaler can be turned on any time
}

void ShadowRenderer::OnIndirectBufferEnd(uint32_t) {
  if (!buffers_.empty()) buffers_.pop_back();  // a swap can come inside one: never cleared
}

// The command processor sleeps in the
// stream's waits for the vblank (WAIT_REG_MEM on a word the game's CPU side writes) and when the
// guest has written nothing more. Draws recorded since the last submission (up to
// draws_per_submission, often the frame's whole tail) used to wait with it, and the GPU, out of
// work, went idle - on the Steam Deck the APU then drops the GPU clock, and a frame that missed a
// vblank started a streak of slow ones. They go to the GPU now. Only when the work goes there; what
// is drawn and every guest-visible result are the same (Executor::SubmitBeforeWait).
void ShadowRenderer::OnCommandProcessorWait(WaitReason reason) {
  ObserverScope scope(observer_depth_);
  const uint32_t bit = reason == WaitReason::kWaitRegMem ? 1u : 2u;
  if (recording_ && authoritative()) {
    // The recording thread submits when it gets here (or is only woken: it finishes what it holds
    // while this thread sleeps).
    SplitItem& item = recording_->Next();
    item.kind = SplitItem::Kind::kSubmitBeforeWait;
    item.value = (submit_at_wait_ & bit) ? 1 : 0;
    item.flag = reason == WaitReason::kRingEmpty;
    recording_->Publish(true);
    return;
  }
  if (!(submit_at_wait_ & bit) || !authoritative() || !executor_) return;
  if (!executor_->SubmitBeforeWait(reason == WaitReason::kRingEmpty)) DeviceLost();
}

// (FM4_DEBUG_SPLIT_RECORDING): the packet thread's side of the hand-over.
void ShadowRenderer::RecordingLines(const rex::system::GpuDrawInfo& info, SplitItem* item) {
  // Into the item, or (none: the recording thread idle) into lines put straight into its copy.
  std::vector<uint16_t>& lines = item ? item->lines : recording_inline_lines_;
  std::vector<uint32_t>& values = item ? item->line_values : recording_inline_values_;
  lines.clear();
  values.clear();
  const uint64_t* written = info.written_register_lines;
  if (!recording_synced_ || !written) {
    // The first draw (the SDK notes writes from the time this observer was added), or no notes:
    // every line compared.
    static bool unnoted_logged = false;
    if (!written && !unnoted_logged) {
      unnoted_logged = true;
      REXLOG_WARN("[split] the SDK gives no written register lines: the whole file is compared at "
                  "every draw");
    }
    recording_synced_ = written != nullptr;
    written = nullptr;
  }
  DiffRegisterLines(info.registers, recording_shadow_->values, written, info.written_register_line_count, &lines,
                    &values);
  if (item) {
    recording_line_bytes_ += lines.size() * kRegisterLineDwords * sizeof(uint32_t);
  } else {
    ApplyRegisterLines(recording_mirror_->values, lines, values);
  }
}

void ShadowRenderer::RecordingDrain() {
  recording_->Drain();
  tracker_->ClearQueueCopies();  // no queued draw left to read them
  if (recording_lost_.load(std::memory_order_acquire) && !failed_) DeviceLost();
}

// The recording thread: each item in the packet thread's order.
void ShadowRenderer::RecordingItem(SplitItem& item) {
  if (recording_lost_.load(std::memory_order_relaxed)) return;  // dropped: the device failed
  switch (item.kind) {
    case SplitItem::Kind::kDraw: {
      uint32_t* mirror = recording_mirror_->values;
      ApplyRegisterLines(mirror, item.lines, item.line_values);
      // Guest memory as of this draw (GuestMemory::Bytes: copy-on-write) until it is drawn.
      t_queued_draw = item.seq;
      t_assembled_used = 0;
      if (!item.verify_registers.empty()) {
        // The copy against the live file as it was at the draw.
        uint64_t window = 0, other = 0, write_pointer = 0;
        for (uint32_t r = 0; r < uint32_t(RegisterFile::kRegisterCount); ++r) {
          if (item.verify_registers[r] == mirror[r]) continue;
          // CP_RB_WPTR: the guest's CPU writes it (MMIO) while the packet thread runs, so a draw can
          // see a value whose note comes with the next draw; nothing the executor reads.
          if (r == 0x01C5) {
            ++write_pointer;
            continue;
          }
          ++(r >= 0x2000 && r < 0x4928 ? window : other);
          if (recording_verify_.logged.fetch_add(1, std::memory_order_relaxed) < 32) {
            REXLOG_WARN("[split] verify: draw {}: register {:04X} is {:08X} in the copy, {:08X} live",
                        item.index, r, mirror[r], item.verify_registers[r]);
          }
        }
        recording_verify_.draws.fetch_add(1, std::memory_order_relaxed);
        recording_verify_.bad_window.fetch_add(window, std::memory_order_relaxed);
        recording_verify_.bad_other.fetch_add(other, std::memory_order_relaxed);
        recording_verify_.write_pointer.fetch_add(write_pointer, std::memory_order_relaxed);
      }
      for (const auto& [i, hash] : item.verify_hashes) {
        // The bytes of each version checked against what they were at the draw.
        const ir::MemoryRef& ref = item.refs[i];
        const uint8_t* bytes = guest_memory_->Bytes(ref);
        recording_verify_.ranges.fetch_add(1, std::memory_order_relaxed);
        if (!bytes || XXH3_64bits(bytes, ref.length) == hash) continue;
        recording_verify_.bad.fetch_add(1, std::memory_order_relaxed);
        const bool landing = recording_landings_.load(std::memory_order_relaxed) != item.verify_landings;
        const bool collision = item.verify_raced;
        if (landing) {
          recording_verify_.bad_landing.fetch_add(1, std::memory_order_relaxed);
        } else if (collision) {
          recording_verify_.bad_collision.fetch_add(1, std::memory_order_relaxed);
        }
        if (recording_verify_.logged.fetch_add(1, std::memory_order_relaxed) < 32) {
          REXLOG_WARN("[split] verify: draw {}: {:08X}+{:X} (kind {}, slot {}) changed after the draw "
                      "was queued{}",
                      item.index, ref.address, ref.length, uint32_t(ref.kind), uint32_t(ref.slot),
                      landing     ? " (a write-back landed meanwhile)"
                      : collision ? " (the guest wrote a queued page while it was versioned)"
                                  : "");
        }
      }
      for (const ir::MemoryRef& ref : item.refs) executor_->PrefetchUpload(ref.address, ref.length);
      exec::DrawInput input;
      input.index = size_t(item.index);
      input.regs = recording_mirror_.get();
      input.buffer = item.buffer;
      if (item.vertex_shader.ucode) {
        input.vertex_shader = {item.vertex_shader.hash, item.vertex_shader.ucode, item.vertex_shader.dwords,
                               std::endian::native};
      }
      if (item.pixel_shader.ucode) {
        input.pixel_shader = {item.pixel_shader.hash, item.pixel_shader.ucode, item.pixel_shader.dwords,
                              std::endian::native};
      }
      input.memory = item.refs.data();
      input.memory_count = uint32_t(item.refs.size());
      input.viz_query_condition = item.viz_query_condition;
      input.regs_unchanged = item.regs_unchanged;
      const uint64_t start = __rdtsc();
      const char* skipped = executor_->Draw(input);
      t_queued_draw = 0;
      if (skipped) {
        ++totals_.skipped;
        if (std::strcmp(skipped, "device lost") == 0) {
          recording_lost_.store(true, std::memory_order_release);
          return;
        }
      } else {
        ++totals_.draws;
      }
      totals_.record += TicksToNs(__rdtsc() - start);
      LandMadeWritebacks();  // as RendersDraws does after each draw
      break;
    }
    case SplitItem::Kind::kVizQuery:
      executor_->VizQuery(item.value, item.flag);
      break;
    case SplitItem::Kind::kSampleCounts:
      executor_->SampleCountEvent(item.value);
      break;
    case SplitItem::Kind::kSubmitBeforeWait:
      if (item.value && !executor_->SubmitBeforeWait(item.flag)) {
        recording_lost_.store(true, std::memory_order_release);
      }
      break;
    case SplitItem::Kind::kFrameEnd: {
      ULONG64 cycles = 0;
      if (QueryThreadCycleTime(GetCurrentThread(), &cycles)) {
        recording_cpu_ticks_.store(cycles, std::memory_order_relaxed);
      }
      break;
    }
  }
}

// At each swap (packet thread, the queue drained): the frame's row of FM4_DEBUG_SPLIT_CSV and the
// report's totals.
void ShadowRenderer::RecordingFrameStats() {
  const SplitQueue::ProducerStats p = recording_->TakeProducerStats();
  const SplitQueue::ConsumerStats c = recording_->TakeConsumerStats();
  ULONG64 packet_cycles = 0;
  QueryThreadCycleTime(GetCurrentThread(), &packet_cycles);
  const uint64_t record_cycles = recording_cpu_ticks_.load(std::memory_order_relaxed);
  const double ms_per_tick = NsPerTick() / 1e6;
  const Clock::time_point now = Clock::now();
  const bool first = recording_last_swap_ == Clock::time_point{};
  const double wall_ms = first ? 0.0 : std::chrono::duration<double, std::milli>(now - recording_last_swap_).count();
  const double packet_cpu = first ? 0.0 : double(packet_cycles - recording_packet_cpu_) * ms_per_tick;
  const double record_cpu = first ? 0.0 : double(record_cycles - recording_rec_cpu_) * ms_per_tick;
  const double packet_spin = double(p.spin_ticks) * ms_per_tick;
  const double packet_sleep = double(p.sleep_ticks) * ms_per_tick;
  const double record_busy = double(c.busy_ticks) * ms_per_tick;
  const uint64_t collisions = tracker_->queue_collision_pages();
  // Verification counts this frame (the totals only grow).
  static uint64_t last[8] = {};
  const uint64_t now_counts[8] = {
      recording_verify_.draws.load(std::memory_order_relaxed),
      recording_verify_.bad_window.load(std::memory_order_relaxed),
      recording_verify_.bad_other.load(std::memory_order_relaxed),
      recording_verify_.ranges.load(std::memory_order_relaxed),
      recording_verify_.bad.load(std::memory_order_relaxed),
      recording_verify_.bad_landing.load(std::memory_order_relaxed),
      recording_verify_.bad_collision.load(std::memory_order_relaxed),
      recording_verify_.write_pointer.load(std::memory_order_relaxed)};
  if (recording_csv_ && !first) {
    std::fprintf(recording_csv_,
                 "%llu,%.3f,%llu,%llu,%llu,%llu,%llu,%llu,%u,%llu,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,"
                 "%.3f,%llu,%.1f,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%.3f,%.3f,%.3f\n",
                 (unsigned long long)frame_, wall_ms,
                 (unsigned long long)(recording_frame_draws_ + recording_frame_inline_),
                 (unsigned long long)recording_frame_draws_, (unsigned long long)recording_frame_inline_,
                 (unsigned long long)p.drains, (unsigned long long)p.drain_waits,
                 (unsigned long long)p.full_waits, p.max_depth, (unsigned long long)p.wakes, packet_cpu,
                 packet_spin, packet_sleep, packet_cpu - packet_spin, record_cpu,
                 double(c.spin_ticks) * ms_per_tick, double(c.sleep_ticks) * ms_per_tick, record_busy,
                 (unsigned long long)c.sleeps, double(recording_line_bytes_) / 1024.0,
                 (unsigned long long)(collisions - recording_collisions_),
                 (unsigned long long)(now_counts[0] - last[0]), (unsigned long long)(now_counts[1] - last[1]),
                 (unsigned long long)(now_counts[2] - last[2]), (unsigned long long)(now_counts[3] - last[3]),
                 (unsigned long long)(now_counts[4] - last[4]), (unsigned long long)(now_counts[5] - last[5]),
                 (unsigned long long)(now_counts[6] - last[6]), (unsigned long long)(now_counts[7] - last[7]),
                 double(recording_handover_ticks_) * ms_per_tick, double(recording_inline_ticks_) * ms_per_tick,
                 double(p.full_wait_ticks) * ms_per_tick);
    if ((frame_ & 255) == 0) std::fflush(recording_csv_);
  }
  if (!first) {
    RecordingTotals& t = recording_totals_;
    ++t.frames;
    t.draws += recording_frame_draws_;
    t.inline_draws += recording_frame_inline_;
    t.drains += p.drains;
    t.drain_waits += p.drain_waits;
    t.full_waits += p.full_waits;
    t.wakes += p.wakes;
    t.sleeps += c.sleeps;
    t.collisions += collisions - recording_collisions_;
    t.line_bytes += recording_line_bytes_;
    t.packet_ms += packet_cpu - packet_spin;
    t.packet_wait_ms += packet_spin + packet_sleep;
    t.record_ms += record_busy;
    t.record_cpu_ms += record_cpu;
    t.handover_ms += double(recording_handover_ticks_ - p.full_wait_ticks) * ms_per_tick;
    t.inline_ms += double(recording_inline_ticks_) * ms_per_tick;
  }
  std::copy(std::begin(now_counts), std::end(now_counts), std::begin(last));
  recording_last_swap_ = now;
  recording_packet_cpu_ = packet_cycles;
  recording_rec_cpu_ = record_cycles;
  recording_collisions_ = collisions;
  recording_frame_draws_ = recording_frame_inline_ = recording_line_bytes_ = 0;
  recording_handover_ticks_ = recording_inline_ticks_ = 0;
  recording_hashed_.clear();
}

void ShadowRenderer::OnDraw(const rex::system::GpuDrawInfo& info) {
  ObserverScope scope(observer_depth_);
  // The SDK's "no register written since the last draw" holds for the executor only if that draw
  // reached it too.
  const bool previous_reached = draw_reached_executor_;
  draw_reached_executor_ = false;
  recording_queued_ = false;
  recording_inline_ = false;
  if (failed_ || !info.registers || info.register_count < RegisterFile::kRegisterCount) return;
  if (recording_ && recording_lost_.load(std::memory_order_acquire)) {
    RecordingDrain();  // the recording thread's device failed: lost here too
    return;
  }
  // FM4_DEBUG_DRAW_DIGEST: the draw's shaders, primitive and count here; the float constants its shaders
  // read from the executor once it has drawn (only those: the register file also holds values no draw
  // of this kind reads, such as the last frame's).
  uint64_t digest = 0;
  auto mix = [](uint64_t h, uint64_t v) {
    h = (h ^ v) * 0xFF51AFD7ED558CCDull;
    return h ^ (h >> 29);
  };
  if (draw_digest_) {
    digest = mix(0x9E3779B97F4A7C15ull, info.vertex_shader_hash);
    digest = mix(digest, info.pixel_shader_hash);
    digest = mix(digest, uint64_t(info.primitive_type) << 32 | info.index_count);
    digest = mix(digest, uint64_t(info.is_resolve));
    executor_->SetConstantsDigest(true);
  }
  if ((info.viz_query_test || info.viz_query_condition) && TracingViz()) {
    REXLOG_INFO("[shadow] viz: frame {} draw {}: {} condition {:03X}, prim {} x{}, vs {:016X} "
                "ps {:016X}",
                frame_ + 1, draw_index_, info.viz_query_test ? "test" : "draw",
                info.viz_query_condition, info.primitive_type, info.index_count,
                info.vertex_shader_hash, info.pixel_shader_hash);
  }
  CheckPendingResolve();
  // Settings change before a frame's first draw: the whole frame then renders with them, and the
  // backend is done with the last frontbuffer texture handed out (GetSwapSource).
  if (draw_index_ == 0) {
    if (recording_) RecordingDrain();  // the settings change the executor
    if (!failed_) ApplyRequestedSettings();
    if (failed_) return;
  }
  // Split: a draw goes to the recording thread; a resolve waits until that thread has finished what
  // it holds and runs here, its write-back as without the split (RendersDraws).
  const bool queue = recording_ && !info.is_resolve;
  if (recording_ && !queue) {
    RecordingDrain();
    if (failed_) return;
    RecordingLines(info, nullptr);
    recording_inline_ = true;
    ++recording_frame_inline_;
  }
  writeback_pending_ = false;
  const uint64_t start = __rdtsc();
  using Kind = rex::system::GpuMemoryRange::Kind;
  refs_.clear();
  if (split_csv_) tracker_->SplitStatsDraw();
  std::unique_lock<std::mutex> tracker_lock;
  if (recording_) {
    tracker_lock = std::unique_lock<std::mutex>(recording_tracker_mutex_);
    // The pages versioned now are marked as read by this queued draw (collisions; 0 for none).
    tracker_->SetQueueSeq(queue ? recording_->published() + 1 : 0);
  }
  // (The verification's: guest writes to queued pages counted from before this draw's versioning.)
  const uint64_t collisions_before = recording_verify_every_ ? tracker_->queue_collision_events() : 0;
  tracker_->BeginDraw();
  const rex::system::GpuMemoryRange* destination = nullptr;
  // The table lines the ranges' versions and uploads are looked up in, asked for together first
  // (the uploads' by the recording thread for a queued draw).
  for (uint32_t i = 0; i < info.memory_range_count; ++i) {
    const rex::system::GpuMemoryRange& r = info.memory_ranges[i];
    tracker_->Prefetch(r.address, r.length);
    if (!queue) executor_->PrefetchUpload(r.address, r.length);
  }
  for (uint32_t i = 0; i < info.memory_range_count; ++i) {
    const rex::system::GpuMemoryRange& r = info.memory_ranges[i];
    if (r.kind == Kind::kResolveDestination) {
      destination = &r;
      continue;
    }
    refs_.push_back({r.address, r.length, ir::MemoryKind(r.kind), r.slot,
                     tracker_->Version(r.address, r.length)});
  }
  if (destination && split_csv_) {
    // FM4_DEBUG_SPLIT_STATS: whether a pending guarded write-back keeps the destination read-watched
    // already (a split would need no new watch for it).
    const uint32_t begin = destination->address, end = begin + destination->length;
    auto lock = rex::thread::global_critical_region::AcquireDirect();
    const bool watched = std::any_of(late_writebacks_.begin(), late_writebacks_.end(),
                                     [&](const LateWriteback& w) {
                                       return w.guarded && w.readback.address <= begin &&
                                              w.readback.address + w.readback.length >= end;
                                     });
    ++(watched ? split_frame_.dest_watched : split_frame_.dest_unwatched);
  }
  if (destination) {
    // Authoritative: the destination as it is before the resolve - its bytes outside the resolved
    // rectangle go back to guest memory with the output.
    if (authoritative() && options_.readback != Options::Readback::kNone) {
      refs_.push_back({destination->address, destination->length, ir::MemoryKind::kVertexBuffer,
                       exec::Executor::kDestinationBeforeSlot,
                       tracker_->Version(destination->address, destination->length)});
    }
    resolved_.push_back({destination->address, destination->address + destination->length});
    tracker_->MarkResolved(destination->address, destination->length);
    refs_.push_back({destination->address, destination->length,
                     ir::MemoryKind::kResolveDestination, 0,
                     tracker_->Version(destination->address, destination->length)});
  }
  if (tracker_lock.owns_lock()) tracker_lock.unlock();
  if (queue) {
    totals_.versioning += TicksToNs(__rdtsc() - start);
    const uint64_t handover = __rdtsc();
    // To the recording thread: the draw, its memory versions, the register lines that changed.
    SplitItem& item = recording_->Next();
    item.kind = SplitItem::Kind::kDraw;
    item.index = draw_index_++;
    item.buffer = buffers_.empty() ? 0 : buffers_.back();
    item.vertex_shader = {};
    item.pixel_shader = {};
    if (info.vertex_shader_ucode) {
      item.vertex_shader = {info.vertex_shader_hash, info.vertex_shader_ucode, info.vertex_shader_dwords};
    }
    if (info.pixel_shader_ucode) {
      item.pixel_shader = {info.pixel_shader_hash, info.pixel_shader_ucode, info.pixel_shader_dwords};
    }
    item.viz_query_condition = info.viz_query_condition;
    item.regs_unchanged = info.registers_unchanged && previous_reached;
    item.refs.swap(refs_);  // (the item's last list comes back for the next draw)
    RecordingLines(info, &item);
    item.verify_registers.clear();
    item.verify_hashes.clear();
    if (recording_verify_every_) {
      // The whole file every nth draw; each memory version once a frame, hashed as it is now.
      if (recording_draws_ % recording_verify_every_ == 0) {
        item.verify_registers.assign(info.registers, info.registers + RegisterFile::kRegisterCount);
      }
      for (uint32_t i = 0; i < uint32_t(item.refs.size()); ++i) {
        const ir::MemoryRef& ref = item.refs[i];
        const uint64_t key[2] = {uint64_t(ref.address) << 32 | ref.length, ref.version};
        if (!ref.length || ref.length > (64u << 20) ||
            !recording_hashed_.insert(XXH3_64bits(key, sizeof(key))).second) {
          continue;
        }
        const uint8_t* bytes = guest_memory_->Bytes(ref);
        if (bytes) item.verify_hashes.emplace_back(i, XXH3_64bits(bytes, ref.length));
      }
      item.verify_landings = recording_landings_.load(std::memory_order_relaxed);
      // A guest write to a queued page between this draw's versioning and the hashes: the copy holds the bytes as of the
      // versioning, the hash those after the write (the same race a single thread has between versioning and reading).
      item.verify_raced = tracker_->queue_collision_events() != collisions_before;
    }
    ++recording_draws_;
    ++recording_frame_draws_;
    recording_->Publish();
    recording_queued_ = true;
    draw_reached_executor_ = true;
    last_draw_shaders_ = info.vertex_shader_hash * 0x9E3779B97F4A7C15ull ^ info.pixel_shader_hash;
    recording_handover_ticks_ += __rdtsc() - handover;  // (a full queue's waits included)
    return;
  }
  totals_.versioning += TicksToNs(__rdtsc() - start);
  exec::DrawInput input;
  input.index = draw_index_++;
  input.regs = reinterpret_cast<const RegisterFile*>(info.registers);
  input.buffer = buffers_.empty() ? 0 : buffers_.back();
  if (info.vertex_shader_ucode) {
    input.vertex_shader = {info.vertex_shader_hash, info.vertex_shader_ucode,
                           info.vertex_shader_dwords, std::endian::native};
  }
  if (info.pixel_shader_ucode) {
    input.pixel_shader = {info.pixel_shader_hash, info.pixel_shader_ucode,
                          info.pixel_shader_dwords, std::endian::native};
  }
  input.memory = refs_.data();
  input.memory_count = uint32_t(refs_.size());
  input.viz_query_condition = info.viz_query_condition;
  input.regs_unchanged = info.registers_unchanged && previous_reached;
  draw_reached_executor_ = true;
  const char* skipped = executor_->Draw(input);
  if (draw_digest_) draw_digests_.push_back(mix(digest, executor_->ConstantsDigest()));
  if (skipped) {
    ++totals_.skipped;
  } else if (info.is_resolve) {
    ++totals_.resolves;
    ++split_frame_.resolves;
    if (authoritative() && destination && options_.readback != Options::Readback::kNone) {
      writeback_pending_ = true;
      // How this resolve is made: the copy, its source surface, and the pass's last shaders. A
      // destination only counts as resolved "the same way every frame" (and gets the previous
      // copy) while this stays the same.
      using namespace rex::graphics;
      const RegisterFile& regs = *input.regs;
      const auto control = regs.Get<reg::RB_COPY_CONTROL>();
      uint64_t signature = last_draw_shaders_;
      auto mix = [&signature](uint64_t value) {
        signature = (signature ^ value) * 0x9E3779B97F4A7C15ull;
        signature ^= signature >> 29;
      };
      mix(control.value);
      mix(regs[XE_GPU_REG_RB_COPY_DEST_INFO]);
      mix(regs[XE_GPU_REG_RB_COPY_DEST_PITCH]);
      mix(regs[XE_GPU_REG_RB_SURFACE_INFO]);
      mix(control.copy_src_select < 4
              ? regs[reg::RB_COLOR_INFO::rt_register_indices[control.copy_src_select]]
              : regs[XE_GPU_REG_RB_DEPTH_INFO]);
      writeback_signature_ = signature;
    } else if (options_.check_resolves && destination && !authoritative()) {
      using namespace rex::graphics;
      const RegisterFile& regs = *input.regs;
      const auto control = regs.Get<reg::RB_COPY_CONTROL>();
      resolve_check_ = {destination->address, destination->length, input.index,
                        regs[XE_GPU_REG_RB_COPY_DEST_INFO], control.value,
                        control.copy_src_select < 4
                            ? regs[reg::RB_COLOR_INFO::rt_register_indices[control.copy_src_select]]
                            : regs[XE_GPU_REG_RB_DEPTH_INFO]};
      resolve_check_pending_ = true;
    }
  } else {
    ++totals_.draws;
  }
  if (!info.is_resolve) {
    last_draw_shaders_ = info.vertex_shader_hash * 0x9E3779B97F4A7C15ull ^ info.pixel_shader_hash;
  }
  if (skipped && std::string(skipped) == "device lost") DeviceLost();
  totals_.record += TicksToNs(__rdtsc() - start);
  if (recording_inline_) recording_inline_ticks_ += __rdtsc() - start;
}

void ShadowRenderer::LateChanged() {
  uint64_t min_fence = UINT64_MAX;
  bool unguarded = false;
  for (const LateWriteback& w : late_writebacks_) {
    if (!w.readback.video) min_fence = std::min(min_fence, w.readback.fence);
    unguarded = unguarded || (!w.readback.video && !w.guarded);
  }
  late_min_fence_.store(min_fence, std::memory_order_relaxed);
  late_unguarded_.store(unguarded, std::memory_order_relaxed);
  late_count_.store(late_writebacks_.size(), std::memory_order_relaxed);
}

void ShadowRenderer::LandLocked(const LateWriteback& w) {
  uint8_t* guest = options_.memory->TranslatePhysical(w.readback.address);
  const uint8_t* bytes =
      w.readback.video ? (w.host ? w.host->data() : nullptr) : w.readback.bytes;
  if (!guest || !bytes) return;
  recording_landings_.fetch_add(1, std::memory_order_relaxed);  // (the split's checks)
  // All of the copy but what newer write-backs wrote since (SupersedeLateWritebacks).
  const uint32_t first = w.readback.address, last = first + w.readback.length;
  auto skip = w.superseded;
  std::sort(skip.begin(), skip.end());
  uint32_t at = first;
  for (const auto& [begin, end] : skip) {
    if (begin > at) std::memcpy(guest + (at - first), bytes + (at - first), begin - at);
    at = std::max(at, end);
  }
  if (at < last) std::memcpy(guest + (at - first), bytes + (at - first), last - at);
}

void ShadowRenderer::WatchReads(uint32_t address, uint32_t length, bool watch) {
  const auto start = Clock::now();
  options_.memory->WatchPhysicalMemoryReads(address, length, watch);
  first_touch_stats_.watch_calls.fetch_add(1, std::memory_order_relaxed);
  first_touch_stats_.watch_ns.fetch_add(
      uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count()),
      std::memory_order_relaxed);
}

void ShadowRenderer::UnwatchUncovered(const std::vector<std::pair<uint32_t, uint32_t>>& ranges) {
  constexpr uint32_t kPage = 4096;
  for (const auto& [begin, end] : ranges) {
    if (begin >= end) continue;
    const uint32_t first = begin & ~(kPage - 1);
    const uint32_t last_page_end = (end + kPage - 1) & ~(kPage - 1);
    // Every page still under one pending write-back (the newer write-back of the same destination,
    // every frame with the copies kept in video memory): nothing to do.
    if (std::any_of(late_writebacks_.begin(), late_writebacks_.end(), [&](const LateWriteback& w) {
          return w.guarded && w.readback.address <= first + kPage - 1 &&
                 w.readback.address + w.readback.length >= last_page_end - kPage + 1;
        })) {
      continue;
    }
    uint32_t run = UINT32_MAX;
    for (uint32_t page = first; page < end; page += kPage) {
      bool covered = false;
      for (const LateWriteback& w : late_writebacks_) {
        if (w.guarded && w.readback.address < page + kPage &&
            w.readback.address + w.readback.length > page) {
          covered = true;
          break;
        }
      }
      if (covered) {
        if (run != UINT32_MAX) WatchReads(run, page - run, false);
        run = UINT32_MAX;
      } else if (run == UINT32_MAX) {
        run = page;
      }
    }
    if (run != UINT32_MAX) {
      const uint32_t last = (end + kPage - 1) & ~(kPage - 1);
      WatchReads(run, last - run, false);
    }
  }
}

void ShadowRenderer::WriteLateWritebacks() {
  auto lock = rex::thread::global_critical_region::AcquireDirect();
  std::vector<std::pair<uint32_t, uint32_t>> landed;
  std::erase_if(late_writebacks_, [&](const LateWriteback& w) {
    // A copy kept in video memory lands only when read.
    if (w.readback.video || !w.readback.fence_object ||
        w.readback.fence_object->completed() < w.readback.fence) {
      return false;
    }
    LandLocked(w);
    if (w.guarded) {
      landed.emplace_back(w.readback.address, w.readback.address + w.readback.length);
      first_touch_stats_.cp_landed.fetch_add(1, std::memory_order_relaxed);
    }
    if (options_.on_writeback) {
      options_.on_writeback(w.readback.address, w.readback.length, frame_ + 1, false);
    }
    return true;
  });
  LateChanged();
  UnwatchUncovered(landed);
}

void ShadowRenderer::LandLateWritebacks(uint32_t begin, uint32_t end, LandReason why) {
  // The copies are on their way (submitted when recorded): waited for without the global critical
  // region (the guest's kernel calls take it), then landed under it - with any newer one there
  // the command processor added meanwhile, so the range is current when this returns. Copies in
  // video memory are read into the CPU's reach first, also without the lock; a read
  // whose write-back gave way meanwhile is not used (its slot may hold a newer copy by then).
  const bool video_too = why != LandReason::kUpload;
  // The executor's uploads leave a guarded copy the GPU has not
  // made yet in place (HeldParts) instead of waiting for it.
  const bool made_only = why == LandReason::kUpload && options_.writeback_no_stall;
  // Whether the GPU has made a guarded copy, for the uploads' test: its fence read once a pass of
  // the loop below, not once a write-back (an ioctl each on Linux, for every pending write-back at
  // every upload). Read at the pass's first test, so a "made" is never
  // early; a copy the GPU finishes later in the pass is "not made yet", which leaves it in place
  // as a moment earlier would have (its pages stay read-watched: nothing else sees the difference).
  const gfx::Fence* made_fence = nullptr;
  uint64_t made_value = 0;
  auto made = [&](const LateWriteback& w) {
    if (w.readback.fence_object.get() != made_fence) {
      made_fence = w.readback.fence_object.get();
      made_value = made_fence->completed();
    }
    return made_value >= w.readback.fence;
  };
  auto overlaps = [&](const LateWriteback& w) {
    const uint32_t first = w.readback.address, last = first + w.readback.length;
    if (made_only && w.in_shared && w.guarded && !w.readback.video && w.readback.fence_object &&
        !made(w)) {
      return false;
    }
    return last > begin && first < end && (video_too || !w.readback.video);
  };
  auto same_copy = [](const exec::Executor::LateReadback& a,
                      const exec::Executor::LateReadback& b) {
    return a.key == b.key && a.slot == b.slot && a.fence == b.fence && a.video == b.video;
  };
  uint64_t waited_ns = 0;
  for (;;) {
    made_fence = nullptr;  // read anew each pass (a pass after a wait sees what it waited for)
    std::vector<std::pair<std::shared_ptr<gfx::Fence>, uint64_t>> waits;
    std::vector<exec::Executor::LateReadback> reads;
    {
      auto lock = rex::thread::global_critical_region::AcquireDirect();
      for (const LateWriteback& w : late_writebacks_) {
        if (!overlaps(w) || !w.readback.fence_object) continue;
        if (w.readback.video) {
          if (!w.host) reads.push_back(w.readback);
        } else if (w.readback.fence_object->completed() < w.readback.fence) {
          waits.emplace_back(w.readback.fence_object, w.readback.fence);
        }
      }
      if (waits.empty() && reads.empty()) {
        std::vector<std::pair<uint32_t, uint32_t>> landed;
        uint32_t count = 0, video = 0, logged_first = 0, logged_last = 0;
        std::erase_if(late_writebacks_, [&](const LateWriteback& w) {
          if (!overlaps(w)) return false;
          const uint32_t first = w.readback.address, last = first + w.readback.length;
          LandLocked(w);
          if (w.guarded) landed.emplace_back(first, last);
          if (!count++) logged_first = first, logged_last = last;
          if (split_csv_ && why == LandReason::kTouch) {
            const uint64_t age = split_frame_now_.load(std::memory_order_relaxed) - w.added_frame;
            split_touches_[std::min<uint64_t>(age, 2)].fetch_add(1, std::memory_order_relaxed);
          }
          // FM4_DEBUG_NO_CPU_READ_MARKS=1 (test aid): touches leave no mark, so a
          // destination written back without a copy stays so after a read (a later reader meets the
          // copyless write-back as the first one did).
          static const bool no_marks = FM4_TEST_ENV("FM4_DEBUG_NO_CPU_READ_MARKS") != nullptr;
          // Any touch, copy or not, keeps the destination out of the burst rule for good.
          if (why == LandReason::kTouch && !no_marks && touched_ever_.insert(w.base_key).second) {
            cpu_read_generation_.fetch_add(1, std::memory_order_relaxed);
          }
          if (w.readback.video) {
            ++video;
            // Read by something other than the executor's uploads: this destination's next copies
            // go to readback buffers (a CPU reader would otherwise wait for one every frame).
            if (why == LandReason::kTouch && !no_marks) {
              cpu_read_keys_[w.readback.key] = Clock::now();
              cpu_read_generation_.fetch_add(1, std::memory_order_relaxed);
              // Written back with a copy from now on.
              if (cpu_read_ever_.insert(w.base_key).second && w.readback.shared) {
                REXLOG_INFO("[shadow] the CPU read {:08X}+{:X}, written back without a copy until now "
                            "(key {:016X}): copies from now on",
                            w.readback.address, w.readback.length, w.readback.key);
              }
            }
          } else if (why == LandReason::kTouch) {
            // Still read: the mark stays.
            if (auto it = cpu_read_keys_.find(w.readback.key); it != cpu_read_keys_.end()) {
              it->second = Clock::now();
            }
          }
          return true;
        });
        cpu_read_count_.store(cpu_read_keys_.size(), std::memory_order_relaxed);
        LateChanged();
        UnwatchUncovered(landed);
        // A touch: whatever stays watched in the range without a write-back to come is let go
        // (else the access would fault again for nothing).
        if (why == LandReason::kTouch) UnwatchUncovered({{begin, end}});
        if (why == LandReason::kTouch) {
          first_touch_stats_.touch_landed.fetch_add(count, std::memory_order_relaxed);
          first_touch_stats_.touch_wait_ns.fetch_add(waited_ns, std::memory_order_relaxed);
          first_touch_stats_.touches_all.fetch_add(1, std::memory_order_relaxed);
          first_touch_stats_.touch_wait_all_ns.fetch_add(waited_ns, std::memory_order_relaxed);
          if (split_csv_) split_touch_wait_ns_.fetch_add(waited_ns, std::memory_order_relaxed);
        } else if (why == LandReason::kSlot) {
          first_touch_stats_.slot_landed.fetch_add(count, std::memory_order_relaxed);
        }
        // The first touches: who touched, and how long it waited.
        static std::atomic<uint32_t> logged{0};
        if (why == LandReason::kTouch && count &&
            logged.fetch_add(1, std::memory_order_relaxed) < 24) {
          const auto* state = rex::runtime::ThreadState::Get();
          const bool guest = state && state->context();
          const uint32_t thread = GetCurrentThreadId();
          REXLOG_INFO("[shadow] first touch of {:08X}+{:X} (write-back {:08X}+{:X}{}{}) by {} "
                      "thread {:X}{}; waited {:.2f} ms",
                      begin, end - begin, logged_first, logged_last - logged_first,
                      count > 1 ? fmt::format(" and {} more", count - 1) : std::string(),
                      video ? fmt::format(", {} from video memory", video) : std::string(),
                      thread == command_thread_.load(std::memory_order_relaxed)
                          ? "the command processor's"
                      : guest ? "guest"
                              : "host",
                      thread,
                      guest ? fmt::format(", lr {:08X}", uint32_t(state->context()->lr))
                            : std::string(),
                      double(waited_ns) / 1e6);
        }
        return;
      }
    }
    // A touch by the command processor's own thread outside this renderer's calls - host code
    // reading guest memory between draws: the frame recorder's F10 dump, shader loads. A copy
    // recorded in the open command list (a copyless write-back's resolve, Executor::SharedReadback)
    // is done only once that list is submitted, which only this thread does: the wait would never
    // end (F10 froze the renderer). The list goes to the GPU first (an open viz query is
    // cut, answered "visible", as at any submission). Inside this renderer's own calls the executor
    // may be mid-draw: no submission there.
    if (why == LandReason::kTouch && executor_ &&
        GetCurrentThreadId() == command_thread_.load(std::memory_order_relaxed) && !observer_depth_) {
      // Split: the recording thread may hold the executor (and the open list): it finishes first.
      if (recording_) recording_->Drain();
      uint64_t needed = 0;
      for (const auto& [fence, value] : waits) needed = std::max(needed, value);
      for (const exec::Executor::LateReadback& r : reads) needed = std::max(needed, r.fence);
      if (needed > executor_->submitted_fence_value()) {
        static std::atomic<uint32_t> submit_logged{0};
        if (submit_logged.fetch_add(1, std::memory_order_relaxed) < 8) {
          REXLOG_INFO("[shadow] frame {}: the command processor's thread read {:08X}+{:X}, a "
                      "write-back still in the open command list: submitted first",
                      frame_, begin, end - begin);
        }
        if (!executor_->Submit()) {
          DeviceLost();
          return;
        }
      }
    }
    const auto wait_start = Clock::now();
    for (const auto& [fence, value] : waits) fence->Wait(value);
    for (const exec::Executor::LateReadback& r : reads) {
      auto host = std::make_shared<std::vector<uint8_t>>(r.length);
      const bool read = snapshot_reader_ &&
                        snapshot_reader_->Read(r.buffer.get(), r.shared ? r.address : 0, r.length, r.fence_object.get(),
                                               r.fence, host->data());
      auto lock = rex::thread::global_critical_region::AcquireDirect();
      std::vector<std::pair<uint32_t, uint32_t>> dropped;
      std::erase_if(late_writebacks_, [&](LateWriteback& w) {
        if (!same_copy(w.readback, r)) return false;
        if (read) {
          w.host = host;
          return false;
        }
        // The device failed: nothing can provide these bytes (as on a lost device).
        if (w.guarded) dropped.emplace_back(w.readback.address, w.readback.address + w.readback.length);
        return true;
      });
      if (!read) {
        REXLOG_ERROR("[shadow] the write-back of {:08X}+{:X} could not be read from video memory; "
                     "dropped",
                     r.address, r.length);
        LateChanged();
        UnwatchUncovered(dropped);
      }
      first_touch_stats_.video_read.fetch_add(1, std::memory_order_relaxed);
    }
    const uint64_t ns = uint64_t(
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - wait_start).count());
    waited_ns += ns;
    static const bool log_waits = FM4_TEST_ENV("FM4_DEBUG_WRITEBACK_WAIT_LOG") != nullptr;
    if (log_waits && ns > 1000000) {
      static constexpr const char* kWhy[] = {"touch", "slot", "all", "upload"};
      REXLOG_INFO("[wbwait] frame {}: {} waited {:.2f} ms for {:08X}+{:X} ({} fences, {} reads)",
                  frame_, kWhy[size_t(why)], ns / 1e6, begin, end - begin, waits.size(), reads.size());
    }
    if (!reads.empty()) first_touch_stats_.video_read_ns.fetch_add(ns, std::memory_order_relaxed);
  }
}

void ShadowRenderer::HeldParts(uint32_t begin, uint32_t end,
                               std::vector<exec::MemorySource::HeldPart>* held) {
  held->clear();
  if (!late_count_.load(std::memory_order_relaxed)) return;
  // Write-backs in readback buffers there land; what stays pending is in video memory, or a
  // guarded copy into a readback buffer the GPU has not made yet: the shared memory itself still
  // holds its bytes - the copy was taken from there, and any later resolve over the range took the
  // part over (`superseded`), any upload there would have landed it - so it is left in place
  // instead of waited for (the wait was for the whole frame queued on the GPU, ~10 ms at 4K). Only
  // the command processor thread adds write-backs, so none appears meanwhile; one a touch lands
  // meanwhile is in guest memory as in its copy, which is still read (or left in place) here.
  LandLateWritebacks(begin, end, LandReason::kUpload);
  auto lock = rex::thread::global_critical_region::AcquireDirect();
  for (const LateWriteback& w : late_writebacks_) {
    const uint32_t first = std::max(w.readback.address, begin);
    const uint32_t last = std::min(w.readback.address + w.readback.length, end);
    // A write-back without a copy: the shared memory holds its bytes too.
    const bool in_place = w.readback.shared ||
                          (options_.writeback_no_stall && !w.readback.video && w.guarded && w.in_shared);
    if ((!w.readback.video && !in_place) || first >= last) continue;
    // Its parts no newer write-back took over (those are the newer one's, or in guest memory).
    std::vector<std::pair<uint32_t, uint32_t>> parts = {{first, last}};
    for (const auto& [s_begin, s_end] : w.superseded) {
      std::vector<std::pair<uint32_t, uint32_t>> remaining;
      for (const auto& [p_begin, p_end] : parts) {
        if (s_end <= p_begin || s_begin >= p_end) {
          remaining.push_back({p_begin, p_end});
          continue;
        }
        if (p_begin < s_begin) remaining.push_back({p_begin, s_begin});
        if (s_end < p_end) remaining.push_back({s_end, p_end});
      }
      parts = std::move(remaining);
    }
    for (const auto& [p_begin, p_end] : parts) {
      held->push_back({p_begin, p_end, w.readback.key, w.readback.slot, w.readback.fence,
                       w.readback.address, in_place,
                       w.detached ? w.readback.buffer : gfx::Ref<gfx::Resource>()});
    }
  }
  std::sort(held->begin(), held->end(),
            [](const exec::MemorySource::HeldPart& a, const exec::MemorySource::HeldPart& b) {
              return a.start < b.start;
            });
}

// The SDK's read-watch callback: the guest (or host code) touches a watched page - any thread,
// without the SDK holding the global critical region.
void ShadowRenderer::ProvideGuestMemory(void* context, uint32_t physical_address, uint32_t length) {
  static_cast<ShadowRenderer*>(context)->LandLateWritebacks(physical_address,
                                                            physical_address + length,
                                                            LandReason::kTouch);
}

void ShadowRenderer::LandReadbackSlot(uint64_t key, bool all_slots) {
  if (!late_count_.load(std::memory_order_relaxed)) return;
  const uint32_t slot = executor_->ReadbackNextSlot(key);
  // A copy in video memory not read yet: landing it here read it into the CPU's
  // reach, a wait for the GPU's queue - for the copy, and where the device has no transfer queue (the
  // Steam Deck's RADV) for every frame queued after it as well: 10-70 ms there, more often the
  // further the command thread runs ahead. Instead the slot gets a new buffer (DetachVideoCopy)
  // and the write-back stays pending in its own: still read-watched, landed at a touch, taken by
  // uploads, superseded by the next write-back there - all as it would have been from the slot.
  // At most kMaxDetached at once; beyond that, landed here as before. FM4_DEBUG_DETACH_VIDEO=0 (a
  // test aid): never.
  static const bool detach_enabled = [] {
    const char* v = FM4_TEST_ENV("FM4_DEBUG_DETACH_VIDEO");
    return !(v && std::strcmp(v, "0") == 0);
  }();
  bool detach = false;
  uint64_t detach_fence = 0;
  if (!all_slots && detach_enabled) {
    auto lock = rex::thread::global_critical_region::AcquireDirect();
    size_t detached = 0;
    for (const LateWriteback& w : late_writebacks_) {
      detached += w.detached;
      if (w.readback.key == key && w.readback.slot == slot && w.readback.video && !w.readback.shared &&
          !w.host && !w.detached) {
        detach = true;
        detach_fence = w.readback.fence;
      }
    }
    if (detach && detached >= kMaxDetached) {
      detach = false;
      ++totals_.detach_fallbacks;
    }
  }
  if (detach && executor_->DetachVideoCopy(key, slot)) {
    auto lock = rex::thread::global_critical_region::AcquireDirect();
    size_t detached = 0;
    for (LateWriteback& w : late_writebacks_) {
      if (w.readback.key == key && w.readback.slot == slot && w.readback.video && !w.readback.shared &&
          w.readback.fence == detach_fence) {
        w.detached = true;
      }
      detached += w.detached;
    }
    ++totals_.detached;
    totals_.detached_peak = std::max<uint64_t>(totals_.detached_peak, detached);
  }
  std::vector<std::pair<uint32_t, uint32_t>> ranges;
  {
    auto lock = rex::thread::global_critical_region::AcquireDirect();
    for (const LateWriteback& w : late_writebacks_) {
      if (w.readback.key == key && (all_slots || (w.readback.slot == slot && !w.detached))) {
        ranges.emplace_back(w.readback.address, w.readback.address + w.readback.length);
      }
    }
  }
  for (const auto& [begin, end] : ranges) LandLateWritebacks(begin, end, LandReason::kSlot);
}

void ShadowRenderer::AddLateWriteback(exec::Executor::LateReadback late, uint64_t base_key,
                                      bool guarded, bool in_shared) {
  auto lock = rex::thread::global_critical_region::AcquireDirect();
  const uint32_t begin = late.address, end = begin + late.length;
  // Watched before anything older there stops being so: no moment without either guard.
  if (guarded) WatchReads(begin, end - begin, true);
  late_writebacks_.push_back({std::move(late), base_key, {}, guarded, nullptr, in_shared});
  late_writebacks_.back().added_frame = frame_;
  SupersedeLateWritebacks(begin, end, &late_writebacks_.back());
  LateChanged();
}

void ShadowRenderer::FinishLateWritebacks(bool land) {
  if (!late_count_.load(std::memory_order_relaxed)) return;
  if (land) {
    LandLateWritebacks(0, UINT32_MAX, LandReason::kAll);
    return;
  }
  auto lock = rex::thread::global_critical_region::AcquireDirect();
  std::vector<std::pair<uint32_t, uint32_t>> dropped;
  for (const LateWriteback& w : late_writebacks_) {
    if (w.guarded) dropped.emplace_back(w.readback.address, w.readback.address + w.readback.length);
  }
  late_writebacks_.clear();
  LateChanged();
  UnwatchUncovered(dropped);
}

// Newer bytes for a range supersede late write-backs still pending there, not only those of the
// same destination: one of another (overlapping) destination would otherwise land later and put
// its older bytes over these (seen: the bloom chain's 64x32 level's late copy over the 32x32 level
// resolved after it to the same address, 1BD65000, seen with motion interpolation's replays).
void ShadowRenderer::SupersedeLateWritebacks(uint32_t begin, uint32_t end,
                                             const LateWriteback* except) {
  // FM4_DEBUG_LATE_OVERWRITE=1: as before the fix (only a late write-back of the same destination
  // gives way) - testing.
  static const bool old_behaviour = FM4_TEST_ENV("FM4_DEBUG_LATE_OVERWRITE") != nullptr;
  for (LateWriteback& w : late_writebacks_) {
    if (&w == except) continue;
    const uint32_t first = w.readback.address, last = first + w.readback.length;
    if (last <= begin || first >= end) continue;
    if (!old_behaviour) w.superseded.emplace_back(std::max(first, begin), std::min(last, end));
    if (first != begin || last != end) {
      ++totals_.late_superseded;
      if (totals_.late_superseded <= 8) {
        REXLOG_INFO("[shadow] frame {}: the late write-back of {:08X}+{:X} gives way to the newer "
                    "write-back of {:08X}+{:X} where they overlap",
                    frame_, first, last - first, begin, end - begin);
      }
    }
  }
  std::vector<std::pair<uint32_t, uint32_t>> dropped;
  std::erase_if(late_writebacks_, [&](const LateWriteback& w) {
    if (&w == except) return false;
    const uint32_t first = w.readback.address, last = first + w.readback.length;
    const bool drop = old_behaviour ? first == begin && last == end : begin <= first && last <= end;
    if (drop && w.guarded) dropped.emplace_back(first, last);
    return drop;
  });
  LateChanged();
  UnwatchUncovered(dropped);
}

void ShadowRenderer::RefreshCpuReads() {
  const uint64_t generation = cpu_read_generation_.load(std::memory_order_relaxed);
  if (generation == cpu_read_seen_generation_) return;
  auto lock = rex::thread::global_critical_region::AcquireDirect();
  cpu_read_seen_.clear();
  for (const auto& entry : cpu_read_keys_) cpu_read_seen_.insert(entry.first);
  cpu_read_ever_seen_ = cpu_read_ever_;
  touched_ever_seen_ = touched_ever_;
  cpu_read_seen_generation_ = generation;
}
bool ShadowRenderer::RendersDraws() {
  if (!authoritative()) return false;
  // Split: the recording thread may hold the executor - it lands the made write-backs after its own
  // draws; only a draw run here (a resolve, the recording thread idle) goes on.
  if (recording_ && !recording_inline_) return true;
  const uint64_t start = recording_ ? __rdtsc() : 0;
  LandMadeWritebacks();
  bool renders = true;
  if (writeback_pending_) {
    writeback_pending_ = false;
    renders = WriteBackResolve();
  }
  if (recording_) recording_inline_ticks_ += __rdtsc() - start;
  return renders;
}

void ShadowRenderer::LandMadeWritebacks() {
  // (Per draw: only once the GPU has made the oldest pending copy. Copies kept
  // in video memory never land here: with only those pending there is nothing to
  // ask the GPU's fence for - a driver call every draw, ~1.5 % of the thread, a
  // copy lands here up to that much later, which nothing sees - its pages stay
  // read-watched until it lands, and a touch lands it at once, waiting for the
  // copy with the fence read anew. With an unguarded one pending - a guest read
  // would not wait for it - the fence is read every time.)
  if (const uint64_t min_fence = late_min_fence_.load(std::memory_order_relaxed);
      min_fence != UINT64_MAX && late_count_.load(std::memory_order_relaxed) &&
      (late_unguarded_.load(std::memory_order_relaxed) ? executor_->completed_fence_value()
                                                       : executor_->completed_fence_value_recent()) >=
          min_fence) {
    WriteLateWritebacks();
  }
}

bool ShadowRenderer::WriteBackResolve() {
  const auto start = Clock::now();
  // Keyed like the SDK's readback buffers: the destination extent, and the pass in the frame
  // (bits 26-31 of the length half) so a destination resolved several times a frame gets each
  // pass's own previous copy. Delayed ("fast") only for a destination resolved the same way (same
  // signature: copy, source surface, the pass's last shaders) within the last 8 frames - steady
  // output such as the exposure measurement every frame, the two frontbuffers every other frame,
  // reflection faces every fourth, which the CPU reads a frame late anyway. Anything else is
  // written exactly: one-off resolves (the 128 buffers rendered while a race loads and read back
  // one by one) and the first resolve of a new scene, whose previous copy would be another
  // scene's (the missing road at a race start; SDK patches 31-32 only checked the 8 frames, which
  // let a pre-race scene's copy through).
  uint32_t address = 0, length = 0;
  const uint8_t* bytes = nullptr;
  bool delayed = false;
  {
    const uint64_t base_key = uint64_t(resolved_.back().first) << 32 |
                              uint32_t(resolved_.back().second - resolved_.back().first);
    const uint64_t key = base_key ^ uint64_t(std::min(writeback_passes_[base_key]++, 63u)) << 26;
    const uint64_t now = frame_ + 1;
    auto [it, first_time] = writeback_last_frame_.try_emplace(key, LastResolve{now, 0});
    const bool repeated = !first_time && it->second.frame + 8 >= now &&
                          it->second.signature == writeback_signature_;
    // Not first and not repeated: resolved by a changed pass, or after a gap of more than 8 frames.
    const bool changed = !first_time && !repeated;
    // FM4_DEBUG_LATE_CHANGED=1 (testing): destinations resolved again by a changed pass or after a
    // gap are written back once the GPU has made the copy, from the next resolve or swap on,
    // unguarded (with motion interpolation's replays, removed, the small ones were).
    static const bool late_all = FM4_TEST_ENV("FM4_DEBUG_LATE_CHANGED") != nullptr;
    const bool late_small = changed && late_all;
    if (!repeated && !late_small) {
      ExactReadbacks& why = exact_readbacks_[base_key];
      if (first_time) {
        ++why.first;
      } else if (it->second.frame + 8 < now) {
        ++why.gap;
        why.last_gap = now - it->second.frame;
      } else {
        ++why.changed;
      }
      static const bool log_exact = FM4_TEST_ENV("FM4_DEBUG_WRITEBACK_WAIT_LOG") != nullptr;
      if (log_exact && !first_time) {
        REXLOG_INFO("[wbwait] frame {}: exact write-back of {:08X}+{:X} (key {:016X}): {}", frame_ + 1,
                    resolved_.back().first, resolved_.back().second - resolved_.back().first, key,
                    it->second.frame + 8 < now ? fmt::format("after {} frames", now - it->second.frame)
                                               : std::string("changed pass"));
      }
    }
    it->second = {now, writeback_signature_};
    // RequestExactWritebacks (BigShot): as readback = full meanwhile.
    const bool delayed_mode = options_.readback == Options::Readback::kDelayed &&
                              !exact_writebacks_.load(std::memory_order_relaxed);
    delayed = delayed_mode && repeated;
    // A large destination resolved again the same way that nothing but the GPU
    // has ever read (the scene's colour and depth, the post chain's full-screen copies - never read
    // by the CPU in the benchmark replay) gets no copy: its range is watched
    // as for a copy in video memory, and a read takes the bytes from the shared memory (the newest
    // resolve's there, where a copy would have given the one before) - and marks it, so that it is
    // written back with a copy every time from then on. Its earlier copies are let go when it starts
    // (none may stand for it later).
    // Only after kSkipAfter write-backs in a row made that way (not a loading screen's buffers).
    uint32_t delayed_run = 0;
    if (delayed) {
      delayed_run = ++delayed_runs_[key];
    } else {
      delayed_runs_.erase(key);
    }
    // (kSkipAfterTotal, above): a destination written back in bursts; not its first
    // write-back, the CPU's read state checked below as for stage 12's rule.
    const uint32_t total = ++writeback_totals_[key];
    const bool burst_rule = skip_bursts_ && delayed_mode && !first_time &&
                            total > kSkipAfterTotal;
    if ((delayed || burst_rule) && video_writeback_ && skip_writebacks_ &&
        (delayed_run > kSkipAfter || burst_rule)) {
      RefreshCpuReads();
      const uint32_t extent = resolved_.back().second - resolved_.back().first;
      const bool by_bursts = !(delayed && delayed_run > kSkipAfter);
      if (extent >= kSkipMinBytes && !cpu_read_ever_seen_.contains(base_key) && !cpu_read_seen_.contains(key) &&
          (!by_bursts || !touched_ever_seen_.contains(base_key))) {
        if (static uint32_t bursts_logged = 0; by_bursts && !skipped_keys_.contains(key) && bursts_logged++ < 32) {
          REXLOG_INFO("[shadow] frame {}: the write-back of {:08X}+{:X} (key {:016X}) makes no copy: written back "
                      "{} times in bursts, never touched by the CPU",
                      frame_, resolved_.back().first, extent, key, total);
        }
        if (skipped_keys_.insert(key).second) {
          // Its copies so far stand for nothing from now on (the pending one gives way below).
          executor_->ForgetReadbackCopies(key);
          static uint32_t logged = 0;
          if (logged++ < 32) {
            REXLOG_INFO("[shadow] frame {}: the write-back of {:08X}+{:X} (key {:016X}) makes no copy: "
                        "nothing but the GPU has read it",
                        frame_, resolved_.back().first, extent, key);
          }
        }
        exec::Executor::LateReadback shared;
        if (executor_->SharedReadback(key, &shared)) {
          AddLateWriteback(std::move(shared), base_key, true, true);
          ++totals_.copyless;
          ++split_frame_.wb_copyless;
        }
        totals_.writeback += Clock::now() - start;
        return true;
      }
    }
    if (static uint32_t again_logged = 0; skipped_keys_.erase(key) && again_logged++ < 32) {
      REXLOG_INFO("[shadow] frame {}: the write-back of {:08X}+{:X} (key {:016X}) makes copies again",
                  frame_, resolved_.back().first, resolved_.back().second - resolved_.back().first, key);
    }
    // Exact write-backs at the first touch: the copy goes to the GPU at once, the range
    // is read-watched, and the bytes land once the GPU has made them (the next resolve or swap) -
    // or when the guest, or host code through the SDK, first touches the range: that access waits
    // for the copy and sees the bytes, as it would have after an exact write-back. Nothing waits
    // here for the GPU's queue.
    // Not inside a viz query: the copy's submission would cut it (answered "visible", its
    // conditional draws would render) - such a write-back is made as earlier (waited for,
    // which cuts the query as it always did; or late and unguarded).
    const bool first_touch = first_touch_ && !executor_->viz_query_open();
    if (!delayed && (first_touch || late_small)) {
      LandReadbackSlot(key);
      exec::Executor::LateReadback late;
      if (executor_->ReadbackResolveLate(key, &late)) {
        // On its way without the command processor: a touch may wait for it from any thread
        // while this one waits for the guest.
        const auto submit_start = Clock::now();
        const bool submitted = !first_touch || executor_->Submit();
        if (first_touch) totals_.writeback_submit += Clock::now() - submit_start;
        if (!submitted) {
          DeviceLost();
        } else {
          AddLateWriteback(std::move(late), base_key, first_touch, first_touch);
          ++(first_touch ? totals_.first_touch : totals_.late_writebacks);
          ++split_frame_.wb_first_touch;
        }
      }
      totals_.writeback += Clock::now() - start;
      return true;
    }
    // Delayed write-backs kept in video memory. The copy before this one goes into
    // guest memory as before - but one in video memory only once something reads its range: the
    // range is read-watched, the executor's uploads take the copy on the GPU, a touch brings it in
    // first (what is read is what the copy made at once gave). This resolve's copy goes to video
    // memory for the next one, or to a readback buffer for a destination something else read.
    exec::Executor::LateReadback previous;
    if (delayed && video_writeback_ && executor_->ReadbackPrevious(key, &previous)) {
      // Another thread may wait for it: submitted (it is a frame or more old as a rule).
      if (previous.fence > executor_->submitted_fence_value() && !executor_->Submit()) {
        DeviceLost();
        totals_.writeback += Clock::now() - start;
        return true;
      }
      if (previous.video) {
        AddLateWriteback(previous, base_key, true);
        ++totals_.video;
        ++split_frame_.wb_video;
      } else if (options_.writeback_no_stall &&
                 previous.fence > executor_->completed_fence_value()) {
        // A previous copy in a readback buffer the GPU has not made yet: a destination
        // once read by the CPU, resolved again before the GPU reached its last copy. Waiting here
        // waited for most of the frames queued on the GPU (~10 ms at 4K, the replay's periodic
        // hitches); instead it lands like an exact write-back - once the GPU has made it, or
        // before anything reads the range (a guest read waits for that one copy then).
        AddLateWriteback(previous, base_key, true);
        ++totals_.no_stall;
        ++split_frame_.wb_no_stall;
      } else {
        static const bool log_waits = FM4_TEST_ENV("FM4_DEBUG_WRITEBACK_WAIT_LOG") != nullptr;
        const bool pending = previous.fence > executor_->completed_fence_value();
        const auto wait_start = Clock::now();
        bytes = executor_->ReadbackWait(previous);
        address = previous.address;
        length = previous.length;
        if (log_waits && pending) {
          REXLOG_INFO("[wbwait] frame {}: previous copy of {:08X}+{:X} (key {:016X} slot {}) waited "
                      "{:.2f} ms; read by the CPU {}",
                      frame_, address, length, key, previous.slot,
                      std::chrono::duration<double, std::milli>(Clock::now() - wait_start).count(),
                      cpu_read_seen_.contains(key));
        }
      }
      RefreshCpuReads();
      LandReadbackSlot(key);
      exec::Executor::LateReadback copy;
      executor_->ReadbackResolveLate(key, &copy, !cpu_read_seen_.contains(key));
    } else {
      LandReadbackSlot(key);
      bytes = executor_->ReadbackResolve(key, delayed, &address, &length);
    }
  }
  if (bytes) {
    ++split_frame_.wb_sync;  // into guest memory here and now (FM4_DEBUG_SPLIT_STATS)
    if (uint8_t* guest = options_.memory->TranslatePhysical(address)) {
      // The bytes, then pending late write-backs there give way (guarded ones stay watched until
      // these are in: under the lock). With none there (only this thread adds them), no lock.
      bool overlapped = false;
      if (late_count_.load(std::memory_order_relaxed)) {
        auto lock = rex::thread::global_critical_region::AcquireDirect();
        overlapped = std::any_of(late_writebacks_.begin(), late_writebacks_.end(),
                                 [&](const LateWriteback& w) {
                                   return w.readback.address < address + length &&
                                          w.readback.address + w.readback.length > address;
                                 });
        if (overlapped) {
          std::memcpy(guest, bytes, length);
          SupersedeLateWritebacks(address, address + length);
        }
      }
      if (!overlapped) std::memcpy(guest, bytes, length);
      if (options_.on_writeback) options_.on_writeback(address, length, frame_ + 1, delayed);
      // FM4_DEBUG_WRITEBACK_RANGE=<address>:<length> (hex): log the write-backs into that range,
      // with the time (QueryPerformanceCounter) - to line them up with the CPU's reads (testing).
      static const auto watch = [] {
        std::pair<uint32_t, uint32_t> range{0, 0};
        if (const char* v = FM4_TEST_ENV("FM4_DEBUG_WRITEBACK_RANGE")) {
          std::sscanf(v, "%x:%x", &range.first, &range.second);
        }
        return range;
      }();
      if (watch.second && address < watch.first + watch.second && address + length > watch.first) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        REXLOG_INFO("[shadow] frame {}: write-back {:08X}+{:X} ({}) at qpc {}", frame_, address,
                    length, delayed ? "previous copy" : "exact", now.QuadPart);
      }
    }
  }
  totals_.writeback += Clock::now() - start;
  return true;
}

// The executor failed: this renderer stops (Xenos renders and presents again). If the device
// itself is gone - a driver reset or GPU fault, which takes the SDK's backend with it when the
// device is shared - the embedder hears it with the removal report before the SDK notices.
void ShadowRenderer::DeviceLost() {
  failed_ = true;
  // Pending write-backs are dropped (their copies may never come): nothing waits for them.
  FinishLateWritebacks(false);
  if (!device_->Removed()) {
    REXLOG_ERROR("[shadow] the native renderer failed; it stops, and Xenos renders again");
    return;
  }
  const std::string report = device_->RemovalReport();
  REXLOG_ERROR("[shadow] the {} device was lost; the shadow renderer stops\n  {}",
               d3d12_ ? "D3D12" : "Vulkan", report);
  if (options_.on_device_removed) options_.on_device_removed(report);
}
void ShadowRenderer::OnSwap(const rex::system::GpuSwapInfo& swap) {
  ObserverScope scope(observer_depth_);
  if (failed_) return;
  command_thread_.store(GetCurrentThreadId(), std::memory_order_relaxed);
  if (recording_) {
    // The split: the frame's draws all recorded before the swap (the presenter needs them).
    SplitItem& item = recording_->Next();
    item.kind = SplitItem::Kind::kFrameEnd;
    recording_->Publish(true);
    RecordingDrain();
    if (failed_) return;
  }
#if defined(__linux__)
  // The command thread on a core of its own, and the split's recording thread.
  if (recording_ && recording_placement_) {
    command_core_.SetRecordingThread(recording_tid_.load(std::memory_order_acquire),
                                     uint32_t(recording_placement_));
  }
  command_core_.OnSwap();
#endif
  if (draw_digest_) {
    // One record a swap: 'FM4D', the frame, the draws, then each draw's digest (little-endian).
    const uint32_t head[3] = {0x44344D46u, uint32_t(frame_), uint32_t(draw_digests_.size())};
    std::fwrite(head, 4, 3, draw_digest_);
    std::fwrite(draw_digests_.data(), 8, draw_digests_.size(), draw_digest_);
    draw_digests_.clear();
    if ((frame_ & 63) == 0) std::fflush(draw_digest_);
  }
  // The backend handed the last frame to the presenter after the last swap.
  if (present_image_pending_) WritePresentedImage();
  WriteSequenceImages();
  if (screenshot_pending_) WriteScreenshot();
  CheckPendingResolve();
  if (late_count_.load(std::memory_order_relaxed)) WriteLateWritebacks();
  // FM4_DEBUG_SCALE_STEPS=<frame>:<scale>,... (test aid): resolution scale changes as
  // INTERNAL RESOLUTION's row makes them, at those swaps (a scale 1-7 each).
  static const std::vector<std::pair<uint64_t, uint32_t>> scale_steps = [] {
    std::vector<std::pair<uint64_t, uint32_t>> steps;
    if (const char* v = FM4_TEST_ENV("FM4_DEBUG_SCALE_STEPS")) {
      unsigned long long frame = 0;
      unsigned scale = 0;
      int used = 0;
      while (std::sscanf(v, "%llu:%u%n", &frame, &scale, &used) == 2) {
        steps.emplace_back(frame, scale);
        v += used;
        if (*v != ',') break;
        ++v;
      }
    }
    return steps;
  }();
  for (const auto& [frame, scale] : scale_steps) {
    if (frame == frame_) {
      REXLOG_INFO("[shadow] frame {}: test aid: resolution scale {} requested", frame_, scale);
      RequestResolutionScale(scale, scale);
    }
  }
  // FM4_DEBUG_RASTER_STEPS=<frame>:<raster>,... (test aid): scene raster changes as BASE
  // RESOLUTION's row makes them, at those swaps (a raster as fpk takes a scale: 1, 3/2, 77/40x3/2; 0 none).
  static const std::vector<std::pair<uint64_t, exec::ResolutionScale>> raster_steps = [] {
    std::vector<std::pair<uint64_t, exec::ResolutionScale>> steps;
    if (const char* v = FM4_TEST_ENV("FM4_DEBUG_RASTER_STEPS")) {
      for (std::string_view rest = v; !rest.empty();) {
        const std::string step(rest.substr(0, rest.find(',')));
        rest.remove_prefix(std::min(rest.size(), step.size() + 1));
        const size_t colon = step.find(':');
        exec::ResolutionScale raster;
        if (colon == std::string::npos || !exec::ParseResolutionScale(step.c_str() + colon + 1, &raster)) break;
        steps.emplace_back(std::strtoull(step.c_str(), nullptr, 10), raster);
      }
    }
    return steps;
  }();
  for (const auto& [frame, raster] : raster_steps) {
    if (frame == frame_) {
      REXLOG_INFO("[shadow] frame {}: test aid: scene raster {} requested", frame_, raster.ToString());
      RequestUpscaleRaster(raster.x, raster.y);
    }
  }
  // Frames without draws (a paused loading screen) still pick up settings changes.
  if (draw_index_ == 0) ApplyRequestedSettings();
  if (failed_) return;
  // The shaders the game created since the last swap: the listed pipelines they
  // complete start precompiling, mostly while the game still loads.
  if (options_.take_shader_loads && pipeline_cache_ && pipeline_cache_->WantsShaderLoads()) {
    if (options_.likely_pipelines) {
      const auto [samples, motion] = options_.likely_pipelines();
      pipeline_cache_->SetLikely(samples, motion);
    }
    options_.take_shader_loads(shader_loads_);
    pipeline_cache_->ShaderLoads(shader_loads_);
  }
  // A race's hand-over waits on its loading screen for the precompile of what the settings draw
  // (game\loop_rate.cpp): what is left of it, counted after the shaders the game
  // created up to this swap were taken; the workers at normal priority while it waits.
  if (pipeline_cache_) {
    const bool hold = pipeline_hold_.load(std::memory_order_relaxed);
    if (hold != pipeline_hold_applied_) {
      pipeline_cache_->BoostWorkers(hold);
      pipeline_hold_applied_ = hold;
    }
    pending_pipelines_.store((uint64_t(++pending_swaps_) << 32) | pipeline_cache_->LikelyPending(),
                             std::memory_order_release);
  }
  // Test aids for the failure paths: this renderer stops as on a lost device (Xenos takes over),
  // or the device itself is removed (as a driver reset would; it is the SDK's too when presenting).
  if (options_.debug_fail_frame && frame_ + 1 == options_.debug_fail_frame) {
    FinishLateWritebacks(true);
    failed_ = true;
    REXLOG_ERROR("[shadow] debug: renderer failure simulated at frame {}; the shadow renderer stops",
                 frame_ + 1);
    return;
  }
#if defined(_WIN32)
  if (options_.debug_remove_device_frame && frame_ + 1 == options_.debug_remove_device_frame) {
    Microsoft::WRL::ComPtr<ID3D12Device5> device5;
    if (d3d12_ && SUCCEEDED(d3d12_->device()->QueryInterface(IID_PPV_ARGS(&device5)))) {
      REXLOG_ERROR("[shadow] debug: removing the D3D12 device at frame {}", frame_ + 1);
      device5->RemoveDevice();
    }
  }
#endif
  // Ultrawide: the factor this frame's 3D views were widened by (asked at its first HUD draw).
  frame_wide_ = executor_->HudSqueezeOfFrame();
  // What kind of frame this is - ONE decision per frame: a race is a frame the game presents every
  // vblank (interval 1, the interval it asked for, not the one drawn: replays and menus drawn at 60
  // by FRAME RATE stay non-race frames) that is not a menu's 3D scene.
  const std::function<uint32_t()>& requested = options_.game_requested_interval
                                                   ? options_.game_requested_interval
                                                   : options_.game_present_interval;
  frame_is_race_ = !(requested && requested() >= 2) && !executor_->menu_scene_in_frame();
  // Whether frame generation may run on it: the
  // app's rule (races and replays), else a race frame; never a menu's 3D scene.
  framegen_frame_ = options_.frame_generation_here
                        ? options_.frame_generation_here() && !executor_->menu_scene_in_frame()
                        : frame_is_race_;
  // The game time the frame advanced (frame sequences): frames at 30 that advanced more than the
  // two steps of a steady 30 are the game catching up after a slow frame (its render thread drops
  // one).
  frame_steps_ = options_.game_frame_steps ? options_.game_frame_steps() : 0;
  if (split_csv_) WriteSplitStats();  // the frame that ends here (its draws)
  ++frame_;
  if (split_csv_) {
    split_frame_now_.store(frame_, std::memory_order_relaxed);
    tracker_->SplitStatsFrame(frame_);
  }
  const auto start = Clock::now();
  // Presenting: load the frontbuffer the renderer's resolves wrote into a texture, executed with this frame's
  // work below (before the backend's presentation on the same queue).
  swap_ready_ = false;
  const rex::system::GpuMemoryRange& fb = swap.frontbuffer_texture;
  if (options_.present && swap.registers && fb.length &&
      options_.memory->GetPhysicalHeap()->QueryRangeAccess(fb.address, fb.address + fb.length - 1) !=
          rex::memory::PageAccess::kNoAccess) {
    tracker_->BeginDraw();
    const ir::MemoryRef frontbuffer = {fb.address, fb.length, ir::MemoryKind::kTextureBase, 0,
                                       tracker_->Version(fb.address, fb.length)};
    exec::Textures::BoundTextureInfo texture;
    if (executor_->PrepareSwapTexture(*reinterpret_cast<const RegisterFile*>(swap.registers),
                                      frontbuffer, &texture)) {
      swap_source_ = {};
      SetSwapResource(texture);
      swap_source_.width = texture.width;
      swap_source_.height = texture.height;
      swap_source_.guest_format = uint32_t(texture.guest_format);
      // HDR output: the gamma ramp the presenter would put this frontbuffer through (the HDR
      // picture's SDR part reproduces it), and the frame as an HDR picture - this frame's draws
      // made its tone-map passes (hdr_ was set at the last swap).
      const bool pwl = texture.guest_format == rex::graphics::xenos::TextureFormat::k_2_10_10_10 ||
                       texture.guest_format ==
                           rex::graphics::xenos::TextureFormat::k_2_10_10_10_AS_16_16_16_16;
      UpdateGammaRamp(swap, pwl);
      exec::Textures::BoundTextureInfo shown = texture;
      bool hdr10 = false;
      // Frame generation: a race frame's HUD-less copy, made before ComposeHdr ends the
      // frame's tone-map passes; it goes through what the frame does after it (the side fade, the
      // HDR encoding) - not the overlay, which counts as HUD - or is left out.
      exec::Textures::BoundTextureInfo hudless;
      bool has_hudless = executor_->frame_generation() && framegen_frame_ &&
                         executor_->upscale_active() &&
                         executor_->FrameGenHudless(texture, hdr_.enabled, &hudless);
      if (!hdr_.enabled && executor_->frame_generation()) executor_->EndFrameGenToneMaps();
      if (hdr_.enabled) {
        exec::Textures::BoundTextureInfo composed;
        hdr10 = executor_->ComposeHdr(texture, &composed);
        if (hdr10) shown = composed;
      }
      // An HDR copy goes with an HDR frame only.
      if (hdr_.enabled && !hdr10) has_hudless = false;
      // What the presenter gets: the swap texture, or the copy the last pass over it made.
      const float stretch = executor_->PresentStretch(frame_wide_);
      frame_side_visibility_ = 1.0f;
      // A taller frame (below 16:9): shown k as wide, its rows above and below the
      // centred 16:9 band fading as a wide frame's sides do.
      const bool tall = frame_wide_ > 0.0f && frame_wide_ < 0.999f;
      if (frame_wide_ > 1.001f || tall) {
        swap_source_.display_width = uint32_t(float(texture.width) * frame_wide_ + 0.5f);
        swap_source_.display_height = texture.height;
        // The race loading screen's own wide layout fills the sides itself (black, its
        // bottom line, the spinner): not faded with the loading screens' sides.
        const float visibility = options_.side_visibility && !executor_->loading_layout_in_frame()
                                     ? options_.side_visibility()
                                     : 1.0f;
        frame_side_visibility_ = visibility;
        const float keep = tall ? frame_wide_ : 1.0f / frame_wide_;
        exec::Textures::BoundTextureInfo faded;
        if (visibility < 0.999f &&
            executor_->FadeSwapSides(shown, keep, visibility, &faded, false, tall)) {
          shown = faded;
          exec::Textures::BoundTextureInfo hudless_faded;
          has_hudless = has_hudless && executor_->FadeSwapSides(hudless, keep, visibility,
                                                                &hudless_faded, true, tall);
          if (has_hudless) hudless = hudless_faded;
        }
      }
      // Unequal resolution scales: the frame in its shape from here on.
      exec::Textures::BoundTextureInfo resampled;
      if (executor_->ResampleToShape(shown, frame_wide_, &resampled)) {
        shown = resampled;
        exec::Textures::BoundTextureInfo hudless_resampled;
        has_hudless = has_hudless &&
                      executor_->ResampleToShape(hudless, frame_wide_, &hudless_resampled, true);
        if (has_hudless) hudless = hudless_resampled;
      }
      const uint32_t frame_display_width = swap_source_.display_width;
      const uint32_t frame_display_height = swap_source_.display_height;
      // The overlay last: over the faded sides too. A screenshot's frame goes without it (it is
      // back the frame after).
      const bool screenshot =
          options_.screenshot && options_.capture_presented &&
          screenshot_requested_.exchange(false, std::memory_order_relaxed);
      overlay_lines_.clear();
      if (!screenshot && options_.overlay_text && options_.overlay_text(&overlay_lines_)) {
        // "{RENDER}": the resolution the scene is drawn at, the width it is shown at where the
        // frame was brought to its shape, and the upscaler.
        for (std::string& line : overlay_lines_) {
          const size_t at = line.find("{RENDER}");
          if (at == std::string::npos) continue;
          const exec::ResolutionScale& scale = options_.resolution_scale;
          const bool upscaled = executor_->upscale_active() &&
                                std::string_view(executor_->upscale_name()) != "none";
          const bool below = upscaled && executor_->scene_raster_x();
          std::string render =
              fmt::format("^{}X{}", (below ? executor_->scene_raster_x() : scale.raster_x()).Host(1280),
                          (below ? executor_->scene_raster_y() : scale.raster_y()).Host(720));
          const uint64_t shown_width = device_->TextureDescOf(shown.resource).width;
          if (scale.x != scale.y &&
              shown_width != (below ? executor_->scene_raster_x() : scale.raster_x()).Host(1280)) {
            render += fmt::format(" > ^{}", shown_width);
          }
          if (upscaled) {
            const std::string_view name = executor_->upscale_name();
            render += fmt::format(" ^{}", name.substr(0, name.find(' ')));
            // Generated frames shown now: "DLSS FG".
            if (options_.frame_generation_shown && options_.frame_generation_shown()) render += " FG";
          }
          line.replace(at, 8, render);
        }
        // In the window's shape: the presenter shows that copy without bars.
        const float aspect = options_.output_aspect ? options_.output_aspect() : 0.0f;
        const gfx::TextureDesc before = device_->TextureDescOf(shown.resource);
        exec::Textures::BoundTextureInfo overlaid;
        if (executor_->DrawOverlayText(shown, overlay_lines_, stretch, aspect, &overlaid)) {
          shown = overlaid;
          const gfx::TextureDesc after = device_->TextureDescOf(overlaid.resource);
          if (after.width != before.width || after.height != before.height) {
            swap_source_.display_width = uint32_t(float(after.width) * stretch + 0.5f);
            swap_source_.display_height = after.height;
            has_hudless = false;  // the copy no longer has the frame's shape
          }
        }
      }
      // The in-game guide's backdrop: the frame blurred and darkened under the guide, while it shows
      // and as it fades - the performance read-out with it (nothing sharp of the game's under the guide). Frame
      // generation then gets no HUD-less copy (it would be the sharp frame).
      float backdrop_shown = 0.0f;
      if (options_.backdrop) {
        const Options::Backdrop backdrop = options_.backdrop();
        exec::Textures::BoundTextureInfo blurred;
        if (backdrop.strength > 0.0f &&
            executor_->BlurBackdrop(shown, backdrop.strength, backdrop.radius, backdrop.dim, &blurred)) {
          shown = blurred;
          backdrop_shown = backdrop.strength;
          has_hudless = false;
        }
      }
      if (options_.on_backdrop) options_.on_backdrop(backdrop_shown);
      // HDR: the picture as the HDR10 signal (else this frame goes out in SDR after all).
      if (hdr10) {
        exec::Textures::BoundTextureInfo encoded;
        hdr10 = executor_->EncodeHdr(shown, &encoded);
        if (hdr10) {
          shown = encoded;
        } else if (hdr_failures_logged_++ < 4) {
          REXLOG_WARN("[hdr] frame {}: the HDR10 image could not be made; shown in SDR", frame_);
        }
        if (!hdr10) {
          shown = texture;
          swap_source_.display_width = frame_display_width;
          swap_source_.display_height = frame_display_height;
        }
        exec::Textures::BoundTextureInfo hudless_encoded;
        has_hudless = has_hudless && hdr10 &&
                      executor_->EncodeHdr(hudless, &hudless_encoded, true) &&
                      hudless_encoded.format == gfx::Format::kR10G10B10A2Unorm;
        if (has_hudless) hudless = hudless_encoded;
      }
      swap_source_.hdr10 = hdr10;
      SetSwapResource(shown);
      swap_source_.frame_id = options_.frame_id ? options_.frame_id() : frame_;
#if defined(_WIN32)
      if (has_hudless && d3d12_) {
        swap_source_.hudless_resource = d3d12::Native(hudless.resource);
        swap_source_.hudless_srv_format = uint32_t(hudless.format);
        swap_source_.hudless_srv_mapping = hudless.mapping;
      }
#endif
      // The frame's depth, motion vectors and camera for frame generation (made every frame it is on:
      // the call takes the frame's tone-map mapping; given on for the frames it may run on).
      if (executor_->frame_generation()) {
        exec::FrameGenInputs inputs;
        if (executor_->MakeFrameGenInputs(&inputs) && framegen_frame_ &&
            options_.on_frame_generation_inputs) {
          if (options_.frame_cut && options_.frame_cut()) inputs.reset = true;
          options_.on_frame_generation_inputs(inputs, swap_source_.frame_id);
        }
      }
      swap_ready_ = true;
      if (screenshot) {
        screenshot_pending_ = true;
        screenshot_stretch_ = stretch;
      }
      if (options_.capture_presented &&
          (frame_ == options_.present_image_frame ||
           (options_.present_image_every && frame_ >= options_.present_image_first &&
            frame_ % options_.present_image_every == 0))) {
        present_image_pending_ = frame_;
        present_image_stretch_ = stretch;
      }
      const gfx::TextureDesc desc = device_->TextureDescOf(texture.resource);
      if (desc.width != presented_width_ || desc.height != presented_height_) {
        presented_width_ = desc.width;
        presented_height_ = desc.height;
        REXLOG_INFO("[shadow] presenting a {}x{} texture for the {}x{} frontbuffer", presented_width_,
                    presented_height_, texture.width, texture.height);
      }
    }
  }
  // Authoritative: guest memory holds the renderer's own (delayed) resolves, nothing to compare; only images.
  const bool compare = (options_.compare_every_frames && !authoritative() &&
                        frame_ % options_.compare_every_frames == 0) ||
                       frame_ == options_.image_frame || frame_ == requested_image_frame_ ||
                       ImageEveryFrame();
  // Submitted, not waited for: the GPU finishes the frame while the next is recorded (the sample
  // counts written below are those of the submissions done by now).
  if (compare) {
    Compare(swap);
  } else if (!executor_->Submit()) {
    DeviceLost();
  }
  // The lists that begin from here on are the next frame's.
  if (pass_profiler_ && !failed_) executor_->ProfileFrame(uint32_t(frame_ + 1));
  // At most options_.frames_ahead frames of work queued on the GPU: the command
  // processor waits here for the frame that many swaps back. Without a limit it ran several frames
  // ahead of a busy GPU (the delayed write-backs no longer wait for their copies), and the next
  // wait for a copy waited for all of them (~150 ms in the paint shop at 4K).
  if (!failed_ && options_.frames_ahead > 0) {
    swap_fences_[frame_ % kSwapFences] = executor_->submitted_fence_value();
    if (frame_ >= options_.frames_ahead) {
      const uint64_t fence = swap_fences_[(frame_ - options_.frames_ahead) % kSwapFences];
      // Only a submission this executor has made (any other could never complete).
      if (executor_->completed_fence_value() < fence &&
          fence <= executor_->submitted_fence_value()) {
        const auto wait_start = Clock::now();
        if (!executor_->WaitForGpu(fence)) {
          DeviceLost();
        } else {
          ++totals_.ahead_waits;
          totals_.ahead_wait += Clock::now() - wait_start;
          gpu_wait_all_ += Clock::now() - wait_start;
          if (pass_profiler_) {
            pass_frames_[frame_].ahead_wait_ms +=
                std::chrono::duration<double, std::milli>(Clock::now() - wait_start).count();
          }
        }
      }
    }
  }
  if (!failed_) executor_->EndFrame();
  // HDR output: the frame's HDR10 image, read at the next swap for present-<N> and screenshots;
  // and what the next frame is drawn for.
  hdr_image_ = nullptr;
  if (swap_ready_ && swap_source_.hdr10) {
    hdr_image_ = swap_resource_;
    hdr_image_paper_white_ = hdr_.paper_white_nits;
    hdr_image_peak_ = hdr_.peak_nits;
  }
  if (options_.hdr_output && !failed_) {
    const exec::HdrOutput next = options_.hdr_output();
    if (!(next == hdr_)) {
      if (next.enabled != hdr_.enabled || (next.enabled && hdr_.enabled)) {
        REXLOG_INFO("[hdr] frame {}: {}", frame_ + 1,
                    next.enabled ? fmt::format("HDR10 output, paper white {:.0f} nits, peak {:.0f} "
                                               "nits, highlights above {:.2f} of the game's curve",
                                               next.paper_white_nits, next.peak_nits, next.knee)
                                 : std::string("SDR output (HDR off)"));
      }
      hdr_ = next;
      executor_->set_hdr(next);
    }
  }
  // Frame generation: whether the next frame carries its inputs.
  if (!failed_) {
    const bool framegen = options_.frame_generation && options_.frame_generation();
    if (framegen != framegen_) {
      framegen_ = framegen;
      executor_->set_frame_generation(framegen);
      REXLOG_INFO("[framegen] frame {}: frame generation's inputs {}", frame_ + 1,
                  framegen ? "on (races and replays)" : "off");
    }
  }
  // Temporal upscaling: the next frame's jitter.
  // FM4_DEBUG_CAMERA_CSV=<file> (test aid): the main view's camera of each frame, with
  // when it was swapped and handed to the presenter (GetSwapSource) - a pan's turn per frame against
  // the interval it is shown for. Needs the frame's described draws (REAL WHEELS or an upscaler).
  if (camera_csv_) {
    camera_valid_ = !failed_ && exec::MainCamera(executor_->frame_draws(), camera_eye_, camera_forward_);
    if (camera_views_) camera_views_text_ = exec::DescribeViews(executor_->frame_draws());
    camera_swap_ = Clock::now();
  }
  if (!failed_) executor_->BeginUpscaleFrame(float(swap_interval_ms_));
  WriteSampleCounts();
  totals_.submit += Clock::now() - start;
  ++totals_.frames;
  draw_index_ = 0;
  resolved_.clear();
  writeback_passes_.clear();
  if (frame_ % 60 == 0 && cpu_read_count_.load(std::memory_order_relaxed)) ExpireCpuReads();
  // Readback buffers of destinations not resolved for 600 frames (another screen's) are freed.
  // A few a frame: after a change of scene there are a hundred or more (169 after the
  // benchmark's race start), ~0.15 ms each - all in one frame made it the replay's slowest, ~35 ms.
  if (frame_ % 600 == 0) {
    for (const auto& [key, last] : writeback_last_frame_) {
      if (last.frame + 600 < frame_) stale_readbacks_.push_back(key);
    }
    // The exact write-backs' reasons are for the periodic report; without one, nothing reads them.
    if (!options_.report_every_frames) exact_readbacks_.clear();
  }
  const size_t release_now = options_.writeback_no_stall ? kStaleReadbacksPerFrame : SIZE_MAX;
  for (size_t released = 0; released < release_now && !stale_readbacks_.empty(); ++released) {
    const uint64_t key = stale_readbacks_.front();
    stale_readbacks_.pop_front();
    auto it = writeback_last_frame_.find(key);
    // Resolved again meanwhile: kept.
    if (it == writeback_last_frame_.end() || it->second.frame + 600 >= frame_) continue;
    LandReadbackSlot(key, true);  // write-backs still pending from its buffers first
    executor_->ReleaseReadback(key);
    writeback_last_frame_.erase(it);
    delayed_runs_.erase(key);
    writeback_totals_.erase(key);
  }
  if (recording_) RecordingFrameStats();
  const bool frame_counters = options_.hitch_ms > 0 || options_.on_frame_stats || pass_profiler_;
  if (frame_counters) CheckHitch();
  if (pass_profiler_ && !failed_) CollectGpuPasses();
  if (options_.report_every_frames && frame_ % options_.report_every_frames == 0) Report();
  if (frame_counters) {
    hitch_baseline_ = TakeCounterBaseline();  // after Report, which resets the executor's stats
    hitch_baseline_valid_ = true;
  }
  // Frame sequence recording: what this frame was drawn with (before on_frame_presented moves the
  // game's per-frame answers on to the next frame).
  if (options_.on_sequence_frame) {
    ir::SequenceFrame f;
    f.frame = frame_;
    f.aspect = frame_wide_;
    f.hud_area = options_.hud_area ? options_.hud_area() : 1.0f;
    f.menu_scene = executor_->menu_scene_in_frame();
    f.side_visibility = frame_side_visibility_;
    f.cut = options_.frame_cut && options_.frame_cut();
    f.present_interval = options_.game_present_interval ? options_.game_present_interval() : 1;
    f.frame_steps = frame_steps_;
    f.swap_interval_ms = swap_interval_ms_;
    f.overlay = overlay_lines_;
    options_.on_sequence_frame(f);
  }
  if (options_.on_swap) options_.on_swap(frame_);
  if (options_.on_menu_picture) options_.on_menu_picture(executor_->menu_picture_in_frame());
  if (options_.on_loading_layout) options_.on_loading_layout(executor_->loading_layout_in_frame());
  executor_->BeginHudFrame();
  if (options_.on_frame_presented) options_.on_frame_presented();
}

// Frame pacing: the game loop is paced to fixed
// deadlines, so a frame that came late was followed by one that came early - the loop paying it
// back - and the intervals went short-long-short. Here a frame goes to the presenter no sooner than
// a period after the last one, less a 2 % slack (with which a frame grid that slipped behind the
// loop's catches up again, a fraction of a millisecond a frame): never early, so after a late
// frame the intervals stay even. A frame later than that is handed over at once.
void ShadowRenderer::PaceSwap() {
  const double period = options_.swap_period_ms ? options_.swap_period_ms() : 0.0;
  const Clock::time_point now = Clock::now();
  if (period <= 0.0 || last_handed_ == Clock::time_point{}) {
    last_handed_ = now;
    return;
  }
  const auto due = last_handed_ + std::chrono::nanoseconds(int64_t(period * 0.98 * 1e6));
  // More than two periods since the last (a pause, a load): nothing to keep even.
  if (now >= due || now - last_handed_ > std::chrono::nanoseconds(int64_t(period * 2e6))) {
    last_handed_ = now;
    return;
  }
  const double remaining_ms = std::chrono::duration<double, std::milli>(due - now).count();
  if (remaining_ms > 1.0) {
    if (!pace_timer_) {
      pace_timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                           TIMER_ALL_ACCESS);
    }
    LARGE_INTEGER relative;
    relative.QuadPart = -int64_t((remaining_ms - 0.7) * 1e4);  // 100 ns units; the rest is spun
    if (pace_timer_ && SetWaitableTimerEx(pace_timer_, &relative, 0, nullptr, nullptr, nullptr, 0)) {
      WaitForSingleObject(pace_timer_, 100);
    }
  }
  while (Clock::now() < due) _mm_pause();
  ++totals_.paced;
  totals_.pace_wait += Clock::now() - now;
  last_handed_ = due;
}

void ShadowRenderer::SetSwapResource(const exec::Textures::BoundTextureInfo& texture) {
  swap_resource_ = texture.resource;
  swap_source_.srv_format = uint32_t(texture.format);
  swap_source_.srv_mapping = texture.mapping;
#if defined(_WIN32)
  if (d3d12_) {
    swap_source_.resource = d3d12::Native(texture.resource);
    return;
  }
#endif
#if FM4_RENDERER_HAS_VULKAN
  // Vulkan: the image and a view in the frame's format and mapping, and the image's size.
  const vulkan::PresentImage image =
      vulkan::PresentImageOf(*device_, texture.resource, texture.format, texture.mapping);
  swap_source_.resource = image.image;
  swap_source_.vulkan_view = image.view;
  swap_source_.vulkan_layout = image.layout;
  swap_source_.vulkan_width = image.width;
  swap_source_.vulkan_height = image.height;
#endif
}

bool ShadowRenderer::GetSwapSource(rex::system::GpuSwapSource& source) {
  ObserverScope scope(observer_depth_);
  if (failed_ || !swap_ready_) return false;
  // The presenter uses the texture on the same queue next: the frame's work must be submitted
  // (deferred recording: the worker may still be replaying it).
  const auto wait_start = Clock::now();
  const bool submitted = executor_->WaitSubmitted();
  totals_.present_wait += Clock::now() - wait_start;
  if (!submitted) {
    DeviceLost();
    return false;
  }
  PaceSwap();
  if (camera_csv_ && camera_valid_) {
    auto ms = [](Clock::time_point t) {
      return std::chrono::duration<double, std::milli>(t.time_since_epoch()).count();
    };
    std::fprintf(camera_csv_, "%llu,%.4f,%.4f,%.4f,%.4f,%.4f,%.6f,%.6f,%.6f,%u\n",
                 (unsigned long long)frame_, ms(camera_swap_), ms(Clock::now()), camera_eye_[0],
                 camera_eye_[1], camera_eye_[2], camera_forward_[0], camera_forward_[1],
                 camera_forward_[2], frame_steps_);
    if (camera_views_) {
      std::fprintf(camera_views_, "frame %llu %.4f\n%s", (unsigned long long)frame_,
                   ms(Clock::now()), camera_views_text_.c_str());
    }
  }
  source = swap_source_;
  exec::NotePromptFramePresented();  // the help bar's A button of the frame shown now
  // The game's frame time, smoothed (hitches and loading pauses left out).
  const auto now = Clock::now();
  if (last_swap_time_ != Clock::time_point{}) {
    const double ms = std::chrono::duration<double, std::milli>(now - last_swap_time_).count();
    if (ms > 4.0 && ms < 50.0) swap_interval_ms_ += (ms - swap_interval_ms_) * 0.1;
  }
  last_swap_time_ = now;
  if (options_.debug_swap_red_blue) {
    const uint32_t m = source.srv_mapping;
    source.srv_mapping = (m & ~0x1FFu) | ((m >> 6) & 7) | (m & (7u << 3)) | ((m & 7) << 6);
  }
  ++totals_.presented;
  return true;
}

namespace {

// Widened `stretch` times (linear between columns): `channels` values a pixel.
template <typename T>
std::vector<T> Widen(const std::vector<T>& rows, uint32_t width, uint32_t height, uint32_t shown) {
  if (shown == width) return rows;
  std::vector<T> wide(size_t(shown) * height * 3, 0);
  for (uint32_t x = 0; x < shown; ++x) {
    const float source = std::clamp((float(x) + 0.5f) * float(width) / float(shown) - 0.5f, 0.0f,
                                    float(width - 1));
    const uint32_t x0 = uint32_t(source), x1 = std::min(x0 + 1, width - 1);
    const float t = source - float(x0);
    for (uint32_t y = 0; y < height; ++y) {
      const T* a = &rows[(size_t(y) * width + x0) * 3];
      const T* b = &rows[(size_t(y) * width + x1) * 3];
      T* out = &wide[(size_t(y) * shown + x) * 3];
      for (int c = 0; c < 3; ++c) out[c] = T(float(a[c]) + (float(b[c]) - float(a[c])) * t + 0.5f);
    }
  }
  return wide;
}

// Made `shown` rows tall (linear between rows): a taller frame at its shape with its
// columns kept.
template <typename T>
std::vector<T> Heighten(const std::vector<T>& rows, uint32_t width, uint32_t height, uint32_t shown) {
  if (shown == height) return rows;
  std::vector<T> tall(size_t(width) * shown * 3, 0);
  for (uint32_t y = 0; y < shown; ++y) {
    const float source = std::clamp((float(y) + 0.5f) * float(height) / float(shown) - 0.5f, 0.0f,
                                    float(height - 1));
    const uint32_t y0 = uint32_t(source), y1 = std::min(y0 + 1, height - 1);
    const float t = source - float(y0);
    const T* a = &rows[size_t(y0) * width * 3];
    const T* b = &rows[size_t(y1) * width * 3];
    T* out = &tall[size_t(y) * width * 3];
    for (uint32_t i = 0; i < width * 3; ++i) out[i] = T(float(a[i]) + (float(b[i]) - float(a[i])) * t + 0.5f);
  }
  return tall;
}

// SMPTE ST 2084: nits of a PQ signal value 0-1.
float PqNits(float v) {
  constexpr float m1 = 0.1593017578125f, m2 = 78.84375f;
  constexpr float c1 = 0.8359375f, c2 = 18.8515625f, c3 = 18.6875f;
  const float p = std::pow(std::clamp(v, 0.0f, 1.0f), 1.0f / m2);
  return 10000.0f * std::pow(std::max(p - c1, 0.0f) / (c2 - c3 * p), 1.0f / m1);
}

// An HDR10 image (10-bit PQ codes, BT.2020) as an SDR picture to look at: BT.709, the paper white
// at 80% of SDR white, the highlights above it eased into the last 20% up to the peak; 2.2 gamma.
uint8_t SdrViewOfNits(float nits709, float paper_white, float peak) {
  const float x = std::max(nits709, 0.0f) / paper_white;
  const float headroom = std::max(peak / paper_white - 1.0f, 0.01f);
  const float y = x <= 1.0f ? 0.8f * x : 0.8f + 0.2f * (1.0f - std::exp(-3.0f * (x - 1.0f) / headroom));
  return uint8_t(std::pow(std::clamp(y, 0.0f, 1.0f), 1.0f / 2.2f) * 255.0f + 0.5f);
}

}  // namespace

bool ShadowRenderer::ReadPresented(float stretch, uint32_t* shown_width, uint32_t* height,
                                   std::vector<uint8_t>* wide, std::vector<uint16_t>* pq) {
  uint32_t width = 0;
  std::vector<uint8_t> rgb;
  if (pq) pq->clear();
  if (hdr_image_) {
    // HDR10: the renderer's own image (the presenter's capture would be the PQ signal in 8 bits).
    exec::Executor::Image image;
    if (!executor_->ReadTexture(hdr_image_, &image) || image.bytes_per_pixel != 4) return false;
    width = image.width;
    *height = image.height;
    std::vector<uint16_t> codes(size_t(width) * *height * 3);
    rgb.resize(codes.size());
    // BT.2020 to BT.709 (linear).
    static constexpr float kTo709[3][3] = {{1.660491f, -0.587641f, -0.072850f},
                                           {-0.124550f, 1.132900f, -0.008349f},
                                           {-0.018151f, -0.100579f, 1.118730f}};
    for (size_t i = 0; i < size_t(width) * *height; ++i) {
      uint32_t v;
      std::memcpy(&v, &image.pixels[i * 4], 4);
      float nits2020[3];
      for (uint32_t c = 0; c < 3; ++c) {
        codes[i * 3 + c] = uint16_t((v >> (10 * c)) & 0x3FF);
        nits2020[c] = PqNits(float(codes[i * 3 + c]) / 1023.0f);
      }
      for (uint32_t c = 0; c < 3; ++c) {
        const float nits = kTo709[c][0] * nits2020[0] + kTo709[c][1] * nits2020[1] +
                           kTo709[c][2] * nits2020[2];
        rgb[i * 3 + c] = SdrViewOfNits(nits, hdr_image_paper_white_, hdr_image_peak_);
      }
    }
    if (pq) *pq = std::move(codes);
  } else if (!options_.capture_presented(&width, height, &rgb)) {
    return false;
  }
  if (!width || !*height || rgb.size() < size_t(width) * *height * 3) return false;
  // A taller frame (stretch below 1): made taller to its shape, its columns kept.
  if (stretch > 0.0f && stretch < 0.999f) {
    const uint32_t rows = uint32_t(float(*height) / stretch + 0.5f);
    *shown_width = width;
    *wide = Heighten(rgb, width, *height, rows);
    if (pq && !pq->empty()) *pq = Heighten(*pq, width, *height, rows);
    *height = rows;
    return true;
  }
  // Widened to the shape the presenter shows it at (linear between columns).
  const uint32_t shown = std::max(width, uint32_t(float(width) * stretch + 0.5f));
  *shown_width = shown;
  *wide = Widen(rgb, width, *height, shown);
  if (pq && !pq->empty()) *pq = Widen(*pq, width, *height, shown);
  return true;
}

// FM4_DEBUG_PRESENT_SEQUENCE=<first frame>,<frames>[,x,y,width,height] (test aid, the
// wheels): the image each swap presented, cropped to that rectangle of the texture (before the
// presenter's gamma ramp and widening), as present-seq-<frame>-1.bmp next to the log: a temporal
// artefact seen as a strip of images. SDR frames only.
void ShadowRenderer::WriteSequenceImages() {
  static const char* spec = FM4_TEST_ENV("FM4_DEBUG_PRESENT_SEQUENCE");
  // A frame sequence's live images (Options::sequence_image): the whole image, named for the
  // sequence (live-<frame>-1.bmp); else the test aid's.
  const bool for_sequence =
      options_.sequence_image && swap_ready_ && !hdr_image_ && options_.sequence_image(frame_);
  if (for_sequence) {
    WriteSwapImages(options_.sequence_image_directory, "live-", 0, 0, 0, 0);
    return;
  }
  if (!spec || !swap_ready_ || hdr_image_) return;
  static uint64_t first = 0, count = 0;
  static uint32_t rect[4] = {0, 0, 0, 0};
  static const bool parsed = [] {
    unsigned long long f = 0, n = 0;
    std::sscanf(spec, "%llu,%llu,%u,%u,%u,%u", &f, &n, &rect[0], &rect[1], &rect[2], &rect[3]);
    first = f;
    count = n;
    return true;
  }();
  (void)parsed;
  if (frame_ < first || frame_ >= first + count) return;
  WriteSwapImages(options_.image_directory, "present-seq-", rect[0], rect[1], rect[2], rect[3]);
}

void ShadowRenderer::WriteSwapImages(const std::filesystem::path& directory, const char* prefix,
                                     uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
  exec::Executor::Image image;
  gfx::Resource* resource = swap_resource_;
  if (!resource || !executor_->ReadTexture(resource, &image) || image.bytes_per_pixel != 4) {
    REXLOG_WARN("[shadow] frame {}: the sequence image could not be read", frame_);
    return;
  }
  uint32_t w = 0, h = 0;
  const std::vector<uint8_t> rgb = exec::SwapImageRgb8(image, swap_source_.srv_format,
                                                        swap_source_.srv_mapping, x, y, width,
                                                        height, &w, &h);
  const std::filesystem::path path = directory / (prefix + std::to_string(frame_) + "-1.bmp");
  exec::WriteBmp(path, w, h, rgb);
}

void ShadowRenderer::WritePresentedImage() {
  const uint64_t frame = present_image_pending_;
  present_image_pending_ = 0;
  uint32_t shown = 0, height = 0;
  std::vector<uint8_t> wide;
  std::vector<uint16_t> pq;
  if (!ReadPresented(present_image_stretch_, &shown, &height, &wide, &pq)) {
    REXLOG_WARN("[shadow] frame {}: the presented image could not be read", frame);
    return;
  }
  const std::filesystem::path path =
      options_.image_directory / ("present-" + std::to_string(frame) + ".bmp");
  exec::WriteBmp(path, shown, height, wide);
  REXLOG_INFO("[shadow] frame {}: presented image shown {}x{} -> {}{}", frame, shown, height,
              PathText(path), pq.empty() ? "" : " (HDR10, mapped back to SDR)");
  if (pq.empty()) return;
  // HDR10: the signal itself, 10-bit PQ codes (BT.2020) in a 16-bit PPM, and its light.
  const std::filesystem::path ppm =
      options_.image_directory / ("present-" + std::to_string(frame) + "-hdr.ppm");
  if (std::FILE* f = OpenPathFile(ppm, "wb")) {
    std::fprintf(f, "P6\n%u %u\n1023\n", shown, height);
    std::vector<uint8_t> bytes(pq.size() * 2);
    for (size_t i = 0; i < pq.size(); ++i) {
      bytes[i * 2] = uint8_t(pq[i] >> 8);
      bytes[i * 2 + 1] = uint8_t(pq[i]);
    }
    std::fwrite(bytes.data(), 1, bytes.size(), f);
    std::fclose(f);
  }
  // The presenter's own image against the signal: an HDR10 frame reaches the presenter
  // as it is, so its 8-bit capture is each 10-bit code rounded to 8 bits (a gamma ramp or a lost
  // frame would show here). The capture is the presenter's latest image: this frame's at a swap.
  exec::Executor::Image signal;
  uint32_t captured_width = 0, captured_height = 0;
  std::vector<uint8_t> captured;
  if (options_.capture_presented && executor_->ReadTexture(hdr_image_, &signal) &&
      signal.bytes_per_pixel == 4 &&
      options_.capture_presented(&captured_width, &captured_height, &captured) &&
      captured_width == signal.width && captured_height == signal.height) {
    size_t differ = 0;
    uint32_t largest = 0;
    for (size_t i = 0; i < size_t(signal.width) * signal.height; ++i) {
      uint32_t v;
      std::memcpy(&v, &signal.pixels[i * 4], 4);
      for (uint32_t c = 0; c < 3; ++c) {
        const uint32_t expected = uint32_t(float((v >> (10 * c)) & 0x3FF) * (255.0f / 1023.0f) + 0.5f);
        const uint32_t got = captured[i * 3 + c];
        const uint32_t d = got > expected ? got - expected : expected - got;
        largest = std::max(largest, d);
        differ += d != 0;
      }
    }
    REXLOG_INFO("[hdr] frame {}: the presenter's image against the HDR10 signal (8-bit capture of "
                "{}x{}): {} of {} values differ, the largest by {}/255",
                frame, signal.width, signal.height, differ, size_t(signal.width) * signal.height * 3,
                largest);
  }
  std::vector<float> nits(pq.size() / 3);
  for (size_t i = 0; i < nits.size(); ++i) {
    // BT.2020 luminance.
    nits[i] = 0.2627f * PqNits(pq[i * 3] / 1023.0f) + 0.6780f * PqNits(pq[i * 3 + 1] / 1023.0f) +
              0.0593f * PqNits(pq[i * 3 + 2] / 1023.0f);
  }
  size_t above = 0;
  for (float n : nits) above += n > hdr_image_paper_white_ * 1.01f;
  std::sort(nits.begin(), nits.end());
  auto at = [&nits](double q) { return nits[std::min(nits.size() - 1, size_t(q * double(nits.size())))]; };
  REXLOG_INFO("[hdr] frame {}: -> {}: luminance median {:.0f} nits, 99% {:.0f}, 99.9% {:.0f}, max "
              "{:.0f}; {:.2f}% of the pixels above the paper white ({:.0f} nits, peak {:.0f})",
              frame, PathText(ppm), at(0.5), at(0.99), at(0.999), nits.back(),
              100.0 * double(above) / double(std::max<size_t>(nits.size(), 1)),
              hdr_image_paper_white_, hdr_image_peak_);
}

void ShadowRenderer::UpdateGammaRamp(const rex::system::GpuSwapInfo& swap, bool pwl) {
  const uint32_t* source = pwl ? swap.gamma_ramp_pwl : swap.gamma_ramp_table;
  if (!source) return;
  const size_t count = pwl ? 128 * 3 : 256;
  if (pwl == gamma_ramp_pwl_ && gamma_ramp_.size() == count &&
      std::equal(gamma_ramp_.begin(), gamma_ramp_.end(), source)) {
    return;
  }
  gamma_ramp_.assign(source, source + count);
  gamma_ramp_pwl_ = pwl;
  hdr_linear_ = pwl ? exec::HdrLinearTableFromPwl(source) : exec::HdrLinearTableFromTable(source);
  executor_->set_hdr_linear_table(hdr_linear_);
  // What the SDR picture's codes become on the display (the identity: code / 1023).
  auto out = [this](uint32_t code) { return std::pow(hdr_linear_[code * 4 + 1], 1.0f / 2.2f) * 1023.0f; };
  REXLOG_INFO("[hdr] frame {}: the game's gamma ramp ({}): green 0 -> {:.1f}, 256 -> {:.1f}, 512 -> "
              "{:.1f}, 768 -> {:.1f}, 1023 -> {:.1f} (10-bit codes)",
              frame_, pwl ? "128-entry PWL" : "256-entry table", out(0), out(256), out(512),
              out(768), out(1023));
}

void ShadowRenderer::WriteScreenshot() {
  screenshot_pending_ = false;
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> rgb;
  if (!ReadPresented(screenshot_stretch_, &width, &height, &rgb)) {
    REXLOG_WARN("[shadow] screenshot: the presented image could not be read");
    return;
  }
  options_.screenshot(width, height, std::move(rgb));
}

// The renderer's frontbuffer (what its resolve wrote to the frontbuffer texture's memory) against Xenos's
// (guest memory: readback_resolve = full wrote it before the swap).
void ShadowRenderer::Compare(const rex::system::GpuSwapInfo& swap) {
  const rex::system::GpuMemoryRange& fb = swap.frontbuffer_texture;
  // Before the game sets its frontbuffer up, texture fetch 0 can describe uncommitted memory.
  if (!fb.length || !swap.registers ||
      options_.memory->GetPhysicalHeap()->QueryRangeAccess(fb.address, fb.address + fb.length - 1) ==
          rex::memory::PageAccess::kNoAccess) {
    executor_->Flush();
    return;
  }
  if (std::none_of(resolved_.begin(), resolved_.end(), [&](const auto& r) {
        return r.first <= fb.address && r.second > fb.address;
      })) {
    ++totals_.not_ours;
    executor_->Flush();
    return;
  }
  std::vector<uint8_t> ours;
  if (!executor_->ReadSharedMemory(fb.address, fb.length, &ours)) return;
  const uint32_t* fetch = swap.registers + rex::graphics::XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0;
  uint32_t width, height, xenos_width, xenos_height;
  std::vector<uint16_t> ours_rgb, xenos_rgb;
  if (!exec::DecodeFrontbuffer(fetch, ours.data(), ours.size(), &width, &height, &ours_rgb)) return;
  if (authoritative()) {
    // Xenos rendered nothing: only the renderer's image.
    const auto base = options_.image_directory / ("shadow-" + std::to_string(frame_));
    exec::WriteBmp(std::filesystem::path(base) += "-ours.bmp", width, height, exec::To8Bit(ours_rgb));
    REXLOG_INFO("[shadow] frame {}: -> {}-ours.bmp", frame_, PathText(base));
    return;
  }
  if (!exec::DecodeFrontbuffer(fetch, options_.memory->TranslatePhysical(fb.address), fb.length,
                               &xenos_width, &xenos_height, &xenos_rgb)) {
    return;
  }
  const exec::ImageDifference difference = exec::CompareRgb10(ours_rgb, xenos_rgb);
  ++totals_.compares;
  totals_.psnr_sum += difference.psnr;
  totals_.psnr_min = std::min(totals_.psnr_min, difference.psnr);
  totals_.differing_max = std::max(totals_.differing_max, difference.differing);
  const bool low = options_.image_below_psnr > 0 && difference.psnr < options_.image_below_psnr &&
                   low_images_ < 3;
  if (low) ++low_images_;
  if (frame_ == options_.image_frame || frame_ == requested_image_frame_ || ImageEveryFrame() ||
      low) {
    const auto base = options_.image_directory / ("shadow-" + std::to_string(frame_));
    exec::WriteBmp(std::filesystem::path(base) += "-ours.bmp", width, height, exec::To8Bit(ours_rgb));
    exec::WriteBmp(std::filesystem::path(base) += "-xenos.bmp", width, height, exec::To8Bit(xenos_rgb));
    REXLOG_INFO("[shadow] frame {}: {:.2f} dB, {} pixels off by more than 4/1023 -> {}-*.bmp",
                frame_, difference.psnr, difference.differing, PathText(base));
  }
}

ShadowRenderer::CounterBaseline ShadowRenderer::TakeCounterBaseline() const {
  CounterBaseline b;
  b.time = Clock::now();
  // The thread's own CPU time in time-stamp-counter ticks (GetThreadTimes only moves in 15.6 ms
  // clock ticks).
  ULONG64 cycles = 0;
  if (QueryThreadCycleTime(GetCurrentThread(), &cycles)) b.cpu_ticks = cycles;
  b.record = totals_.record;
  b.submit = totals_.submit;
  b.writeback = totals_.writeback;
  b.draws = totals_.draws;
  b.resolves = totals_.resolves;
  b.executor = executor_->stats();
  const auto& textures = executor_->textures().stats();
  b.textures = textures.textures;
  b.texture_loads = textures.loads + textures.reloads;
  b.texture_create_ns = textures.create_ns;
  b.texture_first_load_ns = textures.first_load_ns;
  const auto pipelines = executor_->pipelines().stats();
  b.pipelines_built = pipelines.built_stored + pipelines.built_new;
  b.pipeline_waits = pipelines.waits;
  b.gpu_wait = gpu_wait_all_;
  b.touches = first_touch_stats_.touches_all.load(std::memory_order_relaxed);
  b.touch_wait_ns = first_touch_stats_.touch_wait_all_ns.load(std::memory_order_relaxed);
  return b;
}

// The frame that ended at this swap (on the command processor thread, like the swaps): its wall
// time from the last swap, the thread's CPU time in it (the rest the thread waited for the game,
// mostly in WAIT_REG_MEM), and what the renderer did. A hitch - over hitch_ms while the frames
// before ran at 60 fps - is logged against the median of the last frames.
void ShadowRenderer::CheckHitch() {
  if (!hitch_baseline_valid_) return;
  const CounterBaseline now = TakeCounterBaseline();
  const CounterBaseline& b = hitch_baseline_;
  auto ms = [](std::chrono::nanoseconds d) { return std::chrono::duration<double, std::milli>(d).count(); };
  // Counters Report reset since the baseline would go backwards: such a frame is not compared.
  if (now.executor.draws < b.executor.draws || now.draws < b.draws) return;
  FrameCounters f;
  f.wall_ms = std::chrono::duration<double, std::milli>(now.time - b.time).count();
  f.cpu_ms = double(now.cpu_ticks - b.cpu_ticks) * NsPerTick() / 1e6;
  f.record_ms = ms(now.record - b.record);
  f.submit_ms = ms(now.submit - b.submit);
  f.writeback_ms = ms(now.writeback - b.writeback);
  f.draws = double(now.draws - b.draws);
  f.resolves = double(now.resolves - b.resolves);
  f.uploads = double(now.executor.uploads - b.executor.uploads);
  f.upload_mb = double(now.executor.upload_bytes - b.executor.upload_bytes) / 1048576.0;
  f.readbacks = double(now.executor.readbacks - b.executor.readbacks);
  f.readback_waits = double(now.executor.readback_waits - b.executor.readback_waits);
  f.flushes = double(now.executor.flushes - b.executor.flushes);
  f.textures_new = double(now.textures - b.textures);
  f.texture_loads = double(now.texture_loads - b.texture_loads);
  f.texture_create_ms = double(now.texture_create_ns - b.texture_create_ns) / 1e6;
  f.texture_first_load_ms = double(now.texture_first_load_ns - b.texture_first_load_ns) / 1e6;
  f.pipelines_built = double(now.pipelines_built - b.pipelines_built);
  f.pipeline_waits = double(now.pipeline_waits - b.pipeline_waits);
  for (uint32_t p = 0; p < exec::Executor::kPhaseCount; ++p) {
    f.phase_ms[p] = double(now.executor.phase_ns[p] - b.executor.phase_ns[p]) / 1e6;
  }
  if (options_.on_frame_stats) {
    FrameStats s;
    s.frame = frame_;
    s.wall_ms = f.wall_ms;
    s.cpu_ms = f.cpu_ms;
    s.record_ms = f.record_ms;
    s.submit_ms = f.submit_ms;
    s.gpu_ms = double(now.executor.gpu_ns - b.executor.gpu_ns) / 1e6;
    s.draws = f.draws;
    s.gpu_wait_ms = ms(now.gpu_wait - b.gpu_wait);
    s.pipelines_built = f.pipelines_built;
    s.pipeline_waits = f.pipeline_waits;
    s.readback_waits = f.readback_waits;
    s.touch_waits = double(now.touches - b.touches);
    s.touch_wait_ms = double(now.touch_wait_ns - b.touch_wait_ns) / 1e6;
    s.textures_new = f.textures_new;
    s.texture_create_ms = f.texture_create_ms;
    options_.on_frame_stats(s);
  }
  if (pass_profiler_) {
    PassFrame& p = pass_frames_[frame_];
    p.counters = f;
    p.counted = true;
  }
  if (options_.hitch_ms <= 0) return;  // the counters only fed on_frame_stats
  // Typical: the median of the frames before this one.
  auto median = [this](auto field) {
    std::vector<double> v;
    v.reserve(recent_frames_.size());
    for (const FrameCounters& r : recent_frames_) v.push_back(field(r));
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return v[v.size() / 2];
  };
  const bool full = recent_frames_.size() >= kHitchHistory / 2;
  const double typical_wall = full ? median([](const FrameCounters& r) { return r.wall_ms; }) : 0.0;
  // 60 fps now: the median of the last 10 frames (the game's 30 fps loading screens are not hitches).
  bool at_60 = false;
  if (full) {
    std::vector<double> last;
    for (size_t i = recent_frames_.size() - 10; i < recent_frames_.size(); ++i) {
      last.push_back(recent_frames_[i].wall_ms);
    }
    std::nth_element(last.begin(), last.begin() + 5, last.end());
    at_60 = last[5] < 20.0;
  }
  const auto clock_now = Clock::now();
  if (full && at_60 && f.wall_ms > options_.hitch_ms && hitches_logged_ < 500 &&
      clock_now - last_hitch_log_ > std::chrono::milliseconds(200)) {
    ++hitches_logged_;
    last_hitch_log_ = clock_now;
    auto t = [&](auto field) { return median(field); };
    // The renderer phases that grew most over their typical time.
    std::array<std::pair<double, uint32_t>, exec::Executor::kPhaseCount> growth;
    for (uint32_t p = 0; p < exec::Executor::kPhaseCount; ++p) {
      growth[p] = {f.phase_ms[p] - t([p](const FrameCounters& r) { return r.phase_ms[p]; }), p};
    }
    std::sort(growth.begin(), growth.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::string phases;
    for (size_t i = 0; i < 3 && growth[i].first > 0.5; ++i) {
      const uint32_t p = growth[i].second;
      phases += fmt::format("{}{} {:.1f} ({:.1f})", phases.empty() ? "" : ", ",
                            exec::Executor::PhaseName(exec::Executor::Phase(p)), f.phase_ms[p],
                            f.phase_ms[p] - growth[i].first);
    }
    REXLOG_INFO(
        "[hitch] frame {}: {:.1f} ms (typical {:.1f}); GPU thread busy {:.1f} ms ({:.1f}), waiting "
        "for the game {:.1f} ({:.1f}); record {:.1f} ({:.1f}), submit/wait {:.1f} ({:.1f}), "
        "write-backs {:.1f} ({:.1f}); {:.0f} draws ({:.0f}), {:.0f} resolves ({:.0f}); uploads {:.0f} "
        "/ {:.1f} MB ({:.0f} / {:.1f}); readbacks {:.0f}, {:.0f} waited ({:.0f}, {:.0f}); flushes "
        "{:.0f} ({:.0f}); textures {:.0f} new ({:.1f} ms creating, {:.1f} ms first loads), {:.0f} "
        "loads ({:.0f}, {:.0f}); pipelines {:.0f} built, {:.0f} waits; phases over typical: {}",
        frame_, f.wall_ms, typical_wall, f.cpu_ms, t([](const FrameCounters& r) { return r.cpu_ms; }),
        f.wall_ms - f.cpu_ms,
        typical_wall - t([](const FrameCounters& r) { return r.cpu_ms; }), f.record_ms,
        t([](const FrameCounters& r) { return r.record_ms; }), f.submit_ms,
        t([](const FrameCounters& r) { return r.submit_ms; }), f.writeback_ms,
        t([](const FrameCounters& r) { return r.writeback_ms; }), f.draws,
        t([](const FrameCounters& r) { return r.draws; }), f.resolves,
        t([](const FrameCounters& r) { return r.resolves; }), f.uploads, f.upload_mb,
        t([](const FrameCounters& r) { return r.uploads; }),
        t([](const FrameCounters& r) { return r.upload_mb; }), f.readbacks, f.readback_waits,
        t([](const FrameCounters& r) { return r.readbacks; }),
        t([](const FrameCounters& r) { return r.readback_waits; }), f.flushes,
        t([](const FrameCounters& r) { return r.flushes; }), f.textures_new, f.texture_create_ms,
        f.texture_first_load_ms, f.texture_loads,
        t([](const FrameCounters& r) { return r.textures_new; }),
        t([](const FrameCounters& r) { return r.texture_loads; }), f.pipelines_built, f.pipeline_waits,
        phases.empty() ? "none" : phases);
  }
  recent_frames_.push_back(f);
  while (recent_frames_.size() > kHitchHistory) recent_frames_.pop_front();
}

void ShadowRenderer::ExpireCpuReads() {
  if (!options_.writeback_no_stall) return;  // as before: read once, readback copies for good
  auto lock = rex::thread::global_critical_region::AcquireDirect();
  const auto now = Clock::now();
  const size_t before = cpu_read_keys_.size();
  std::erase_if(cpu_read_keys_, [&](const auto& entry) { return now - entry.second > kCpuReadExpiry; });
  if (cpu_read_keys_.size() != before) {
    cpu_read_count_.store(cpu_read_keys_.size(), std::memory_order_relaxed);
    cpu_read_generation_.fetch_add(1, std::memory_order_relaxed);
  }
}

void ShadowRenderer::CollectGpuPasses() {
  std::vector<gfx::GpuProfiler::Sample> samples;
  pass_profiler_->Collect(executor_->completed_fence_value(), &samples);
  for (const auto& s : samples) {
    // The profiler numbers frames in 32 bits: the nearest frame at or below frame_ + 1.
    const uint64_t frame = (frame_ + 1) - uint32_t(uint32_t(frame_ + 1) - s.frame);
    pass_frames_[frame].gpu[size_t(s.pass)] += double(s.ns) / 1e6;
    if (s.tag && tag_csv_) pass_frames_[frame].tagged[uint32_t(s.tag) << 8 | uint32_t(s.pass)] += double(s.ns) / 1e6;
  }
  // A frame's lists are done well within 8 frames (the frames-ahead cap waits at 2).
  while (!pass_frames_.empty() && pass_frames_.begin()->first + 8 <= frame_) {
    const auto& [frame, p] = *pass_frames_.begin();
    if (p.counted && pass_csv_) {
      const FrameCounters& c = p.counters;
      std::string row = fmt::format(
          "{},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.0f},{:.0f},{:.0f},{:.2f},{:.0f},{:.0f},{:.0f},{:.0f}",
          frame, c.wall_ms, c.cpu_ms, c.record_ms, c.submit_ms, c.writeback_ms, p.ahead_wait_ms,
          c.draws, c.resolves, c.uploads, c.upload_mb, c.texture_loads, c.textures_new,
          c.pipelines_built, c.pipeline_waits);
      for (const double ms : c.phase_ms) row += fmt::format(",{:.3f}", ms);
      double total = 0;
      for (const double ms : p.gpu) total += ms;
      row += fmt::format(",{:.3f}", total);
      for (const double ms : p.gpu) row += fmt::format(",{:.3f}", ms);
      std::fprintf(pass_csv_, "%s\n", row.c_str());
      if (frame % 600 == 0) std::fflush(pass_csv_);  // a session that ends badly keeps its rows
      if (tag_csv_) {
        for (const auto& [key, ms] : p.tagged) {
          std::fprintf(tag_csv_, "%llu,%u,%s,%.4f\n", (unsigned long long)frame, key >> 8,
                       gfx::GpuPassName(gfx::GpuPass(key & 0xFF)), ms);
        }
        const std::vector<std::string> labels = gfx::GpuTagLabels();
        if (labels.size() != tag_labels_written_) {
          if (std::FILE* f = std::fopen(tag_labels_path_.c_str(), "w")) {
            for (size_t i = 1; i < labels.size(); ++i) std::fprintf(f, "%zu\t%s\n", i, labels[i].c_str());
            std::fclose(f);
            tag_labels_written_ = labels.size();
          }
        }
      }
    }
    pass_frames_.erase(pass_frames_.begin());
  }
}

void ShadowRenderer::Report() {
  const double frames = double(std::max<uint64_t>(totals_.frames, 1));
  const double record_ms = std::chrono::duration<double, std::milli>(totals_.record).count() / frames;
  const double submit_ms = std::chrono::duration<double, std::milli>(totals_.submit).count() / frames;
  std::string psnr = "not compared";
  if (totals_.compares) {
    psnr = fmt::format("{} compared: PSNR avg {:.1f} min {:.1f} dB, worst {} pixels off",
                       totals_.compares, totals_.psnr_sum / totals_.compares, totals_.psnr_min,
                       totals_.differing_max);
  }
  if (totals_.not_ours) {
    psnr += fmt::format(" ({} frontbuffers not rendered by us)", totals_.not_ours);
  }
  if (options_.present) {
    psnr += fmt::format("; presented {} of {} frames", totals_.presented, totals_.frames);
  }
  if (options_.check_resolves) {
    psnr += fmt::format("; resolves checked {}, differing {}", totals_.resolves_checked,
                        totals_.resolves_differing);
  }
  if (totals_.sample_counts_written) {
    psnr += fmt::format("; occlusion query counters written {}", totals_.sample_counts_written);
  }
  REXLOG_INFO(
      "[shadow] frame {}: {:.1f} draws + {:.1f} resolves / frame, {:.1f} skipped; record {:.2f} ms "
      "+ submit/wait {:.2f} ms per frame; {}",
      frame_, totals_.draws / frames, totals_.resolves / frames, totals_.skipped / frames, record_ms,
      submit_ms, psnr);
  {
    // The frames' wall time since the last report (the frame time as the player sees it), and what the
    // graphics API's backend adds (Vulkan: its DXBC conversions).
    const Clock::time_point now = Clock::now();
    if (last_report_ != Clock::time_point{} && totals_.frames) {
      const double ms = std::chrono::duration<double, std::milli>(now - last_report_).count() / frames;
      REXLOG_INFO("[shadow]   frame time {:.2f} ms ({:.1f} frames/s) over the last {} frames", ms,
                  ms > 0 ? 1000.0 / ms : 0.0, totals_.frames);
    }
    last_report_ = now;
    if (const std::string line = device_->TakeStatsLine(); !line.empty()) {
      REXLOG_INFO("[shadow]   {}", line);
    }
  }
  if (recording_ && recording_totals_.frames) {
    // The split (FM4_DEBUG_SPLIT_RECORDING): both threads per frame since the last report.
    const RecordingTotals& t = recording_totals_;
    const double n = double(t.frames);
    REXLOG_INFO(
        "[split] per frame over {} frames: packet thread busy {:.2f} ms (handing draws over {:.2f}, "
        "resolves run here {:.2f}), waiting for the recording thread {:.2f} ms ({:.1f} drains, {:.1f} "
        "waited, {:.2f} with the queue full); recording thread busy {:.2f} ms (CPU {:.2f}); {:.0f} draws "
        "queued, {:.1f} run here; {:.1f} wakes, {:.1f} sleeps; register lines {:.0f} KB; collisions "
        "{:.2f} pages",
        t.frames, t.packet_ms / n, t.handover_ms / n, t.inline_ms / n, t.packet_wait_ms / n,
        t.drains / n, t.drain_waits / n, t.full_waits / n, t.record_ms / n, t.record_cpu_ms / n,
        t.draws / n, t.inline_draws / n, t.wakes / n, t.sleeps / n, t.line_bytes / 1024.0 / n,
        t.collisions / n);
    REXLOG_INFO("[split]   copy-on-write so far: {} pages kept from before a guest write, {} ranges a queued draw read "
                "from them",
                tracker_->queue_copies_added(), recording_cow_reads_.load(std::memory_order_relaxed));
    if (recording_verify_every_) {
      const RecordingVerify& v = recording_verify_;
      REXLOG_INFO("[split]   verification so far: {} draws' registers checked, {} registers differing "
                  "in 0x2000-0x4927, {} outside (and the CPU's ring write pointer {} times); {} memory "
                  "versions checked, {} changed after their draw ({} with a write-back landing "
                  "meanwhile, {} with a guest write while it was versioned, {} with neither)",
                  v.draws.load(), v.bad_window.load(), v.bad_other.load(), v.write_pointer.load(),
                  v.ranges.load(), v.bad.load(),
                  v.bad_landing.load(), v.bad_collision.load(),
                  v.bad.load() - v.bad_landing.load() - v.bad_collision.load());
    }
    recording_totals_ = {};
  }
  const auto& stats = executor_->stats();
  const capture::MemoryTracker::Stats tracker = tracker_->TakeStats();
  std::string phases = fmt::format(
      "[shadow]   per frame: versioning {:.2f} ms ({:.0f} ranges, {:.0f}% unchanged since lately; "
      "watched again {:.1f} times, {:.1f} pages, {:.2f} ms; written while watched {:.1f} times, "
      "{:.1f} pages), uploads {:.0f} ({:.1f} MB), flushes {:.1f}, fans / line loops {:.1f};",
      std::chrono::duration<double, std::milli>(totals_.versioning).count() / frames,
      tracker.versions / frames,
      tracker.versions ? 100.0 * double(tracker.version_hits) / double(tracker.versions) : 0.0,
      tracker.arm_calls / frames, tracker.armed_pages / frames, tracker.arm_ns / 1e6 / frames,
      tracker.write_notifications / frames, tracker.written_pages / frames,
      stats.uploads / frames, stats.upload_bytes / 1048576.0 / frames, stats.flushes / frames,
      stats.converted_draws / frames);
  if (authoritative()) {
    phases += fmt::format(
        " resolves into guest memory {:.2f} ms ({:.1f}, {:.1f} MB, {:.1f} waited; submissions {:.2f} ms);",
        std::chrono::duration<double, std::milli>(totals_.writeback).count() / frames,
        stats.readbacks / frames, stats.readback_bytes / 1048576.0 / frames,
        stats.readback_waits / frames,
        std::chrono::duration<double, std::milli>(totals_.writeback_submit).count() / frames);
    if (video_writeback_) {
      phases += fmt::format(
          " kept in video memory {:.1f} ({:.1f} MB), uploads taken from there {:.1f} MB;",
          stats.video_copies / frames, stats.video_copy_bytes / 1048576.0 / frames,
          stats.held_upload_bytes / 1048576.0 / frames);
    }
    // Where the write-backs waited for the GPU (Executor::WaitForWriteback), in all.
    static constexpr const char* kSites[] = {"a previous copy", "a buffer to replace", "an exact copy",
                                             "a destination's buffers to free"};
    std::string waits;
    for (size_t s = 0; s < stats.writeback_waits.size(); ++s) {
      if (!stats.writeback_waits[s]) continue;
      waits += fmt::format("{}{} {} ({:.1f} ms)", waits.empty() ? "" : ", ", kSites[s],
                           stats.writeback_waits[s], stats.writeback_wait_ns[s] / 1e6);
    }
    if (!waits.empty()) phases += " write-backs waited for the GPU: " + waits + ";";
  }
  for (uint32_t phase = 0; phase < exec::Executor::kPhaseCount && exec::Executor::PhaseTiming(); ++phase) {
    phases += fmt::format(" {} {:.2f}", exec::Executor::PhaseName(exec::Executor::Phase(phase)),
                          stats.phase_ns[phase] / 1e6 / frames);
  }
  if (!exec::Executor::PhaseTiming()) phases += " (phases not timed" FM4_TEST_NOTE(": FM4_DEBUG_PHASE_TIMING=1") ")";
  if (executor_->deferred_recording()) {
    phases += fmt::format(
        "; recording thread {:.2f}, waited for at the swap {:.2f}",
        executor_->TakeWorkerNs() / 1e6 / frames,
        std::chrono::duration<double, std::milli>(totals_.present_wait).count() / frames);
  }
  if (totals_.ahead_waits) {
    phases += fmt::format("; waited for the GPU at the swap {:.0f}% of frames, {:.2f} ms each",
                          100.0 * totals_.ahead_waits / frames,
                          std::chrono::duration<double, std::milli>(totals_.ahead_wait).count() /
                              totals_.ahead_waits);
  }
  if (totals_.paced) {
    phases += fmt::format("; frames held for an even interval {:.0f}%, {:.2f} ms each",
                          100.0 * totals_.paced / frames,
                          std::chrono::duration<double, std::milli>(totals_.pace_wait).count() /
                              totals_.paced);
  }
  phases += fmt::format("; GPU {:.2f}", stats.gpu_ns / 1e6 / frames);
  // The command processor's waits a frame, the submissions made before them and
  // the draws those handed to the GPU.
  phases += fmt::format(
      "; before waits (stream / empty ring): {:.1f} / {:.1f} a frame, submitted {:.1f} / {:.1f} with "
      "{:.0f} / {:.0f} draws ({:.2f} a frame for a resolve without a copy)",
      stats.waits[0] / frames, stats.waits[1] / frames, stats.wait_submissions[0] / frames,
      stats.wait_submissions[1] / frames, stats.wait_draws[0] / frames, stats.wait_draws[1] / frames,
      stats.shared_readback_submissions / frames);
  REXLOG_INFO("{}", phases);
  if (const exec::Executor::Reuse& reuse = executor_->reuse(); reuse.draws) {
    // What draws found already bound or uploaded in the open list (calls left out).
    auto percent = [](uint64_t part, uint64_t whole) {
      return whole ? 100.0 * double(part) / double(whole) : 0.0;
    };
    const double draws = double(reuse.draws);
    REXLOG_INFO("[shadow]   state already bound (% of draws): pipeline {:.0f}, root signature {:.0f}, "
                "render targets {:.0f}, viewport {:.0f}, scissor {:.0f}, index buffer {:.0f}; "
                "reused: constant buffers {:.0f}% of {:.1f} a draw, SRV tables {:.0f}%, sampler "
                "tables {:.0f}%; root arguments left out {:.1f} a draw",
                percent(reuse.pipeline, reuse.draws), percent(reuse.root_signature, reuse.draws),
                percent(reuse.render_targets, reuse.draws), percent(reuse.viewport, reuse.draws),
                percent(reuse.scissor, reuse.draws), percent(reuse.index_buffer, reuse.draws),
                percent(reuse.constants, reuse.constants_total), double(reuse.constants_total) / draws,
                percent(reuse.srv_tables, reuse.srv_tables_total),
                percent(reuse.sampler_tables, reuse.sampler_tables_total),
                double(reuse.root_arguments_skipped) / draws);
    executor_->ResetReuse();
  }
  if (const exec::Executor::Stats& s = executor_->stats(); s.draw_repeats || s.draw_repeat_claims) {
    // Draws drawn as the one before them with their own index range (RepeatDraw), and
    // FM4_DEBUG_DRAW_REPEAT=verify's refuted claims.
    REXLOG_INFO("[shadow]   repeat draws {} of {} draws; unchanged-register claims checked {}, "
                "refuted {}",
                s.draw_repeats, s.draws, s.draw_repeat_claims, s.draw_repeat_mismatches);
  }
  if (!exact_readbacks_.empty()) {
    // The destinations most often written back exactly (a GPU wait each), and why.
    std::vector<std::pair<uint64_t, ExactReadbacks>> exact(exact_readbacks_.begin(),
                                                           exact_readbacks_.end());
    std::sort(exact.begin(), exact.end(), [](const auto& a, const auto& b) {
      return a.second.first + a.second.gap + a.second.changed >
             b.second.first + b.second.gap + b.second.changed;
    });
    std::string list;
    for (size_t i = 0; i < std::min<size_t>(exact.size(), 6); ++i) {
      const auto& [key, why] = exact[i];
      list += fmt::format("{}{:08X}+{:X}: {} first, {} after a gap (last {} frames), {} changed",
                          i ? "; " : "", uint32_t(key >> 32), uint32_t(key), why.first, why.gap,
                          why.last_gap, why.changed);
    }
    REXLOG_INFO("[shadow]   exact write-backs: {} destinations; {}; written back late: {} ({} partly "
                "under a newer write-back)",
                exact.size(), list, totals_.late_writebacks, totals_.late_superseded);
    exact_readbacks_.clear();
  }
  if (first_touch_) {
    // Exact write-backs made late: landed once the GPU made them, at a touch (the
    // guest's or host code's: it waited for the copy), or before their buffer was reused.
    const uint64_t touched = first_touch_stats_.touch_landed.exchange(0, std::memory_order_relaxed);
    REXLOG_INFO("[shadow]   first-touch write-backs: {}, landed after the GPU made them {}, at a "
                "touch {} (waited {:.2f} ms), before a buffer's reuse {}; read watches set or "
                "ended {} times ({:.2f} ms)",
                totals_.first_touch, first_touch_stats_.cp_landed.exchange(0, std::memory_order_relaxed),
                touched,
                double(first_touch_stats_.touch_wait_ns.exchange(0, std::memory_order_relaxed)) / 1e6,
                first_touch_stats_.slot_landed.exchange(0, std::memory_order_relaxed),
                first_touch_stats_.watch_calls.exchange(0, std::memory_order_relaxed),
                double(first_touch_stats_.watch_ns.exchange(0, std::memory_order_relaxed)) / 1e6);
  }
  if (video_writeback_) {
    // Delayed write-backs kept in video memory: read into the CPU's reach for a touch
    // (or before their buffer was reused), and the destinations that went back to readback copies.
    size_t cpu_read = 0;
    {
      auto lock = rex::thread::global_critical_region::AcquireDirect();
      cpu_read = cpu_read_keys_.size();
    }
    REXLOG_INFO("[shadow]   video-memory write-backs: {}, read for the CPU {} ({:.2f} ms); "
                "destinations read by the CPU so far {}; their previous copies left to land, not "
                "made yet: {}; upload bytes left in place: {:.1f} MB",
                totals_.video, first_touch_stats_.video_read.exchange(0, std::memory_order_relaxed),
                double(first_touch_stats_.video_read_ns.exchange(0, std::memory_order_relaxed)) / 1e6,
                cpu_read, totals_.no_stall,
                double(executor_->stats().in_place_upload_bytes) / 1048576.0);
    REXLOG_INFO("[shadow]   write-backs without a copy: {}; destinations skipped now {}, read by the "
                "CPU for good {}", totals_.copyless, skipped_keys_.size(), cpu_read_ever_seen_.size());
    {
      size_t pending = 0;
      {
        auto lock = rex::thread::global_critical_region::AcquireDirect();
        for (const LateWriteback& w : late_writebacks_) pending += w.detached;
      }
      detached_peak_ = std::max<uint64_t>(detached_peak_, totals_.detached_peak);
      REXLOG_INFO("[shadow]   video copies detached at a slot's reuse: {}, at most {} pending at "
                  "once (so far {}, cap {}), pending now {}; read as before at the cap {}; "
                  "uploads taken from detached copies {}",
                  totals_.detached, totals_.detached_peak, detached_peak_, kMaxDetached, pending,
                  totals_.detach_fallbacks, executor_->stats().detached_uploads);
    }
    if (const auto& check = executor_->in_place_stats(); check.checked || check.lost) {
      REXLOG_INFO("[shadow]   in-place upload check" FM4_TEST_NOTE(" (FM4_DEBUG_VERIFY_IN_PLACE)") ", in all: {} parts "
                  "({:.1f} MB) checked, {} differing, {} not checkable (buffer reused)",
                  check.checked, double(check.bytes) / 1048576.0, check.differing, check.lost);
    }
  }
  const auto& texture_stats = executor_->textures().stats();
  REXLOG_INFO("[shadow]   textures so far: {} created, {} loads, {} reloads, {} retired, {} "
              "unsupported, {} 2D fetches of 3D textures left null",
              texture_stats.textures, texture_stats.loads, texture_stats.reloads,
              texture_stats.retired, texture_stats.unsupported, texture_stats.special_views_skipped);
  // What is held now: growth here over a long session is a leak.
  {
    const exec::Executor::Resources held = executor_->resources();
    const auto& pipeline_stats = executor_->pipelines().stats();
    double gpu_mb = 0;
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS_EX memory = {};
    memory.cb = sizeof(memory);
    K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
                            sizeof(memory));
    Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
    Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter;
    DXGI_QUERY_VIDEO_MEMORY_INFO video = {};
    if (d3d12_ && SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->EnumAdapterByLuid(d3d12_->device()->GetAdapterLuid(),
                                             IID_PPV_ARGS(&adapter))) &&
        SUCCEEDED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &video))) {
      gpu_mb = double(video.CurrentUsage) / 1048576.0;
    }
#else
    // Linux: the process's resident memory not shared with others (/proc/self/statm), and what the
    // device says of its memory (Vulkan: its allocator's use and budget, every heap).
    struct {
      uint64_t PrivateUsage = 0;
    } memory;
    struct {
      uint64_t Budget = 0;
    } video;
    if (FILE* statm = std::fopen("/proc/self/statm", "r")) {
      unsigned long long size = 0, resident = 0, shared = 0;
      if (std::fscanf(statm, "%llu %llu %llu", &size, &resident, &shared) == 3 && resident >= shared) {
        memory.PrivateUsage = uint64_t(resident - shared) * uint64_t(sysconf(_SC_PAGESIZE));
      }
      std::fclose(statm);
    }
    uint64_t gpu_usage = 0;
    if (device_->VideoMemory(&gpu_usage, &video.Budget)) gpu_mb = double(gpu_usage) / 1048576.0;
#endif
    const auto heaps = executor_->textures().heap_stats();
    REXLOG_INFO(
        "[shadow]   held: {} textures ({:.0f} MB, {} evicted so far; heaps {} of {:.0f} MB, {:.0f} "
        "MB in use, {} placed / {} committed), {} render targets, {} "
        "uploaded ranges, {} resolve destinations, {} readback keys, {} pipelines, {} shaders ({} "
        "translations), {} submissions in flight; process {:.0f} MB private, GPU memory {:.0f} MB",
        executor_->textures().texture_count(),
        double(executor_->textures().texture_bytes()) / 1048576.0, texture_stats.evicted,
        heaps.heaps, double(heaps.heap_bytes) / 1048576.0, double(heaps.used_bytes) / 1048576.0,
        heaps.placed, heaps.committed,
        executor_->edram().stats().render_targets,
        held.uploaded_ranges, held.native_writes, held.readback_keys, pipeline_stats.pipelines,
        pipeline_stats.shaders, pipeline_stats.translations, held.submissions_in_flight,
        double(memory.PrivateUsage) / 1048576.0, gpu_mb);
    const exec::Executor::MemoryUse use = executor_->memory_use();
    REXLOG_INFO("[shadow]   video memory: the process {:.0f} of a budget of {:.0f} MB; held besides "
                "textures: render targets {:.0f} MB, texture load scratch {:.0f} MB, scaled resolve "
                "output {:.0f} MB, write-back copies {:.0f} MB (and {:.0f} MB of readback buffers)",
                gpu_mb, double(video.Budget) / 1048576.0, use.render_targets / 1048576.0,
                use.load_scratch / 1048576.0,
                use.scaled_resolves / 1048576.0, use.writeback_video / 1048576.0,
                use.writeback_readback / 1048576.0);
    if (stats.render_target_bytes_released) {
      REXLOG_INFO("[shadow]   render targets unused for {} s gave {:.0f} MB back",
                  options_.render_target_idle_seconds,
                  stats.render_target_bytes_released / 1048576.0);
    }
    if (held.verify_checks) {
      REXLOG_INFO("[shadow]   memory verification so far: {} ranges compared, {} differ, {} differ "
                  "only inside resolve extents; {} draws created a texture from bytes uploaded "
                  "earlier",
                  held.verify_checks, held.verify_mismatches, held.verify_resolve_differences,
                  held.verify_textures_from_old_uploads);
    }
  }
  // Precompile: "draw thread built N stored" should stay 0, "N new" reach 0 once stored; the EDRAM
  // load pipelines are prebuilt, so none should be built on the draw thread either.
  REXLOG_INFO("[shadow]   {}; EDRAM load pipelines built on the draw thread {}", pipeline_cache_->Report(),
              executor_->edram().stats().load_pipelines_built_on_draw);
  if (const auto& e = executor_->edram().stats(); e.repeated_copies || e.pending_clears || e.split_loads) {
    REXLOG_INFO("[shadow]   EDRAM so far: {} resolve copies left out as repeats; {} scene clears left pending "
                "({} done whole, {} around a draw, {} left out); {} loads in parts ({} tiles cleared instead)",
                e.repeated_copies, e.pending_clears, e.pending_settled, e.pending_partial, e.pending_dropped,
                e.split_loads, e.split_cleared_tiles);
  }
  if (const auto& e = executor_->edram().stats(); e.direct_handovers) {
    REXLOG_INFO("[shadow]   EDRAM so far: {} loads taken straight from the render target holding them ({} tiles)",
                e.direct_handovers, e.direct_handover_tiles);
  }
  if (stats.viz_queries || stats.viz_unmeasured || stats.viz_tests || stats.viz_predicated) {
    REXLOG_INFO("[shadow]   viz queries: {} answered on the GPU, {} unmeasured (visible); {} test "
                "draws, {} predicated draws",
                stats.viz_queries, stats.viz_unmeasured, stats.viz_tests, stats.viz_predicated);
  }
  for (const auto& [reason, count] : stats.skipped) {
    REXLOG_INFO("[shadow]   skipped {}: {}", count, reason);
  }
  if (executor_->upscale_active()) {
    const exec::SceneUpscale::Stats u = executor_->TakeUpscaleStats();
    REXLOG_INFO("[shadow]   upscaler {}: {} scenes, {} without history, {} without a camera, {} failed; "
                "draws' motion: {} matched, {} shared, {} new objects, {} too far, {} other; "
                "{} with transparent effects masked",
                executor_->upscale_name(), u.calls, u.resets, u.no_camera, u.failures, u.matched,
                u.shared, u.new_object, u.too_far, u.unknown, u.reactive);
  }
  executor_->ResetStats();
  totals_ = {};
}

}  // namespace renderer::live
