// The display's cadence for VSYNC ON (gpu\display_pacing.h).
#include "gpu/display_pacing.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dxgi1_2.h>
#include <intrin.h>
#include <wrl/client.h>
#else
#include "app/win32_shim.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/logging.h>

#include "app/dev_tools.h"
#include "app/user_settings.h"
#if !defined(_WIN32)
#include "app/display_sdl.h"
#endif
#include "game/loop_rate.h"

REXCVAR_DEFINE_BOOL(fm4_present_phase_lock, true, "FM4",
                    "With VSYNC ON and the display's refresh 2-4 times the game's frame rate (60 on 120 "
                    "Hz), each frame's present waits for the middle of a refresh of the display's "
                    "vblank grid, every frame the same number of refreshes after the last, so no "
                    "present lands on a vblank and slips a refresh (on Vulkan this also holds each "
                    "frame for those refreshes). The game's frames and timing are unchanged. false: "
                    "presented when drawn");
REXCVAR_DEFINE_BOOL(fm4_present_display_pacing, true, "FM4",
                    "With VSYNC ON, the display's refresh a whole multiple (1-4) of the game's frame rate (60 "
                    "on 60 / 59.94 / 120 / 240 Hz) and the game drawing every frame, the game loop is paced by "
                    "the display's refreshes instead of the Xbox 360's 60 Hz vblank: no frame lost or doubled "
                    "when the refresh is not exactly 60 x N (119.98 or 59.94 Hz), on Direct3D 12 and "
                    "Vulkan. The game's speed is unchanged (each frame advances its measured time). false: the "
                    "loop on the vblank, as in 0.7.5");
REXCVAR_DEFINE_BOOL(fm4_present_display_plan, true, "FM4",
                    "While the game loop is paced by the display (fm4_present_display_pacing), each frame's "
                    "present is planned from the vblank the frame before goes up at, and the frame arrives "
                    "earlier before it: its GPU work has 1.2 to 1.7 refreshes at 2+ refreshes a frame (60 on 120 "
                    "Hz; as the GPU's measured frames need) and 0.95 of the refresh at one (60 on 60 Hz) "
                    "before its vblank (0.7.7). false: 0.7.6's slot (one refresh of GPU time; half at one refresh a frame)");
REXCVAR_DEFINE_BOOL(fm4_present_grid_from_presents, false, "FM4",
                    "Linux and the Steam Deck: the display's vblank grid for VSYNC ON's pacing from the times "
                    "the presents were shown (VK_KHR_present_wait). Under gamescope those are no refresh grid "
                    "and the game fell to 20 fps for seconds at a time. false: no grid there, the game loop on "
                    "the Xbox 360's vblank and each frame presented as drawn, as in 0.7.6. Windows has a vblank "
                    "wait of its own and ignores this")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
FM4_DEV_CVAR_DOUBLE(fm4_debug_present_phase, 0.5, "FM4",
                    "Test aid: where in a refresh fm4_present_phase_lock calls Present (0 = at a "
                    "vblank, 0.5 = the middle)");
FM4_DEV_CVAR_BOOL(fm4_debug_vblank_from_presents, false, "FM4",
                  "Test aid: on Windows with Vulkan, the display's vblank grid from the times the "
                  "presents were shown (VK_KHR_present_wait), as on Linux, instead of IDXGIOutput::WaitForVBlank");

namespace fm4::display_pacing {

int64_t QpcNow() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

double QpcPerMs() {
  static const double per_ms = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return double(f.QuadPart) / 1000.0;
  }();
  return per_ms;
}

void WaitUntilQpc(int64_t until) {
  static thread_local HANDLE timer =
      CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  const int64_t early = int64_t(QpcPerMs() * 0.5);
  int64_t now = QpcNow();
  if (until - now > early && timer) {
    LARGE_INTEGER due;
    due.QuadPart = -int64_t(double(until - early - now) / QpcPerMs() * 10000.0);
    if (due.QuadPart < 0 && SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0)) {
      WaitForSingleObject(timer, 100);
    }
  }
  while (QpcNow() < until) _mm_pause();
}

double QueryExactRefresh() {
#if defined(_WIN32)
  const std::wstring device = fm4::settings::GameDisplayName();
  UINT32 paths = 0, modes = 0;
  if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) != ERROR_SUCCESS) return 0.0;
  std::vector<DISPLAYCONFIG_PATH_INFO> path(paths);
  std::vector<DISPLAYCONFIG_MODE_INFO> mode(modes);
  if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path.data(), &modes, mode.data(), nullptr) !=
      ERROR_SUCCESS) {
    return 0.0;
  }
  for (UINT32 i = 0; i < paths; ++i) {
    const DISPLAYCONFIG_RATIONAL r = path[i].targetInfo.refreshRate;
    if (!r.Denominator || !r.Numerator) continue;
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
    source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source.header.size = sizeof(source);
    source.header.adapterId = path[i].sourceInfo.adapterId;
    source.header.id = path[i].sourceInfo.id;
    if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS && device == source.viewGdiDeviceName) {
      return double(r.Numerator) / double(r.Denominator);
    }
  }
  return 0.0;
#else
  return 0.0;
#endif
}

namespace {

using Clock = std::chrono::steady_clock;

#if defined(_WIN32)
// QueryExactRefresh every 2 s on a thread of its own while asked for (a display query can take milliseconds; the
// present path only reads the latest): a window moved to another display, or a display's mode changed, is seen
// within 2 s. Started on first use, stopped and joined at exit.
class RefreshWatch {
 public:
  RefreshWatch() : thread_([this](std::stop_token stop) { Run(stop); }) {}
  double Hz() {
    asked_.store(Clock::now().time_since_epoch().count(), std::memory_order_relaxed);
    return hz_.load(std::memory_order_relaxed);
  }

 private:
  void Run(std::stop_token stop) {
    std::mutex mutex;
    std::condition_variable_any wake;
    std::unique_lock lock(mutex);
    while (!stop.stop_requested()) {
      const Clock::duration since =
          Clock::now().time_since_epoch() - Clock::duration(asked_.load(std::memory_order_relaxed));
      if (since < std::chrono::seconds(4)) hz_.store(QueryExactRefresh(), std::memory_order_relaxed);
      wake.wait_for(lock, stop, std::chrono::seconds(2), [] { return false; });
    }
  }

  std::atomic<double> hz_{0.0};
  std::atomic<int64_t> asked_{Clock::now().time_since_epoch().count()};
  std::jthread thread_;  // last: starts once the members above exist; joined first
};
#endif

// The display's vblank grid: the vblanks' times, each indexed from the last one's (a missed wake counts
// its vblanks), the period fitted over the last ~2 s and the phase to their earliest (a wake or a shown present is
// only ever late). Windows: a thread of its own waits for each vblank of the game's display (IDXGIOutput::WaitForVBlank
// on the output named GameDisplayName, looked up again every 2 s: a window moved to another display follows) while
// asked, else idles. Elsewhere (and with the test aid): fed by NotePresentShown, a sample at each shown present,
// the nominal period from the display's mode.
class VblankClock {
 public:
  VblankClock() {
#if defined(_WIN32)
    thread_ = std::jthread([this](std::stop_token stop) { Run(stop); });
#endif
  }
  ~VblankClock() {
    if (thread_.joinable()) {
      thread_.request_stop();
      thread_.join();
    }
  }

  Grid Get() {
    asked_.store(QpcNow(), std::memory_order_relaxed);
    std::lock_guard lock(mutex_);
    return grid_;
  }

  // A shown present (the grid from presents).
  void Feed(int64_t t) {
    std::lock_guard feed(feed_mutex_);
    const double hz = ExactRefresh();
    const double nominal = hz > 1.0 ? QpcPerMs() * 1000.0 / hz : 0.0;
    if (nominal <= 0.0) return;
    if (std::abs(nominal - fed_nominal_) > 0.005 * nominal || t - last_fed_ > int64_t(QpcPerMs() * 2000.0)) {
      Reset();
      fed_nominal_ = nominal;
    }
    last_fed_ = t;
    Add(t, nominal);
  }

 private:
  static constexpr int kRing = 256;

#if defined(_WIN32)
  void Run(std::stop_token stop) {
    Microsoft::WRL::ComPtr<IDXGIOutput> output;
    std::wstring output_name;
    double nominal = 0.0;  // ticks, from the display's mode
    int64_t found_at = 0;
    while (!stop.stop_requested()) {
      const int64_t now = QpcNow();
      if (GridFromPresents() || now - asked_.load(std::memory_order_relaxed) > int64_t(QpcPerMs() * 2000.0)) {
        if (output) {
          output.Reset();
          Reset();
        }
        Sleep(100);
        continue;
      }
      if (!output || now - found_at > int64_t(QpcPerMs() * 2000.0)) {
        found_at = now;
        const std::wstring name = fm4::settings::GameDisplayName();
        const double hz = QueryExactRefresh();
        const double ticks = hz > 1.0 ? QpcPerMs() * 1000.0 / hz : 0.0;
        if (!output || name != output_name || std::abs(ticks - nominal) > 0.005 * nominal) {
          output = FindOutput(name);
          output_name = name;
          nominal = ticks;
          Reset();
        }
      }
      if (!output || nominal <= 0.0) {
        Sleep(100);
        continue;
      }
      if (FAILED(output->WaitForVBlank())) {
        output.Reset();
        Sleep(100);
        continue;
      }
      Add(QpcNow(), nominal);
    }
  }

  static Microsoft::WRL::ComPtr<IDXGIOutput> FindOutput(const std::wstring& name) {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return nullptr;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    for (UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
      Microsoft::WRL::ComPtr<IDXGIOutput> output;
      for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
        DXGI_OUTPUT_DESC desc = {};
        if (SUCCEEDED(output->GetDesc(&desc)) && name == desc.DeviceName) return output;
      }
    }
    return nullptr;
  }
#endif

  void Reset() {
    count_ = 0;
    grid_period_ = 0.0;
    std::lock_guard lock(mutex_);
    grid_ = {};
  }

  // A vblank seen at `t`: its index from the last one's. (Numbering from the fitted grid
  // instead, to keep a wake late by over half a refresh from shifting the count, the numbering
  // followed the fit and the fit the numbering, the period drifted 0.8 % in a minute.)
  void Add(int64_t t, double nominal) {
    int64_t index = 0;
    if (count_) {
      const int64_t last = (count_ - 1) % kRing;
      const double period = grid_period_ > 0.0 ? grid_period_ : nominal;
      index = index_[last] + std::max<int64_t>(1, std::llround(double(t - time_[last]) / period));
    }
    time_[count_ % kRing] = t;
    index_[count_ % kRing] = index;
    ++count_;
    if (count_ < 16) return;
    const int64_t n = std::min<int64_t>(count_, kRing);
    const int64_t newest = (count_ - 1) % kRing, oldest = (count_ - n) % kRing;
    // The period: over the window once it spans ~2 s of refreshes, the display mode's until then.
    double period = nominal;
    const int64_t spanned = index_[newest] - index_[oldest];
    if (spanned >= 120 && spanned > 0) {
      period = double(time_[newest] - time_[oldest]) / double(spanned);
      if (std::abs(period - nominal) > 0.01 * nominal) period = nominal;  // a hiccup in the window
    }
    grid_period_ = period;
    double phase = 1e300;
    for (int64_t k = 0; k < n; ++k) {
      const int64_t i = (count_ - 1 - k) % kRing;
      phase = std::min(phase, double(time_[i]) - double(index_[i]) * period);
    }
    // Shown presents are a grid only where they are shown at refreshes. Measured on Windows in a window
    // (Vulkan, NVIDIA): the present waits returned at the presents' own pace, not on 8.33 ms steps, and a grid fitted
    // to them followed the loop that followed it - 61.2 frames a second on a 120 Hz display. So the samples must sit
    // within a quarter refresh of the grid (nine in ten), else there is no grid and the loop keeps the vblank.
    if (fed_nominal_ > 0.0) {
      double residuals[kRing];
      for (int64_t k = 0; k < n; ++k) {
        const int64_t i = (count_ - 1 - k) % kRing;
        residuals[k] = double(time_[i]) - double(index_[i]) * period - phase;
      }
      const int64_t p90 = n * 9 / 10;
      std::nth_element(residuals, residuals + p90, residuals + n);
      if (residuals[p90] > 0.25 * period) {
        if (!off_grid_logged_) {
          off_grid_logged_ = true;
          REXLOG_INFO("[present] the shown presents are not on a refresh grid (nine in ten within {:.2f} ms of it, "
                      "not {:.2f}): the game loop stays on the vblank",
                      residuals[p90] / QpcPerMs(), 0.25 * period / QpcPerMs());
        }
        std::lock_guard lock(mutex_);
        grid_ = {};
        return;
      }
    }
    std::lock_guard lock(mutex_);
    grid_ = {phase, period, t};
  }

  std::mutex mutex_;  // grid_
  Grid grid_;
  std::atomic<int64_t> asked_{0};
  // The thread's own (Windows), or the feeders' under feed_mutex_.
  std::mutex feed_mutex_;
  int64_t time_[kRing] = {}, index_[kRing] = {};
  int64_t count_ = 0;
  double grid_period_ = 0.0;
  double fed_nominal_ = 0.0;  // the display mode's period while fed by shown presents (0: the vblank waits)
  int64_t last_fed_ = 0;
  bool off_grid_logged_ = false;
  std::jthread thread_;  // last: joined first
};

VblankClock& Clock_() {
  static VblankClock clock;
  return clock;
}

// The cadence the present path offers (0: none), when it last said so, and the loop's start offset after a vblank
// (QPC ticks; the phase control).
std::atomic<uint32_t> g_cadence_n{0};
std::atomic<int64_t> g_cadence_stamp{0};
std::atomic<double> g_loop_offset{0.0};
// Whole refreshes the loop's start moves (+ later), from the plan's steering; taken by the loop.
std::atomic<int> g_loop_slip{0};

// The native renderer's GPU time of the last 128 frames (ms; NoteGpuFrame), and their 98th percentile on request.
class GpuTimes {
 public:
  void Add(double ms) {
    std::lock_guard lock(mutex_);
    ms_[count_++ % kN] = ms;
  }
  double P98() {
    double copy[kN];
    size_t n;
    {
      std::lock_guard lock(mutex_);
      n = std::min<size_t>(count_, kN);
      std::copy(ms_, ms_ + n, copy);
    }
    if (n < 16) return 0.0;
    const size_t at = n * 98 / 100;
    std::nth_element(copy, copy + at, copy + n);
    return copy[at];
  }

 private:
  static constexpr size_t kN = 128;
  std::mutex mutex_;
  double ms_[kN] = {};
  size_t count_ = 0;
};
GpuTimes g_gpu_times;

// How far before its slot (refreshes) the phase control places a frame's arrival at N >= 2. Measured (the
// benchmark replay, windowed): with a quarter refresh the replay's heaviest moments brought frames 5-7 ms later than
// usual past their slot; half a refresh is 0.7.5's average hold, the margin a refresh.
constexpr double kDisplayLead = 0.5;

}  // namespace

double ExactRefresh() {
#if defined(_WIN32)
  static RefreshWatch watch;
  return watch.Hz();
#else
  fm4::display_sdl::RequestRefresh();
  return fm4::display_sdl::Current().refresh_hz;
#endif
}

uint32_t CadenceInterval(double refresh_hz, double frame_hz) {
  if (refresh_hz <= 0.0 || frame_hz <= 0.0) return 0;
  const double n = std::round(refresh_hz / frame_hz);
  if (n < 1.0 || n > 4.0 || std::abs(refresh_hz - n * frame_hz) > 0.005 * refresh_hz) return 0;
  return uint32_t(n);
}

Grid DisplayGrid() { return Clock_().Get(); }

bool GridFresh(const Grid& grid, int64_t now) {
  return grid.period > 0.0 && now - grid.newest <= int64_t(QpcPerMs() * 100.0);
}

bool GridFromPresents() {
#if defined(_WIN32)
  return REXCVAR_GET(fm4_debug_vblank_from_presents);
#else
  return true;
#endif
}

bool DisplayGridUsed() {
#if defined(_WIN32)
  return ShownPresentGridUsed(true, REXCVAR_GET(fm4_present_grid_from_presents));
#else
  return ShownPresentGridUsed(false, REXCVAR_GET(fm4_present_grid_from_presents));
#endif
}

void NotePresentShown(int64_t t) {
  if (GridFromPresents() && DisplayGridUsed()) Clock_().Feed(t);
}

void NoteGpuFrame(double gpu_ms) {
  if (gpu_ms > 0.0 && gpu_ms < 1000.0) g_gpu_times.Add(gpu_ms);
}

bool GetLoopCadence(LoopCadence* out) {
  const uint32_t n = g_cadence_n.load(std::memory_order_relaxed);
  if (n < 1 || !REXCVAR_GET(fm4_present_display_pacing)) return false;
  const int64_t now = QpcNow();
  // The present path says so at every frame: not for a quarter second (UI paints, a minimised window, a swap chain
  // being made), and the loop goes back to the vblank.
  if (now - g_cadence_stamp.load(std::memory_order_relaxed) > int64_t(QpcPerMs() * 250.0)) return false;
  const Grid grid = DisplayGrid();
  if (!GridFresh(grid, now)) return false;
  out->origin = grid.origin;
  out->period = grid.period;
  out->offset = g_loop_offset.load(std::memory_order_relaxed);
  out->n = n;
  out->slip = g_loop_slip.exchange(0, std::memory_order_relaxed);
  return true;
}

// 0.7.5 held every present to a mid-refresh slot on the display's clock while the game loop ran on the
// guest vblank's 60.000 Hz. A display at 119.982 Hz (GitHub issue 50) takes 59.991 frames a second at sync interval 2:
// the guest's frames gained one on the display every 1 / (60 - 59.991) = 111 s, and that frame was lost - the GPU
// thread's swaps ran at exactly 60.000 in the reporter's logs with one 33 ms frame every 90-140 s, "none of the game's
// threads". At interval 1 a 59.94 Hz display drops one every 17 s the same way, and Vulkan's MAILBOX /
// FIFO do the same. So with the cadence a whole number N of refreshes, the present path offers it to the game loop
// (GetLoopCadence; game\loop_rate.cpp paces its iterations every N of the display's vblanks instead of the guest
// vblank, each advancing its measured time, so the game's speed is unchanged), and the game's frames and the display's
// refreshes come from one clock: none gained, none lost, however far the display is from 60 x N. Where in a refresh the
// frames arrive is steered from the loop's side: its start offset moves (at most 0.02 ms a frame) until they arrive
// kDisplayLead before the mid-refresh slot at N >= 2 (the slot still holds an early frame - in a window the desktop
// composes a present's refresh counts from its call - and a late one goes at once up to half a refresh past it: a
// refresh of margin, the hold half a refresh, 0.7.5's average), and at the middle of a refresh at N = 1 (presented as
// drawn: half a refresh of margin each way, 8.3 ms at 60 Hz, the latency 0.7.5's average). Not with VRR (no fixed
// grid), UI paints or fm4_present_display_pacing off: the slot alone at N >= 2, as before.
Pacer::Outcome Pacer::Before(const Frame& f) {
  if (f.ui) return {};
  const int64_t now = QpcNow();
  Grid grid;
  // No grid used here (Linux and the Deck without fm4_present_grid_from_presents): presented as drawn, the
  // loop on the vblank.
  if (!DisplayGridUsed()) {
    g_cadence_n.store(0, std::memory_order_relaxed);
    return {};
  }
  bool want = f.n >= 1 && REXCVAR_GET(fm4_present_display_pacing) && !f.vrr;
  if (want) {
    grid = DisplayGrid();
    want = GridFresh(grid, now);
  }
  if (!want) {
    g_cadence_n.store(0, std::memory_order_relaxed);
    phase_init_ = false;
    ResetPlan();
    if (!grid.period && f.n >= 2) grid = DisplayGrid();
    return Lock(f, false, grid, now);
  }
  g_cadence_n.store(f.n, std::memory_order_relaxed);
  g_cadence_stamp.store(now, std::memory_order_relaxed);
  if (!fm4::game::GameLoopDisplayPaced()) {
    // The loop still on the vblank (a loading screen, a scene the game draws every other frame, the first frames):
    // the slot alone, as before.
    phase_init_ = false;
    ResetPlan();
    return Lock(f, false, grid, now);
  }
  if (REXCVAR_GET(fm4_present_display_plan)) return PlanDisplay(f, grid, now);
  ResetPlan();
  if (lock_state_ != 4) {
    lock_state_ = 4;
    REXLOG_INFO("[present] {}: the game loop is paced by the display, every {} refresh{} (the display's vblanks every "
                "{:.4f} ms{}); each frame {}",
                who_, f.n, f.n == 1 ? "" : "es", grid.period / QpcPerMs(),
                GridFromPresents() ? ", from the shown presents" : "",
                f.n >= 2 ? "arrives about half a refresh before its slot at the middle of a refresh"
                         : "is presented as drawn, at about the middle of a refresh");
  }
  Outcome out;
  out.display = true;
  if (!f.new_frame) return out;
  // The phase control: this frame's arrival in its refresh against the target, averaged; the loop's offset follows a
  // twentieth of it a frame, at most 0.02 ms.
  double slot = 0.5;
#if FM4EVER_DEV_TOOLS
  slot = std::clamp(REXCVAR_GET(fm4_debug_present_phase), 0.05, 0.95);
#endif
  const double target = f.n >= 2 ? slot - kDisplayLead : slot;
  const double period = grid.period;
  const double x = (double(now) - grid.origin) / period;
  double error = (x - std::floor(x)) - target;
  error -= std::floor(error + 0.5);  // to [-0.5, 0.5)
  if (!phase_init_) {
    phase_init_ = true;
    phase_error_ = error;
  } else {
    phase_error_ += 0.05 * (error - phase_error_);
  }
  const double most = QpcPerMs() * 0.02;
  const double step = std::clamp(phase_error_ * period * 0.05, -most, most);
  const double limit = 2.0 * double(std::max<uint32_t>(f.n, 1)) * period;
  g_loop_offset.store(std::clamp(g_loop_offset.load(std::memory_order_relaxed) - step, -limit, limit),
                      std::memory_order_relaxed);
  if (f.n < 2) {
    lock_anchored_ = false;
    return out;
  }
  Outcome locked = Lock(f, true, grid, now);
  locked.display = true;
  return locked;
}

// The loop paced by the display, 0.7.7 (gpu\display_pacing_plan.h): each frame's call planned from the
// vblank the frame before goes up at, the frame steered to arrive `lead` before it (fine steps of the loop's start,
// whole-refresh slips), the lead following the GPU's measured frame times. GitHub issue 50 (0.7.6, a 2080 Ti at ~8 ms
// a frame, 119.982 Hz, 60): frames called on time at 0.7.6's mid-refresh slot went up a refresh late, "4.2 ms before
// the refresh it missed", one every 3-20 s: their GPU work had one refresh from the frame's arrival; now 1.2 to 1.7.
Pacer::Outcome Pacer::PlanDisplay(const Frame& f, const Grid& grid, int64_t now) {
  const SlotTiming timing = SlotTimingFor(f.n);
  const double period = grid.period;
  // The lead: toward what the GPU's frames need (their 98th percentile, 1.5 ms spare), 0.003 refresh a frame at most,
  // about the loop's own fine steps (0.02 ms a frame at 120 Hz), so the frames follow it without a slip.
  const double gpu = g_gpu_times.P98() * QpcPerMs() / period;
  const double wanted = LeadFor(f.n, gpu, 1.5 * QpcPerMs() / period);
  const bool first = lead_ <= 0.0;
  lead_ = first ? wanted : lead_ + std::clamp(wanted - lead_, -0.003, 0.003);
  const auto budget_ms = [&] { return (double(f.n) - timing.after + lead_) * period / QpcPerMs(); };
  if (lock_state_ != 5 || plan_logged_n_ != f.n) {
    lock_state_ = 5;
    plan_logged_n_ = f.n;
    lead_logged_ = lead_;
    lead_logged_at_ = now;
    REXLOG_INFO("[present] {}: the game loop is paced by the display, every {} refresh{} (the display's vblanks every "
                "{:.4f} ms{}); each frame presented {:.1f} ms before its vblank, its GPU work given {:.1f} ms from its "
                "arrival (the GPU's frames up to {:.1f} ms)",
                who_, f.n, f.n == 1 ? "" : "es", period / QpcPerMs(),
                GridFromPresents() ? ", from the shown presents" : "", (double(f.n) - timing.after) * period / QpcPerMs(),
                budget_ms(), gpu * period / QpcPerMs());
  } else if (std::abs(lead_ - lead_logged_) >= 0.1 && now - lead_logged_at_ > int64_t(QpcPerMs() * 10000.0)) {
    lead_logged_ = lead_;
    lead_logged_at_ = now;
    REXLOG_INFO("[present] {}: the GPU's frames take up to {:.1f} ms: each frame's GPU work now given {:.1f} ms", who_,
                gpu * period / QpcPerMs(), budget_ms());
  }
  Outcome out;
  out.display = true;
  if (!f.new_frame) return out;
  auto refreshes = [&](int64_t qpc) { return (double(qpc) - grid.origin) / period; };
  // This frame's arrival against the target the plan set for it (the next slot less the lead).
  const bool measured = planner_.anchored() && planner_.n() == f.n;
  const double err = measured ? refreshes(now) - (planner_.NextSlot() - lead_) : 0.0;
  const SlotPlanner::Plan plan = planner_.PlanFrame(refreshes(now), f.n, lead_);
  const int64_t call = int64_t(grid.origin + plan.call * period);
  if (call > QpcNow()) WaitUntilQpc(call);
  out.hold = std::max<int64_t>(0, call - now);
  out.locked = true;
  int slip = 0;
  const double step = steer_.Step(err, measured && !plan.fresh, f.n, &slip);
  const double most = QpcPerMs() * 0.02;
  const double limit = 2.0 * double(std::max<uint32_t>(f.n, 1)) * period;
  if (step != 0.0) {
    g_loop_offset.store(
        std::clamp(g_loop_offset.load(std::memory_order_relaxed) - std::clamp(step * period, -most, most), -limit, limit),
        std::memory_order_relaxed);
  }
  if (slip) g_loop_slip.fetch_add(slip, std::memory_order_relaxed);
  return out;
}

// The slot: the frame's present waits for `origin + (j + 0.5) * period`, j = the last call's + N, so no
// present lands on a vblank and slips a refresh, and each frame is on screen N refreshes. The player's [flips] log
// (interval 2, 120.000 Hz) showed bursts of frames held 1 and 3 refreshes without it. A frame past its
// slot goes at once while it can still make the vblank after the slot: up to a quarter refresh, half with the loop
// paced by the display (the slots and the loop then share the display's clock, so a late frame is a delay, not drift);
// later it goes a refresh later. Frames so early they would wait more than a refresh (a refresh and a quarter with
// the loop paced by the display, whose frames come half a refresh early by design: with a refresh and a half, one
// frame more than a refresh late left the slots a refresh behind for half a minute, measured) twice in a
// row go a refresh earlier. The wait is capped near a refresh: longer holds of the presenting thread, which the
// game's render thread waits on, delayed the next frames and cost the 1 % low (36 against 54).
Pacer::Outcome Pacer::Lock(const Frame& f, bool display, const Grid& grid, int64_t now) {
  Outcome out;
  bool want = f.n >= 2 && f.new_frame && REXCVAR_GET(fm4_present_phase_lock);
  // VRR refreshing (G-SYNC): the display follows the flips, there is no fixed grid to lock to.
  if (want && f.vrr) {
    want = false;
    if (lock_state_ != 3) {
      lock_state_ = 3;
      REXLOG_INFO("[present] {}: phase lock off while the display refreshes with VRR", who_);
    }
  }
  if (!want) {
    lock_anchored_ = false;
    return out;
  }
  if (!GridFresh(grid, now)) {
    // No grid yet (the clock starts at the first ask) or the display stopped answering.
    if (lock_state_ != 1) {
      lock_state_ = 1;
      REXLOG_INFO("[present] {}: phase lock waiting for the display's vblanks; presents as drawn until then", who_);
    }
    lock_anchored_ = false;
    return out;
  }
  if (!display && lock_state_ != 2) {
    lock_state_ = 2;
    REXLOG_INFO("[present] {}: phase lock on: each frame presented at the middle of a refresh, every {} refreshes "
                "(the display's vblanks every {:.4f} ms)",
                who_, f.n, grid.period / QpcPerMs());
  }
  const double period = grid.period;
  const uint32_t n = f.n;
  double phase = 0.5;
#if FM4EVER_DEV_TOOLS
  phase = std::clamp(REXCVAR_GET(fm4_debug_present_phase), 0.05, 0.95);
#endif
  auto point = [&](int64_t j) { return grid.origin + (double(j) + phase) * period; };
  int64_t j;
  if (!lock_anchored_ || n != lock_n_ || double(now - lock_last_call_) > double(n) * period * 4.0) {
    // A fresh start: the next middle of a refresh.
    j = int64_t(std::ceil((double(now) - grid.origin) / period - 0.5));
  } else {
    j = lock_j_ + int64_t(n);
    double wait = point(j) - double(now);
    const double tolerance = display ? 0.5 : 0.25;
    while (wait < -tolerance * period) {
      ++j;
      ++out.late;
      wait += period;
    }
    early_run_ = !out.late && wait > (display ? kDisplayLead + 0.75 : 1.0) * period ? early_run_ + 1 : 0;
    if (early_run_ >= 2) {
      --j;
      ++out.early;
      early_run_ = 0;
    }
  }
  const int64_t call = int64_t(point(j));
  if (call > QpcNow()) WaitUntilQpc(call);
  out.hold = std::max<int64_t>(0, call - now);
  out.locked = true;
  lock_j_ = j;
  lock_n_ = n;
  lock_last_call_ = std::max(call, now);
  lock_anchored_ = true;
  return out;
}

}  // namespace fm4::display_pacing
