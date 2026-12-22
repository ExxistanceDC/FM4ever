#include "gpu/frame_timing.h"
#include "app/dev_tools.h"
#include "app/install_paths.h"

// GetThreadTimes; first, so no header brings in min/max macros.
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include "app/win32_shim.h"
#endif




#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/system/interfaces/graphics.h>
#include <rex/ui/presenter.h>

#include "game/aspect.h"
#include "game/benchmark.h"
#include "game/frame_probe.h"
#include "game/loop_rate.h"
#include "gpu/frame_stats.h"
#if FM4_HAS_STREAMLINE
#include "gpu/framegen.h"
#endif
#include "gpu/render_rate.h"
#include "gpu/vrr_status.h"
#include "app/path_text.h"

// The frame-rate and frame-pacing reports: developer tools (FM4EVER_DEV_TOOLS), not in
// the end-user build.
#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_INT32(fm4_fps_report_seconds, 0, "FM4",
                     "Log the game's frame rate (its swaps) and the host present rate every N "
                     "seconds (0 = off)");
REXCVAR_DEFINE_INT32(fm4_frame_pacing_seconds, 0, "FM4",
                     "Frame pacing: every N seconds, log how evenly the game's frames (its swaps) "
                     "and the presents to the display came - median, 95th / 99th percentile and "
                     "worst interval, intervals over 25 ms, a histogram (0 = off)");
REXCVAR_DEFINE_STRING(fm4_frame_pacing_csv, "", "FM4",
                      "Frame pacing: also write every swap and present to this CSV (kind, time and "
                      "interval in ms; relative to the log's folder), for plotting. Empty = none");
#endif

REXCVAR_DECLARE(std::string, log_file);
REXCVAR_DECLARE(bool, d3d12_present_vsync);  // PC DISPLAY > VSYNC (SDK presenter)
// Off = as on the Xbox 360.
REXCVAR_DEFINE_BOOL(fm4_perf_overlay, false, "FM4",
                    "Performance overlay (PC DISPLAY): the game's frame rate, average frame time "
                    "and 1% low; GPU and CPU time a frame, the render resolution and upscaler, the "
                    "frame rate cap, VSync and, on NVIDIA, whether the display runs with VRR "
                    "(G-SYNC), in the top-right corner. "
                    "Drawn over the presented image only, never into the game's frame or captures; "
                    "needs the native renderer presenting");

// The present interval (CRenderThread::SetPresentInterval's hook) is gpu\render_rate.cpp's.

// The game time each frame shows: the game thread runs one simulation step a vblank and
// queues every step to the render thread, which executes the newest ones and skips the
// rest - every other one at present interval 2, more when it is behind. CRenderThread's
// ExecuteFrame (sub_822E50F8(queue, skip)) reads the frame it executes from queue+0x38,
// whose +8 is the step's index (`lwz r11,56(r11)`, `lwz r11,8(r11)` at 0x822E5120 /
// 0x822E5124, r11 the queue); an execution that swaps (fm4::aspect::RenderFrame advanced)
// is a frame shown, and the indices between two shown frames are the steps it advanced.
// Measured in the Amalfi benchmark with the GPU behind (2x2, interpolation, ~25 fps):
// about 15% of the shown frames advanced 4 steps instead of 2, and their wheels turned
// twice as far (FM4_DEBUG_WHEEL_TRACE). For the pacing CSV and frame sequences only.
namespace {
constexpr uint32_t kStepSlots = 16;
std::atomic<uint64_t> g_frame_steps[kStepSlots];  // by render frame: (frame + 1) << 32 | steps
std::atomic<uint64_t> g_frame_step_index[kStepSlots];  // by render frame: (frame + 1) << 32 | index
}  // namespace

REX_EXTERN(__imp__sub_822E50F8);
REX_HOOK_RAW(sub_822E50F8) {
  auto load = [base](uint32_t address) {
    uint32_t v;
    std::memcpy(&v, base + address, 4);
    return __builtin_bswap32(v);
  };
  const uint32_t queue = ctx.r3.u32;
  const uint32_t frame = queue ? load(queue + 0x38) : 0;
  const uint32_t index = frame ? load(frame + 8) : 0;
  const uint32_t before = fm4::aspect::RenderFrame();
  fm4::game::RenderExecuteBegin(queue, index);  // (game\loop_rate.cpp)
  fm4::game::probe::ExecuteBegin(before);       // (game\frame_probe.cpp)



  __imp__sub_822E50F8(ctx, base);
  const bool drawn = frame && fm4::aspect::RenderFrame() != before;
  fm4::game::probe::ExecuteEnd(drawn);
  fm4::game::RenderExecuteEnd(drawn);
  if (!frame || fm4::aspect::RenderFrame() == before) return;  // skipped: nothing shown
  static uint32_t last_index = 0;  // the render thread's only
  static bool have_last = false;
  const uint32_t steps = have_last ? std::min(index - last_index, 255u) : 0;
  last_index = index;
  have_last = true;
  g_frame_steps[before % kStepSlots].store(uint64_t(before + 1) << 32 | steps,
                                           std::memory_order_release);
  g_frame_step_index[before % kStepSlots].store(uint64_t(before + 1) << 32 | index,
                                                std::memory_order_release);
  // FM4_DEBUG_FRAME_STEPS=<lines> (test aid): each shown frame's steps into the log.
  static int64_t trace = [] {
    const char* v = FM4_DEV_GETENV("FM4_DEBUG_FRAME_STEPS");
    return v ? std::atoll(v) : 0;
  }();
  if (trace > 0) {
    --trace;
    REXLOG_INFO("[steps] render frame {}: game step {}, {} since the frame shown before", before,
                index, steps);
  }
}

namespace fm4::gpu {

uint32_t GameFrameSteps() {
  uint32_t frame;
  if (!fm4::aspect::GpuRenderFrame(&frame)) return 0;
  const uint64_t v = g_frame_steps[frame % kStepSlots].load(std::memory_order_acquire);
  return uint32_t(v >> 32) == frame + 1 ? uint32_t(v) : 0;
}

uint32_t GameStepOfGpuFrame() {
  uint32_t frame;
  if (!fm4::aspect::GpuRenderFrame(&frame)) return 0;
  const uint64_t v = g_frame_step_index[frame % kStepSlots].load(std::memory_order_acquire);
  return uint32_t(v >> 32) == frame + 1 ? uint32_t(v) : 0;
}

namespace {

using Clock = std::chrono::steady_clock;

class FrameTiming : public rex::system::IGpuObserver {
 public:
  explicit FrameTiming(rex::system::IGraphicsSystem* graphics) : graphics_(graphics) {}

  void OnSwap(const rex::system::GpuSwapInfo&) override {
    RefreshPresentInterval();  // FRAME RATE changed
    const Clock::time_point now = Clock::now();
    bool presents_known = false;
    const uint64_t presents = Presents(&presents_known);
    std::lock_guard lock(mutex_);
    presents_known_ = presents_known;
    swaps_.push_back({now, presents});
    // The last ten seconds (the overlay's 1% low), and at least two swaps (a longer hitch is one
    // interval).
    while (swaps_.size() > 2 && now - swaps_[1].time > std::chrono::seconds(10)) swaps_.pop_front();
    Log(now, presents);
    Pace(now);
    Bench(now);
  }

  bool OverlayLines(std::vector<std::string>* lines) {
    const bool on = REXCVAR_GET(fm4_perf_overlay);
    std::lock_guard lock(mutex_);
    if (on != overlay_on_) {
      overlay_on_ = on;
      overlay_lines_.clear();
      REXLOG_INFO("[perf-overlay] {}", on ? "on" : "off");
    }
    if (!on) return false;
    const Clock::time_point now = swaps_.empty() ? Clock::now() : swaps_.back().time;
    if (overlay_lines_.empty() || now - overlay_updated_ >= std::chrono::milliseconds(500)) {
      UpdateOverlay();
      overlay_updated_ = now;
    }
    *lines = overlay_lines_;
    return true;
  }

  // The game's frames a second over the swaps of the last second, as the overlay counts them.
  double FrameRate() {
    std::lock_guard lock(mutex_);
    if (swaps_.size() < 2) return 0.0;
    const Clock::time_point last = swaps_.back().time;
    size_t first = swaps_.size() - 2;
    while (first > 0 && last - swaps_[first - 1].time <= std::chrono::seconds(1)) --first;
    const double duration = std::chrono::duration<double>(last - swaps_[first].time).count();
    return duration > 0.0 ? double(swaps_.size() - 1 - first) / duration : 0.0;
  }

  void NoteFrameCost(double gpu_ms, double cpu_ms) {
    std::lock_guard lock(mutex_);
    cost_gpu_ms_ += gpu_ms;
    cost_cpu_ms_ += cpu_ms;
    ++cost_frames_;
  }

 private:
  struct Swap {
    Clock::time_point time;
    uint64_t presents;  // host presents by then
  };

  uint64_t Presents(bool* known) const {
    const rex::ui::Presenter* presenter = graphics_ ? graphics_->presenter() : nullptr;
    *known = presenter != nullptr;
    return presenter ? presenter->present_count() : 0;
  }

  static uint64_t ThreadCpu100ns() {
    FILETIME creation, exit, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &creation, &exit, &kernel, &user)) return 0;
    auto value = [](const FILETIME& t) { return uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime; };
    return value(kernel) + value(user);
  }

  // The [fps] line every fm4_fps_report_seconds: frames per second, the host's presents per
  // second, and the CPU time of the GPU command processor thread per frame (observers run on it).
  void Log(Clock::time_point now, uint64_t presents) {
#if !FM4EVER_DEV_TOOLS
    (void)now;
    (void)presents;
  }
#else
    const int32_t seconds = REXCVAR_GET(fm4_fps_report_seconds);
    if (seconds <= 0) return;
    const uint64_t cpu = ThreadCpu100ns();
    if (!log_frames_++) {
      log_start_ = now;
      log_cpu_ = cpu;
      log_presents_ = presents;
    }
    if (now - log_start_ < std::chrono::seconds(seconds)) return;
    const double elapsed = std::chrono::duration<double>(now - log_start_).count();
    const double frames = double(log_frames_ - 1);
    REXLOG_INFO("[fps] {:.1f} frames/s over {:.1f} s{}; GPU thread CPU {:.1f} ms per frame",
                frames / elapsed, elapsed,
                presents_known_
                    ? fmt::format(", host presents {:.1f}/s", double(presents - log_presents_) / elapsed)
                    : std::string(),
                double(cpu - log_cpu_) / 1e4 / std::max(frames, 1.0));
    log_frames_ = 1;
    log_start_ = now;
    log_cpu_ = cpu;
    log_presents_ = presents;
  }
#endif

  // Frame pacing (fm4_frame_pacing_seconds / fm4_frame_pacing_csv): the intervals between the
  // game's swaps (measured here, when the command processor reaches them) and between the presents
  // to the display (the presenter's own times, SDK patch 51), on the same clock.
  struct Stream {
    int64_t last = 0;                 // ns; 0 = none yet
    std::vector<double> intervals;    // ms, this window
  };

  static int64_t Ns(Clock::time_point t) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
  }

  // A swap's row also gives the game steps its frame advanced (GameFrameSteps; 0 unknown).
  void Add(Stream& s, const char* kind, int64_t t, int steps = -1) {
    const double interval = s.last ? double(t - s.last) / 1e6 : 0.0;
    if (s.last) s.intervals.push_back(interval);
    s.last = t;
    if (csv_) {
      if (!csv_start_) csv_start_ = t;
      csv_ << kind << ',' << fmt::format("{:.3f},{:.3f},", double(t - csv_start_) / 1e6, interval);
      if (steps >= 0) csv_ << steps;
      csv_ << '\n';
    }
  }

  // "p50 16.7 p95 17.0 p99 17.4 max 18.2 ms, 0 over 25 ms [<14:0 14-19:600 ...]"
  static std::string Summary(std::vector<double> v) {
    if (v.empty()) return "none";
    std::sort(v.begin(), v.end());
    auto pct = [&v](double p) { return v[std::min(v.size() - 1, size_t(p * double(v.size() - 1) + 0.5))]; };
    static constexpr double kEdges[] = {14, 19, 25, 36, 50};  // ms: 60 fps sits in 14-19, 30 fps in 25-36
    size_t buckets[std::size(kEdges) + 1] = {};
    size_t over = 0;
    for (double x : v) {
      size_t b = 0;
      while (b < std::size(kEdges) && x >= kEdges[b]) ++b;
      ++buckets[b];
      if (x > 25.0) ++over;
    }
    return fmt::format("{} intervals, p50 {:.1f} p95 {:.1f} p99 {:.1f} max {:.1f} ms, {} over 25 ms "
                       "[<14:{} 14-19:{} 19-25:{} 25-36:{} 36-50:{} >50:{}]",
                       v.size(), pct(0.50), pct(0.95), pct(0.99), v.back(), over, buckets[0],
                       buckets[1], buckets[2], buckets[3], buckets[4], buckets[5]);
  }

  void Pace(Clock::time_point now) {
#if !FM4EVER_DEV_TOOLS
    (void)now;
  }
#else
    const int32_t seconds = REXCVAR_GET(fm4_frame_pacing_seconds);
    const std::string csv_name = REXCVAR_GET(fm4_frame_pacing_csv);
    if (seconds <= 0 && csv_name.empty()) return;
    if (!csv_name.empty() && !csv_opened_) {
      csv_opened_ = true;
      std::filesystem::path path(csv_name);
      if (path.is_relative()) path = fm4::install_paths::LogsDir(REXCVAR_GET(log_file)) / path;
      csv_.open(path, std::ios::trunc);
      if (csv_) {
        csv_ << "kind,time_ms,interval_ms,steps\n";
        REXLOG_INFO("[pacing] writing {}", fm4::PathText(path));
      }
    }
    const int64_t t = Ns(now);
    Add(swap_pacing_, "swap", t, int(GameFrameSteps()));
    const rex::ui::Presenter* presenter = graphics_ ? graphics_->presenter() : nullptr;
    if (presenter) {
      if (!presents_init_) {  // measure from now on, not the presents before
        presents_init_ = true;
        presents_seen_ = presenter->present_count();
      }
      present_times_.clear();
      presenter->PresentTimesAfter(presents_seen_, &present_times_);
      presents_seen_ = present_times_.size() < rex::ui::Presenter::kPresentTimeHistory
                           ? presents_seen_ + present_times_.size()
                           : presenter->present_count();
      for (int64_t p : present_times_) Add(present_pacing_, "present", p);
    }
    if (seconds <= 0) return;
    if (!pace_start_) pace_start_ = t;
    if (t - pace_start_ < int64_t(seconds) * 1000000000) return;
    REXLOG_INFO("[pacing] {:.1f} s: game {}; presents {}", double(t - pace_start_) / 1e9,
                Summary(swap_pacing_.intervals), Summary(present_pacing_.intervals));
    swap_pacing_.intervals.clear();
    present_pacing_.intervals.clear();
    pace_start_ = t;
  }
#endif

  // The benchmark's recorder (game\benchmark.cpp): every swap while it records, with the
  // presents to the display since the last one.
  void Bench(Clock::time_point now) {
    if (!fm4::benchmark::Recording()) {
      bench_presents_init_ = false;
      return;
    }
    const rex::ui::Presenter* presenter = graphics_ ? graphics_->presenter() : nullptr;
    bench_present_times_.clear();
    if (presenter) {
      if (!bench_presents_init_) {
        bench_presents_init_ = true;
        bench_presents_seen_ = presenter->present_count();
      }
      presenter->PresentTimesAfter(bench_presents_seen_, &bench_present_times_);
      bench_presents_seen_ = bench_present_times_.size() < rex::ui::Presenter::kPresentTimeHistory
                                 ? bench_presents_seen_ + bench_present_times_.size()
                                 : presenter->present_count();
    }
    fm4::benchmark::OnSwap(Ns(now), bench_present_times_);
  }

  // Milliseconds as the overlay shows them: one decimal below 100.
  static std::string Ms(double ms) {
    ms = std::min(ms, 9999.0);
    return ms < 99.95 ? fmt::format("{:.1f}", ms) : fmt::format("{:.0f}", ms);
  }

  // The end of the second line: VSync as the presenter applies it now (VSYNC ON"
  // rather than "VRR"", then "Sure" to both; the setting's cvar, so RUN
  // BENCHMARK's run, which holds it off, shows OFF), then the display's VRR state
  // where the driver reports it (gpu\vrr_status.h). Not a third line: the backing
  // would reach the race HUD's top-right block (renderer\exec\overlay_font.h).
  static std::string VsyncVrrFields() {
    std::string fields = REXCVAR_GET(d3d12_present_vsync) ? "  VSYNC ^ON" : "  VSYNC ^OFF";
    switch (CurrentVrrState()) {
      case VrrState::kOn: fields += "  VRR ^ON"; break;
      case VrrState::kOff: fields += "  VRR ^OFF"; break;
      case VrrState::kUnsupported: fields += "  NO VRR"; break;
      case VrrState::kUnknown: break;
    }
    return fields;
  }

  // The second line: GPU and CPU time a frame since the last update, the render
  // resolution and upscaler (the renderer's "{RENDER}"), the cap, VSync and VRR. Words as
  // renderer\exec\overlay_font.h reads them: two spaces between groups, '^' a value in letters.
  std::string SecondLine() {
    std::string line;
    if (cost_frames_) {
      line = fmt::format("GPU {} MS  CPU {} MS  ", Ms(cost_gpu_ms_ / double(cost_frames_)),
                         Ms(cost_cpu_ms_ / double(cost_frames_)));
    } else {
      line = "GPU - MS  CPU - MS  ";
    }
    cost_gpu_ms_ = cost_cpu_ms_ = 0.0;
    cost_frames_ = 0;
    const int cap = fm4::game::GameLoopCapFps();
    line += "{RENDER}  CAP " + (cap > 0 ? std::to_string(cap) : std::string("^OFF"));
    line += VsyncVrrFields();
    return line;
  }

  // Frame rate and time over the swaps of the last second (and at least the last interval); the 1%
  // low over all ten seconds kept, as RUN BENCHMARK counts it (frame_stats.h).
  void UpdateOverlay() {
    overlay_lines_.clear();
    if (swaps_.size() < 2) {
      overlay_lines_ = {"- FPS  - MS  ~1% LOW - FPS", SecondLine()};
      return;
    }
    const Clock::time_point last = swaps_.back().time;
    size_t first = swaps_.size() - 2;
    while (first > 0 && last - swaps_[first - 1].time <= std::chrono::seconds(1)) --first;
    const double duration = std::chrono::duration<double>(last - swaps_[first].time).count();
    const size_t intervals = swaps_.size() - 1 - first;
    std::vector<double> frame_ms;
    frame_ms.reserve(swaps_.size());
    for (size_t i = 0; i + 1 < swaps_.size(); ++i) {
      frame_ms.push_back(
          std::chrono::duration<double, std::milli>(swaps_[i + 1].time - swaps_[i].time).count());
    }
    const double fps = duration > 0.0 ? double(intervals) / duration : 0.0;
    const double average_ms = 1000.0 * duration / double(intervals);
    const double low = LowFps(std::move(frame_ms), 0.01);
    std::string line = fmt::format("{} FPS  {} MS  ~1% LOW {} FPS",
                                   std::lround(std::min(fps, 9999.0)), Ms(average_ms),
                                   std::lround(std::min(low, 9999.0)));
#if FM4_HAS_STREAMLINE
    // Frame generation: the frames shown a second, generated ones included.
    if (const double shown = fm4::framegen::ShownFrameRate(); shown > 0.0) {
      line += fmt::format("  SHOWN {} FPS", std::lround(std::min(shown, 9999.0)));
    }
#endif
    overlay_lines_.push_back(std::move(line));
    overlay_lines_.push_back(SecondLine());
  }

  rex::system::IGraphicsSystem* graphics_;
  std::mutex mutex_;
  std::deque<Swap> swaps_;
  bool presents_known_ = false;
  uint64_t log_frames_ = 0, log_cpu_ = 0, log_presents_ = 0;
  Clock::time_point log_start_;
  bool overlay_on_ = false;
  std::vector<std::string> overlay_lines_;
  Clock::time_point overlay_updated_;
  Stream swap_pacing_, present_pacing_;
  uint64_t presents_seen_ = 0;
  bool presents_init_ = false;
  std::vector<int64_t> present_times_;
  int64_t pace_start_ = 0;
  bool csv_opened_ = false;
  std::ofstream csv_;
  int64_t csv_start_ = 0;
  bool bench_presents_init_ = false;
  uint64_t bench_presents_seen_ = 0;
  std::vector<int64_t> bench_present_times_;
  // The overlay's GPU / CPU time since its last update (NoteFrameCost).
  double cost_gpu_ms_ = 0.0, cost_cpu_ms_ = 0.0;
  uint64_t cost_frames_ = 0;
};

// Called by the graphics system until it is destroyed: lives until static destruction.
std::unique_ptr<FrameTiming> g_timing;

}  // namespace

void InstallFrameTiming(rex::system::IGraphicsSystem* graphics) {
  if (!graphics || g_timing) return;
  g_timing = std::make_unique<FrameTiming>(graphics);
  if (!graphics->AddObserver(g_timing.get())) {
    REXLOG_WARN("[fm4] frame timing: the GPU plugin does not support observers");
  }
}

bool PerfOverlayLines(std::vector<std::string>* lines) {
  return g_timing && g_timing->OverlayLines(lines);
}

double GameFrameRate() { return g_timing ? g_timing->FrameRate() : 0.0; }

void NotePerfOverlayFrameCost(double gpu_ms, double cpu_ms) {
  if (g_timing && REXCVAR_GET(fm4_perf_overlay)) g_timing->NoteFrameCost(gpu_ms, cpu_ms);
}

}  // namespace fm4::gpu
