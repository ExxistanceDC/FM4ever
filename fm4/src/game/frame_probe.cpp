#include "game/frame_probe.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <intrin.h>
#else
#include <fcntl.h>
#include <unistd.h>

#include "app/win32_shim.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "game/aspect.h"
#include "game/benchmark.h"
#include "game/render_wait.h"
#include "game/stutter_log.h"
#if FM4EVER_DEV_TOOLS
#include "gpu/thread_profiler.h"
#endif

REXCVAR_DECLARE(int32_t, fm4_benchmark_seconds);

// The render thread's loop and its waits (default.xex 0.0.4.8, FM4ever's own analysis):
//   sub_822DADD8  one iteration of the render thread's loop (CRenderThread, r3 = the render
//                 thread's object): its per-iteration work (sub_822A7308 among it), then, when the
//                 game loop has queued frames, AcquireFrame (sub_822C0370) and the frame's
//                 execution (sub_822E50F8); with nothing queued, Sleep(0) (sub_8238C278(0, 1) at
//                 0x822DB4C0) and the next iteration.
//   sub_822B06B8  D3D's wait for the GPU to pass a fence (r3 = the device, r4 = the fence): while
//                 the fence the GPU has retired ([device+0x2B10]) is short of r4 (both against the
//                 last issued, device+0x2B1C), it calls sub_826EDE50 (0x822B0748); a fence not yet
//                 kicked is kicked first (sub_822FE9C8). The render thread waits here when it is
//                 ahead of the GPU thread (ring space, frames in flight, locked resources).
//   sub_826EDE50  one turn of that spin (db16cyc x 32, the GPU-hang timeout); the swap
//                 (sub_8237F598) also spins on it directly (the bl at 0x8237FCA0).
REX_EXTERN(__imp__sub_822DADD8);
REX_EXTERN(__imp__sub_822B06B8);
REX_EXTERN(__imp__sub_826EDE50);

#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_BOOL(fm4_debug_step_probe, false, "FM4",
                    "Development: every frame's game-thread times into "
                    "<logs>\\fm4-steps-<time>-game.csv, and at each F9 the game, render "
                    "and GPU threads' stacks about once a millisecond "
                    "into ...-samples-<n>.txt");

namespace {

int64_t QpcNow() {
  LARGE_INTEGER v;
  QueryPerformanceCounter(&v);
  return int64_t(v.QuadPart);
}

double QpcMsPerTick() {
  static const double ms = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return 1000.0 / double(f.QuadPart);
  }();
  return ms;
}

double Ms(int64_t ticks) { return double(ticks) * QpcMsPerTick(); }

uint64_t ThreadCycles() {
  ULONG64 cycles = 0;
  QueryThreadCycleTime(GetCurrentThread(), &cycles);
  return cycles;
}

// QueryThreadCycleTime counts TSC ticks: their rate against QPC since the process started.
const int64_t g_qpc0 = QpcNow();
const uint64_t g_tsc0 = __rdtsc();
double CyclesToMs(uint64_t cycles) {
  const int64_t dq = QpcNow() - g_qpc0;
  if (dq <= 0) return 0.0;
  const double per_ms = double(__rdtsc() - g_tsc0) / Ms(dq);
  return per_ms > 0.0 ? double(cycles) / per_ms : 0.0;
}

// (Not const: a logging test build names the CSV at start-up, LogTo, before the game's threads run.)
const char* g_csv_path = std::getenv("FM4_DEBUG_GAME_FRAME_CSV");
const char* const g_samples_spec = std::getenv("FM4_DEBUG_SLOW_SAMPLES");
bool g_enabled = g_csv_path || g_samples_spec;

// The step probe (fm4_debug_step_probe, InstallStepProbe): the files' common start, and an F9's
// request for stack samples (milliseconds to sample; taken by the GPU thread's next frame).
std::string g_step_base;
std::atomic<int64_t> g_step_request_ms{0};
uint32_t g_step_dumps = 0;

// ---- The game thread's iterations (its thread writes; the GPU thread reads) ----
struct Iteration {
  uint64_t index = 0;  // 1-based; 0 = empty slot
  int64_t work_start = 0, end = 0;
  double wait_before_ms = 0.0, work_ms = 0.0, cpu_ms = 0.0;
};
constexpr size_t kIterationSlots = 512;
std::array<Iteration, kIterationSlots> g_iterations;
std::atomic<uint64_t> g_iteration_count{0};
std::atomic<uint32_t> g_game_thread{0};

// ---- The render thread (its thread only, but for the finished records) ----
struct RenderFrame {
  uint32_t render_frame = 0;
  bool complete = false;
  bool other = false;  // executed by another thread than the render loop's (no span then)
  int64_t pre_start = 0, exec_start = 0, exec_end = 0;
  double pre_idle_ms = 0.0, pre_wait_ms = 0.0, pre_skip_ms = 0.0, pre_cpu_ms = 0.0;
  double exec_cpu_ms = 0.0, exec_wait_ms = 0.0;
  uint32_t idle_iterations = 0, skips = 0;
  uint64_t game_iteration = 0;
  // Its Present's interval (0 none seen; 1 the vblank; 0x80000000 immediate) and 1 when
  // FM4PresentInterval kept the vblank's for want of a new game loop iteration.
  uint32_t present = 0;
  bool present_kept = false;
};
constexpr size_t kRenderSlots = 128;
std::array<RenderFrame, kRenderSlots> g_render_frames;
std::mutex g_mutex;  // g_iterations and g_render_frames
std::atomic<uint32_t> g_render_thread{0};

thread_local bool t_render = false;    // this is the render loop's thread
thread_local bool t_render_checked = false;
thread_local int t_in_wait = 0;        // inside sub_822B06B8
thread_local bool t_in_execute = false;
thread_local int64_t t_spin_end = 0;   // the last sub_826EDE50 turn's end (outside sub_822B06B8)
// The render thread's span since its last drawn frame's execution ended.
struct Span {
  int64_t start = 0;           // that execution's end (QPC)
  uint64_t start_cycles = 0;
  int64_t idle = 0;            // loop iterations that executed nothing
  int64_t wait = 0;            // waits for the GPU outside executions, not in idle iterations
  int64_t skip = 0;            // executions that did not swap
  uint32_t idle_iterations = 0, skips = 0;
};
thread_local Span t_span;
thread_local int64_t t_iteration_wait = 0;  // waits of the current loop iteration, outside executions
thread_local bool t_iteration_executed = false;
thread_local RenderFrame t_frame;           // the execution under way
thread_local uint64_t t_exec_cycles = 0;
thread_local int64_t t_exec_wait = 0;

void AddWait(int64_t ticks) {
  if (t_in_execute) {
    t_exec_wait += ticks;
  } else {
    t_iteration_wait += ticks;
  }
}

// ---- The GPU thread's rows ----
struct PendingRow {
  uint64_t frame;
  uint32_t render_frame;
  bool paired;
  int64_t swap;
};
std::deque<PendingRow> g_pending;  // GPU thread only
std::FILE* g_csv = nullptr;
bool g_csv_opened = false;
uint64_t g_last_row_iteration = 0;
bool g_samples_started = false;
uint64_t g_frames_seen = 0;
int64_t g_first_frame_qpc = 0;

void WriteRow(const PendingRow& p) {
  RenderFrame r;
  Iteration it;
  bool have_render = false, have_iteration = false;
  {
    std::lock_guard lock(g_mutex);
    if (p.paired) {
      const RenderFrame& slot = g_render_frames[p.render_frame % kRenderSlots];
      if (slot.complete && slot.render_frame == p.render_frame) {
        r = slot;
        have_render = true;
      }
    }
    if (have_render && r.game_iteration) {
      const Iteration& slot = g_iterations[r.game_iteration % kIterationSlots];
      if (slot.index == r.game_iteration) {
        it = slot;
        have_iteration = true;
      }
    }
  }
  std::string row = fmt::format("{},{},{:.3f}", p.frame,
                                have_render ? int64_t(r.render_frame) : int64_t(-1), Ms(p.swap));
  if (have_render) {
    row += fmt::format(",{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f},{},{},{:.3f},{:.3f},{},{},{}",
                       r.other ? 0.0 : Ms(r.pre_start), Ms(r.exec_start), Ms(r.exec_end),
                       r.pre_idle_ms, r.pre_wait_ms, r.pre_skip_ms, r.pre_cpu_ms,
                       r.idle_iterations, r.skips, r.exec_cpu_ms, r.exec_wait_ms, int(r.other),
                       r.present == 0x80000000u ? 0 : r.present, int(r.present_kept));
  } else {
    row += ",,,,,,,,,,,,,,";
  }
  if (have_iteration) {
    const uint64_t since = g_last_row_iteration && it.index > g_last_row_iteration
                               ? it.index - g_last_row_iteration
                               : 0;
    g_last_row_iteration = it.index;
    row += fmt::format(",{},{},{:.3f},{:.3f},{:.3f},{:.3f},{:.3f}", it.index, since,
                       Ms(it.work_start), Ms(it.end), it.wait_before_ms, it.work_ms, it.cpu_ms);
  } else {
    row += ",,,,,,,";
  }
  std::fprintf(g_csv, "%s\n", row.c_str());
}

// FM4_DEBUG_SLOW_SAMPLES=<file>[@<seconds>,<duration>]: from the benchmark's measured window, or
// <seconds> after the first frame for <duration> seconds; <file>@scene:<hex id>,<duration>: from the
// moment the UI goes to that scene (scene:CF, the race results, then CONTINUE).
void MaybeStartSamples(int64_t now) {
  // An F9 with the step probe on: the game, render and GPU threads for the profile's length.
  if (const int64_t ms = g_step_request_ms.exchange(0, std::memory_order_relaxed); ms > 0) {
    const uint32_t game = g_game_thread.load(std::memory_order_relaxed);
    const uint32_t render = g_render_thread.load(std::memory_order_relaxed);
    if (!game || !render) {
      REXLOG_WARN("[probe] no stack samples: the game's loop has not run yet");
      return;
    }
    const std::string path = fmt::format("{}-samples-{}.txt", g_step_base, ++g_step_dumps);
    fm4::gpu::StartStackDump(path, double(ms) / 1000.0,
                             {{game, "game"}, {render, "render"}, {GetCurrentThreadId(), "gpu"}});
    return;
  }
  if (!g_samples_spec || g_samples_started) return;
  std::string spec = g_samples_spec;
  double at = -1.0, duration = 0.0;
  unsigned scene = 0;
  bool by_scene = false;
  if (const size_t sep = spec.rfind('@'); sep != std::string::npos) {
    by_scene = std::sscanf(spec.c_str() + sep + 1, "scene:%x,%lf", &scene, &duration) == 2;
    if (!by_scene && std::sscanf(spec.c_str() + sep + 1, "%lf,%lf", &at, &duration) != 2) at = -1.0;
    spec.resize(sep);
  }
  if (by_scene) {
    if (fm4::stutter::CurrentScene() != scene) return;
  } else if (at >= 0.0) {
    if (Ms(now - g_first_frame_qpc) < at * 1000.0) return;
  } else {
    if (!fm4::benchmark::Recording()) return;
    // Done (and written) before the window ends: the game quits right after it.
    duration = std::max(1.0, double(REXCVAR_GET(fm4_benchmark_seconds)) - 4.0);
  }
  const uint32_t game = g_game_thread.load(std::memory_order_relaxed);
  const uint32_t render = g_render_thread.load(std::memory_order_relaxed);
  if (!game || !render) return;
  g_samples_started = true;
  fm4::gpu::StartStackDump(spec, duration,
                           {{game, "game"}, {render, "render"}, {GetCurrentThreadId(), "gpu"}});
}

}  // namespace

namespace fm4::game::probe {

void GameIteration(int64_t previous_end, int64_t work_start, int64_t end, double cpu_ms) {
  if (!g_enabled || !work_start) return;
  g_game_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
  const uint64_t index = g_iteration_count.load(std::memory_order_relaxed) + 1;
  {
    std::lock_guard lock(g_mutex);
    Iteration& it = g_iterations[index % kIterationSlots];
    it.index = index;
    it.work_start = work_start;
    it.end = end;
    it.wait_before_ms = previous_end ? Ms(work_start - previous_end) : 0.0;
    it.work_ms = Ms(end - work_start);
    it.cpu_ms = cpu_ms;
  }
  g_iteration_count.store(index, std::memory_order_release);
}

void ExecuteBegin(uint32_t render_frame) {
  if (!g_enabled) return;
  const int64_t now = QpcNow();
  if (t_render) {
    // The waits of this loop iteration so far belong to the span before the frame.
    t_span.wait += t_iteration_wait;
    t_iteration_wait = 0;
    t_iteration_executed = true;
  }
  t_frame = RenderFrame{};
  t_frame.render_frame = render_frame;
  t_frame.other = !t_render;
  t_frame.exec_start = now;
  t_frame.game_iteration = g_iteration_count.load(std::memory_order_acquire);
  t_exec_cycles = ThreadCycles();
  t_exec_wait = 0;
  t_in_execute = true;
}

void Present(uint32_t interval, bool kept_for_iteration) {
  if (!g_enabled || !t_in_execute) return;
  t_frame.present = interval;
  t_frame.present_kept = kept_for_iteration;
}

void ExecuteEnd(bool drawn) {
  if (!g_enabled || !t_in_execute) return;
  t_in_execute = false;
  const int64_t now = QpcNow();
  const uint64_t cycles = ThreadCycles();
  if (!drawn) {
    // A skipped frame: its time and waits are the next drawn frame's span.
    t_span.skip += now - t_frame.exec_start;
    t_span.wait += t_exec_wait;
    ++t_span.skips;
    return;
  }
  RenderFrame& f = t_frame;
  f.exec_end = now;
  f.exec_cpu_ms = CyclesToMs(cycles - t_exec_cycles);
  f.exec_wait_ms = Ms(t_exec_wait);
  f.complete = true;
  if (f.other) {
    std::lock_guard lock(g_mutex);
    g_render_frames[f.render_frame % kRenderSlots] = f;
    return;
  }
  f.pre_start = t_span.start;
  f.pre_idle_ms = Ms(t_span.idle);
  f.pre_wait_ms = Ms(t_span.wait);
  f.pre_skip_ms = Ms(t_span.skip);
  f.pre_cpu_ms = t_span.start_cycles ? CyclesToMs(t_exec_cycles - t_span.start_cycles) : 0.0;
  f.idle_iterations = t_span.idle_iterations;
  f.skips = t_span.skips;
  f.complete = true;
  {
    std::lock_guard lock(g_mutex);
    g_render_frames[f.render_frame % kRenderSlots] = f;
  }
  t_span = Span{};
  t_span.start = now;
  t_span.start_cycles = cycles;
}

void GpuFrame(uint64_t frame) {
  if (!g_enabled) return;
  const int64_t now = QpcNow();
  if (!g_frames_seen++) g_first_frame_qpc = now;
  MaybeStartSamples(now);
  if (!g_csv_path) return;
  if (!g_csv_opened) {
    g_csv_opened = true;
    g_csv = std::fopen(g_csv_path, "w");
    if (g_csv) {
      std::fprintf(g_csv,
                   "frame,render_frame,swap_ms,rt_pre_start_ms,rt_exec_start_ms,rt_exec_end_ms,"
                   "rt_pre_idle_ms,rt_pre_wait_ms,rt_pre_skip_ms,rt_pre_cpu_ms,rt_idle_iterations,"
                   "rt_skips,rt_exec_cpu_ms,rt_exec_wait_ms,rt_other,rt_present_interval,"
                   "rt_present_kept,gt_iteration,gt_iterations,"
                   "gt_work_start_ms,gt_end_ms,gt_wait_before_ms,gt_work_ms,gt_cpu_ms\n");
      REXLOG_INFO("[probe] the game's threads per frame into {}", g_csv_path);
    }
  }
  if (!g_csv) return;
  PendingRow p{frame, 0, false, now};
  p.paired = fm4::aspect::GpuRenderFrame(&p.render_frame);
  g_pending.push_back(p);
  // A render frame's execution can end after the GPU thread passed its swap: rows wait 4 frames.
  while (g_pending.size() > 4) {
    WriteRow(g_pending.front());
    g_pending.pop_front();
  }
  if (frame % 600 == 0) std::fflush(g_csv);
}

#if !defined(_WIN32)
namespace {
// The Steam Deck's own clocks and power, ten times a second, into `path`: the APU's gpu_metrics
// table (amdgpu, format 2.x, readable as the user; the offsets are v2.2-v2.4's), with this file's
// clock for the frame CSVs' rows and the wall clock for the log's lines. Reading only.
void ClockSampler(std::string path) {
  const int metrics = open("/sys/class/drm/card0/device/gpu_metrics", O_RDONLY);
  if (metrics < 0) {
    REXLOG_INFO("[probe] no gpu_metrics here: the clocks are not sampled");
    return;
  }
  std::FILE* out = std::fopen(path.c_str(), "w");
  if (!out) {
    close(metrics);
    return;
  }
  REXLOG_INFO("[probe] the APU's clocks and power ten times a second into {}", path);
  std::fprintf(out, "qpc_ms,unix_ms,socket_mw,cpu_mw,soc_mw,gfx_mw,avg_gfxclk,cur_gfxclk,gfx_activity,throttle,"
                    "core0,core1,core2,core3,ac\n");
  const auto u16 = [](const uint8_t* b, size_t at) { return unsigned(b[at] | b[at + 1] << 8); };
  auto next = std::chrono::steady_clock::now();
  int ac = -1;
  for (uint32_t n = 0;; ++n) {
    uint8_t b[160] = {};
    const ssize_t got = pread(metrics, b, sizeof(b), 0);
    if (got >= 112 && b[2] == 2) {
      if (n % 10 == 0) {
        ac = -1;
        if (std::FILE* f = std::fopen("/sys/class/power_supply/ACAD/online", "r")) {
          if (std::fscanf(f, "%d", &ac) != 1) ac = -1;
          std::fclose(f);
        }
      }
      const int64_t unix_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  std::chrono::system_clock::now().time_since_epoch())
                                  .count();
      const unsigned throttle = u16(b, 108) | u16(b, 110) << 16;
      std::fprintf(out, "%.1f,%lld,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%d\n", Ms(QpcNow()), (long long)unix_ms,
                   u16(b, 40), u16(b, 42), u16(b, 44), u16(b, 46), u16(b, 64), u16(b, 76), u16(b, 28), throttle,
                   u16(b, 88), u16(b, 90), u16(b, 92), u16(b, 94), ac);
      if (n % 10 == 9) std::fflush(out);
    }
    next += std::chrono::milliseconds(100);
    const auto now = std::chrono::steady_clock::now();
    if (next < now) next = now;
    std::this_thread::sleep_until(next);
  }
}
}  // namespace
#endif

void LogTo(const std::string& base) {
  static std::string csv;
  if (!g_csv_path) {
    csv = base + "-game.csv";
    g_csv_path = csv.c_str();
    g_enabled = true;
  }
#if !defined(_WIN32)
  std::thread(ClockSampler, base + "-clocks.csv").detach();
#endif
}

void InstallStepProbe(const std::string& base) {
  if (!REXCVAR_GET(fm4_debug_step_probe)) return;
  static std::string csv;
  if (!g_csv_path) {
    csv = base + "-game.csv";
    g_csv_path = csv.c_str();
  }
  g_step_base = base;
  g_enabled = true;
  REXLOG_INFO("[probe] step probe: every frame's game-thread times into {}; each F9 also samples the game, "
              "render and GPU threads' stacks into {}-samples-<n>.txt",
              g_csv_path, base);
}

void ProfileStarted(double seconds) {
  if (g_step_base.empty()) return;
  g_step_request_ms.store(int64_t(seconds * 1000.0), std::memory_order_relaxed);
}

}  // namespace fm4::game::probe
#else
namespace fm4::game::probe {
void GameIteration(int64_t, int64_t, int64_t, double) {}
void ExecuteBegin(uint32_t) {}
void ExecuteEnd(bool) {}
void Present(uint32_t, bool) {}
void GpuFrame(uint64_t) {}
void LogTo(const std::string&) {}
void InstallStepProbe(const std::string&) {}
void ProfileStarted(double) {}
}  // namespace fm4::game::probe
#endif

// The render loop's iteration: one that executed no frame was the render thread waiting for the
// game loop (its Sleep(0) turn included). render_wait.cpp counts the wait from its start and sleeps
// after an iteration that found nothing queued (included in the iteration's time here).
REX_HOOK_RAW(sub_822DADD8) {
  fm4::game::render_wait::PassStart(ctx.r3.u32);
#if FM4EVER_DEV_TOOLS
  if (g_enabled && !t_render_checked) {
    // The render loop's thread: the first to run it.
    t_render_checked = true;
    uint32_t none = 0;
    const uint32_t self = GetCurrentThreadId();
    t_render = g_render_thread.compare_exchange_strong(none, self) || none == self;
  }
  if (g_enabled && t_render) {
    const int64_t start = QpcNow();
    t_iteration_executed = false;
    t_iteration_wait = 0;
    __imp__sub_822DADD8(ctx, base);
    fm4::game::render_wait::PassEnd(base);
    if (!t_iteration_executed) {
      t_span.idle += QpcNow() - start;
      ++t_span.idle_iterations;
    } else {
      t_span.wait += t_iteration_wait;  // after the execution: the next frame's span
    }
    t_iteration_wait = 0;
    return;
  }
#endif
  __imp__sub_822DADD8(ctx, base);
  fm4::game::render_wait::PassEnd(base);
}

// D3D's wait for the GPU (the render thread's wait for the GPU command thread).
REX_HOOK_RAW(sub_822B06B8) {
  fm4::game::render_wait::GpuWaitStart(uint32_t(ctx.lr));
#if FM4EVER_DEV_TOOLS
  if (g_enabled && t_render) {
    const int64_t start = QpcNow();
    ++t_in_wait;
    __imp__sub_822B06B8(ctx, base);
    --t_in_wait;
    AddWait(QpcNow() - start);
    fm4::game::render_wait::GpuWaitEnd();
    return;
  }
#endif
  __imp__sub_822B06B8(ctx, base);
  fm4::game::render_wait::GpuWaitEnd();
}

// A turn of the spin called outside sub_822B06B8 (the swap's own waits): consecutive turns count
// as one wait, the gaps between them included. render_wait.cpp sleeps before a turn until the GPU
// side writes again.
REX_HOOK_RAW(sub_826EDE50) {
#if FM4EVER_DEV_TOOLS
  if (g_enabled && t_render && !t_in_wait) {
    const int64_t start = QpcNow();
    fm4::game::render_wait::BeforeGpuTurn(ctx, base);
    __imp__sub_826EDE50(ctx, base);
    fm4::game::render_wait::AfterGpuTurn();
    const int64_t end = QpcNow();
    // The gap since the last turn's end, when the turns follow each other (within 20 us).
    const int64_t gap = t_spin_end && start - t_spin_end < int64_t(0.02 / QpcMsPerTick())
                            ? start - t_spin_end
                            : 0;
    AddWait(end - start + gap);
    t_spin_end = end;
    return;
  }
#endif
  fm4::game::render_wait::BeforeGpuTurn(ctx, base);
  __imp__sub_826EDE50(ctx, base);
  fm4::game::render_wait::AfterGpuTurn();
}
