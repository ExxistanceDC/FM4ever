// The game's render thread sleeps while it
// waits instead of spinning (render_wait.h).
//
// The waits (default.xex 0.0.4.8, FM4ever's own reading of the recompiled code):
//
// 1. The render loop's idle pass. CRenderThread's body (sub_822A91E8) calls sub_822DADD8 while the
//    byte at 0x8255DE54 is set (0x822A922C). Each pass does its per-pass work (the request list at
//    rt+4, the deferred releases sub_823A1E28, the gamma fade sub_822A7308, ...), then compares the
//    deferred queue's frame counter (rt+0x9A8 = r26, `addi r26, r31, 0x9A8` at 0x822DAFA8;
//    sub_829494A8 returns its +0x78) with the last executed frame rt+0x934 (`cmplw cr6, r22, r11` /
//    `ble 0x822DB4A4` at 0x822DB1D4-0x822DB1D8). Not greater: the idle path calls Sleep(0) -
//    sub_8238C278(0, 1) at 0x822DB4C0 (KeDelayExecutionThread, alertable, 0 ms), which returns at
//    once. Greater: AcquireFrame (sub_822C0370 at 0x822DB318, or 0x822DB418 when it skips) pops the
//    queue's FIFO (its count +0x20), and with nothing in it (`beq 0x822DB400` / `beq 0x822DB458`)
//    the pass ends without a frame. Measured, that second way is the usual one: the index an
//    execution leaves in rt+0x934 stays below the counter, so after the first frames the pass
//    reaches the FIFO and finds it empty (menus with VSYNC ON: ~140 such passes a frame, ~5 ms);
//    the Sleep(0) runs only while the game starts. Either way the loop runs the next pass at once:
//    the pass is the wait, and it spins.
//    Who changes what the pass tests:
//      - the queue's counter +0x78 and its FIFO: SubmitFrame sub_82379A00 (the game thread), the
//        push at 0x82379D28 and `stw r11, 120(r10)` at 0x82379AD8 (a frame with no commands) and
//        0x82379D98 (after the push), both under the queue's lock +0x40;
//      - the request list rt+4 (messages 1-3, read under rt+0x824 from 0x822DAFCC):
//        sub_82451188 / sub_824511E8 / sub_82451248; rt+0x820 and the list rt+0x10: sub_8245E3E0;
//      - rt+0xAFC (a reset request, 0x822DAED0): sub_82439368; rt+0xBEA (the argument at 0x822DAF94):
//        sub_824399A0; rt+0xB00: sub_82448F50.
//    After a pass that found nothing (the Sleep(0) hook at lr 0x822DB4C8, or the end of a pass whose
//    AcquireFrame came back empty) the thread sleeps until one of those writers runs - their hooks
//    below notify after the original - counted from the pass's start, so a frame queued after the
//    pass tested is never slept through. Then the next pass runs as before: every test and every
//    write of the pass is the original's, only fewer passes run while nothing changed. Not when the
//    pass drew on its own (r21, the screen at rt+0xB6C set: sub_82442660 / sub_82458628 run every
//    pass, 0x822DB16C), which keeps the original pacing.
//    The per-pass work that then runs less often: the gamma fade (sub_822A7308: the ramp from the
//    time since the fade began; each executed frame's pass still computes it right before the
//    frame and its swap, sub_8237F598 reading the ramp's dirty bit at 0x8237F97C), and the deferred
//    releases (each pass counts every pending release down by one; the releases then come a few
//    frames later instead of a few passes).
//
// 2. D3D's wait for the GPU. sub_822B06B8 (r3 = the device, r4 = the fence) loops while the fence
//    the GPU wrote back ([[device+0x2B10]], the write-back block) is short of r4, measured from the
//    last issued fence device+0x2B1C (0x822B0758-0x822B0770), calling the poll turn sub_826EDE50
//    (0x822B0748) between tests. The turn (r3 = a wait record, [r3] = the device) spins
//    4 x 8 db16cyc, checks the device's hang flag (+0x2B3D bit 2) and keeps the time of the last
//    progress for the GPU-hang timeout (sub_826FD9E8 past [0x82D74F70]); it returns 1 to go on.
//    Its other callers test other GPU-written words the same way:
//      0x822ACC50 (sub_822ACBB8)  the write-back fence [[device+0x2B10]] changing
//      0x822DA818 (sub_822DA7B8)  [[device+0x2B10]+0x3C], the ring's read pointer write-back
//      0x8234D5BC (sub_8234D568)  [[device+0x2B10]+4], the word the vblank handler clears
//      0x8237FCA0 (sub_8237F598)  device+0x4238 - device+0x4240 < 15, the swap counters the
//                                 interrupt callback advances
//      0x826F2B14, 0x826F3060     [[slot+0x10]] / [[slot+0x14]] reaching the slot's value
//    Every one of those words is written by the SDK's command processor (EVENT_WRITE_SHD,
//    MEM_WRITE, COND_WRITE, REG_TO_MEM, the scratch registers, the read pointer write-back) or by the
//    guest's interrupt callback (dispatched by the SDK's GraphicsSystem), and the SDK notifies
//    rex::graphics::GpuWrites() after each of those (SDK patch 93). The hook sleeps before a turn
//    until the next such write since the caller's last test, then runs the turn as before.
//
// Both sleeps have a safety timeout (a high-resolution timer, 25 ms): a write nobody notified can
// delay a pass or a turn by at most that, never hang it. The development build counts the timeouts
// and, of them, those that found a word the wait reads changed: "late" when the writer's
// notification followed within 2 ms (the timer fired between its write and its notification),
// "missed" when none came (a writer that does not notify), logging the first of those.
#include "game/render_wait.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include "app/win32_shim.h"
#endif

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <string>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/graphics/gpu_writes.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/thread/wake_counter.h>

#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_STRING(fm4_debug_render_spin, "wait", "FM4",
                      "Test: the game's render thread while it waits - wait (sleeps until "
                      "what it waits for may have changed) or spin (as the game does: its "
                      "idle loop and its wait for the GPU poll without sleeping)");
#endif

REX_EXTERN(__imp__sub_8238C278);
REX_EXTERN(__imp__sub_822C0370);
REX_EXTERN(__imp__sub_82379A00);
REX_EXTERN(__imp__sub_82451188);
REX_EXTERN(__imp__sub_824511E8);
REX_EXTERN(__imp__sub_82451248);
REX_EXTERN(__imp__sub_8245E3E0);
REX_EXTERN(__imp__sub_82439368);
REX_EXTERN(__imp__sub_824399A0);
REX_EXTERN(__imp__sub_82448F50);

namespace {

using namespace std::chrono_literals;

constexpr uint32_t kIdleSleepReturn = 0x822DB4C8;  // the bl sub_8238C278 at 0x822DB4C0
constexpr uint32_t kAcquireReturn = 0x822DB31C;    // the bl sub_822C0370 at 0x822DB318
constexpr uint32_t kAcquireSkipReturn = 0x822DB41C;  // and at 0x822DB418 (skip mode)
constexpr uint32_t kQueueOffset = 0x9A8;           // rt+0x9A8, the deferred queue (r26)
// Safety timeouts: longer than a 60 Hz frame, so that a wait for the next frame or vblank (the
// usual long ones) ends by its notification.
constexpr auto kIdleTimeout = 25ms;
constexpr auto kGpuTimeout = 25ms;

// Woken by the writers of what the idle pass tests (the hooks at the end of this file).
rex::thread::WakeCounter g_render_work;

// 1 = wait, 0 = spin (the original); resolved on first use.
std::atomic<int> g_mode{-1};
bool Waiting() {
  int mode = g_mode.load(std::memory_order_relaxed);
  if (mode < 0) {
    mode = 1;
#if FM4EVER_DEV_TOOLS
    const std::string& setting = REXCVAR_GET(fm4_debug_render_spin);
    if (setting == "spin") {
      mode = 0;
    } else if (setting != "wait") {
      REXLOG_WARN("[render-wait] fm4_debug_render_spin = '{}' is not wait / spin; waiting", setting);
    }
    REXLOG_INFO("[render-wait] the render thread's waits: {}", mode ? "sleep (wait)" : "spin");
#endif
    g_mode.store(mode, std::memory_order_relaxed);
  }
  return mode == 1;
}

thread_local uint32_t t_render_thread = 0;  // this thread's render loop object (0: not the loop)
thread_local uint32_t t_pass_seen = 0;      // g_render_work's count at the pass's start
thread_local bool t_pass_empty = false;     // the pass's AcquireFrame found the FIFO empty
thread_local uint32_t t_gpu_seen = 0;       // GpuWrites' count before the caller's last test

// The frame's waits (every build; render_wait::FrameWaits). The swap (sub_8237F598) waits for the
// previous swap's fence (its call of sub_822B06B8 returns to 0x8237FC80) or, in its other mode, polls the swap
// counters directly (the turn's call returns to 0x8237FCA4).
constexpr uint32_t kSwapFenceReturn = 0x8237FC80;
constexpr uint32_t kSwapPollReturn = 0x8237FCA4;
int64_t FrameQpc() {
  LARGE_INTEGER v;
  QueryPerformanceCounter(&v);
  return v.QuadPart;
}
double FrameQpcMs(int64_t ticks) {
  static const double per_ms = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return double(f.QuadPart) / 1000.0;
  }();
  return double(ticks) / per_ms;
}
thread_local int64_t t_frame_swap = 0, t_frame_fence = 0, t_frame_poll = 0;  // QPC ticks in this frame
thread_local int64_t t_fence_wait_start = 0;  // in sub_822B06B8 since (0: not in it)
thread_local bool t_fence_wait_swap = false;  // that wait is the swap's
thread_local int64_t t_poll_turn_start = 0;   // a direct poll turn since (0: none)
thread_local bool t_poll_turn_swap = false;

#if FM4EVER_DEV_TOOLS
constexpr uint32_t kQueueFrames = 0x78;    // the deferred queue's frame counter (sub_829494A8)
constexpr uint32_t kLastExecuted = 0x934;  // rt+0x934, the last executed frame
constexpr uint32_t kWriteBack = 0x2B10;    // device+0x2B10: the write-back block

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

// A timeout that found a word the wait reads changed is "late" when its writer's notification
// follows within kLateWindow (the timer fired between the write and the notification, e.g. inside
// the interrupt callback), else "missed" (a writer that does not notify).
struct Counts {
  std::atomic<uint64_t> idle_passes{0}, empty_passes{0};  // Sleep(0) passes; empty AcquireFrames
  std::atomic<uint64_t> idle_waits{0}, idle_timeouts{0}, idle_late{0}, idle_missed{0};
  std::atomic<uint64_t> gpu_turns{0}, gpu_waits{0}, gpu_timeouts{0}, gpu_late{0}, gpu_missed{0};
};
Counts g_counts;
constexpr auto kLateWindow = 2ms;

// Time in D3D's GPU waits by where they were called from (both modes): sub_822B06B8's caller, or
// the poll turn's caller for the loops that call it directly.
struct Site {
  std::atomic<uint32_t> address{0};
  std::atomic<uint64_t> waits{0}, ticks{0};
};
std::array<Site, 24> g_sites;
void AddSite(uint32_t address, int64_t ticks) {
  for (Site& s : g_sites) {
    uint32_t a = s.address.load(std::memory_order_relaxed);
    if (!a && s.address.compare_exchange_strong(a, address)) a = address;
    if (a == address) {
      s.waits.fetch_add(1, std::memory_order_relaxed);
      s.ticks.fetch_add(uint64_t(ticks), std::memory_order_relaxed);
      return;
    }
  }
}
int64_t Qpc() {
  LARGE_INTEGER v;
  QueryPerformanceCounter(&v);
  return v.QuadPart;
}
double QpcMs(int64_t ticks) {
  static const double per_ms = [] {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return double(f.QuadPart) / 1000.0;
  }();
  return double(ticks) / per_ms;
}
thread_local uint32_t t_wait_caller = 0;  // sub_822B06B8's caller while in it
thread_local int64_t t_wait_start = 0;
thread_local uint32_t t_turn_caller = 0;  // the direct poll loop being timed (0 none)
thread_local int64_t t_turn_start = 0, t_turn_end = 0;

// The words the idle pass branches on (render thread object rt).
struct IdleWords {
  uint32_t frames, queued, executed, requests, screen;
  uint8_t screen_on, reset, extra, flag;
  bool operator==(const IdleWords&) const = default;
};
IdleWords ReadIdleWords(const uint8_t* base, uint32_t rt) {
  IdleWords w{};
  w.frames = Load32(base, rt + kQueueOffset + kQueueFrames);
  w.queued = Load32(base, rt + kQueueOffset + 0x20);  // the FIFO's count (AcquireFrame)
  w.executed = Load32(base, rt + kLastExecuted);
  w.requests = Load32(base, rt + 8);       // the request list's count (0x822DAFCC)
  w.screen = Load32(base, rt + 0xB6C);     // the screen drawn by the pass (0x822DB140)
  w.screen_on = w.screen ? base[w.screen + 4] : 0;
  w.reset = base[rt + 0xAFC];
  w.extra = base[rt + 0xB00];
  w.flag = base[rt + 0x820];
  return w;
}

// The GPU-written words the poll's callers test (see the list above).
std::array<uint32_t, 6> ReadGpuWords(const PPCContext& ctx, const uint8_t* base) {
  std::array<uint32_t, 6> w{};
  const uint32_t device = Load32(base, ctx.r3.u32);
  if (!device) return w;
  if (const uint32_t block = Load32(base, device + kWriteBack)) {
    w[0] = Load32(base, block);
    w[1] = Load32(base, block + 4);
    w[2] = Load32(base, block + 0x3C);
  }
  w[3] = Load32(base, device + 0x4238);
  w[4] = Load32(base, device + 0x4240);
  if (ctx.lr == 0x826F2B18) {
    w[5] = Load32(base, Load32(base, ctx.r31.u32 + 0x10));
  } else if (ctx.lr == 0x826F3064) {
    w[5] = Load32(base, Load32(base, ctx.r30.u32 + 0x14));
  }
  return w;
}

void MaybeReport() {
  static std::atomic<int64_t> last{0};
  const int64_t now = GetTickCount64();
  int64_t then = last.load(std::memory_order_relaxed);
  if (!then) {
    last.compare_exchange_strong(then, now);
    return;
  }
  if (now - then < 10000 || !last.compare_exchange_strong(then, now)) return;
  static Counts reported_at;  // the totals at the last report (this thread only)
  auto delta = [](std::atomic<uint64_t>& total, std::atomic<uint64_t>& at) {
    const uint64_t t = total.load(std::memory_order_relaxed);
    const uint64_t d = t - at.load(std::memory_order_relaxed);
    at.store(t, std::memory_order_relaxed);
    return d;
  };
  Counts& c = g_counts;
  Counts& r = reported_at;
  const double s = double(now - then) / 1000.0;
  const uint64_t passes = delta(c.idle_passes, r.idle_passes) + delta(c.empty_passes, r.empty_passes);
  const uint64_t turns = delta(c.gpu_turns, r.gpu_turns);
  REXLOG_INFO("[render-wait] {:.1f} s, {}: idle passes {:.0f}/s, {} slept ({} timeouts, {} late, "
              "{} missed); GPU poll turns {:.0f}/s, {} slept ({} timeouts, {} late, {} missed); totals: "
              "timeouts {} + {}, late {} + {}, missed {} + {}",
              s, Waiting() ? "wait" : "spin", double(passes) / s, delta(c.idle_waits, r.idle_waits),
              delta(c.idle_timeouts, r.idle_timeouts), delta(c.idle_late, r.idle_late),
              delta(c.idle_missed, r.idle_missed), double(turns) / s, delta(c.gpu_waits, r.gpu_waits),
              delta(c.gpu_timeouts, r.gpu_timeouts), delta(c.gpu_late, r.gpu_late),
              delta(c.gpu_missed, r.gpu_missed), c.idle_timeouts.load(), c.gpu_timeouts.load(),
              c.idle_late.load(), c.gpu_late.load(), c.idle_missed.load(), c.gpu_missed.load());
  static std::array<uint64_t, 24> waits_at{}, ticks_at{};
  std::string sites;
  for (size_t i = 0; i < g_sites.size(); ++i) {
    const uint32_t a = g_sites[i].address.load(std::memory_order_relaxed);
    if (!a) continue;
    const uint64_t w = g_sites[i].waits.load(std::memory_order_relaxed);
    const uint64_t t = g_sites[i].ticks.load(std::memory_order_relaxed);
    if (w != waits_at[i]) {
      sites += fmt::format("{}{:08X} {:.1f}/s {:.2f} ms/s", sites.empty() ? "" : ", ", a,
                           double(w - waits_at[i]) / s, QpcMs(int64_t(t - ticks_at[i])) / s);
    }
    waits_at[i] = w;
    ticks_at[i] = t;
  }
  if (!sites.empty()) REXLOG_INFO("[render-wait]   GPU waits by caller: {}", sites);
}

// After a timeout that found a change: true when the writer's notification follows (late), false
// when none comes (missed).
bool NotifiedLate(rex::thread::WakeCounter& counter, uint32_t seen) {
  return counter.Wait(seen, kLateWindow);
}
#endif

// After a pass that found nothing to do (render thread object rt): sleep until a writer of what
// the next pass tests has run since this pass started.
void IdleWait(uint32_t rt, uint8_t* base) {
  if (!t_render_thread || rt != t_render_thread) return;
#if FM4EVER_DEV_TOOLS
  const IdleWords before = ReadIdleWords(base, rt);
  g_counts.idle_waits.fetch_add(1, std::memory_order_relaxed);
  if (!g_render_work.Wait(t_pass_seen, kIdleTimeout)) {
    g_counts.idle_timeouts.fetch_add(1, std::memory_order_relaxed);
    const IdleWords after = ReadIdleWords(base, rt);
    if (after == before) return;
    if (NotifiedLate(g_render_work, t_pass_seen)) {
      g_counts.idle_late.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    if (g_counts.idle_missed.fetch_add(1, std::memory_order_relaxed) < 40) {
      REXLOG_INFO("[render-wait] idle wait timed out with a change and no notification: frames "
                  "{}->{} queued {}->{} executed {}->{} requests {}->{} screen {:08X}/{}->{:08X}/{} "
                  "reset {}->{} +B00 {}->{} +820 {}->{}",
                  before.frames, after.frames, before.queued, after.queued, before.executed,
                  after.executed, before.requests,
                  after.requests, before.screen, before.screen_on, after.screen, after.screen_on,
                  before.reset, after.reset, before.extra, after.extra, before.flag, after.flag);
    }
  }
#else
  (void)base;
  g_render_work.Wait(t_pass_seen, kIdleTimeout);
#endif
}

// A writer of what the idle pass tests has run.
void RenderWork() { g_render_work.Notify(); }

}  // namespace

namespace fm4::game::render_wait {

void PassStart(uint32_t render_thread) {
  t_render_thread = render_thread;
  t_pass_seen = g_render_work.count();
  t_pass_empty = false;
#if FM4EVER_DEV_TOOLS
  MaybeReport();
#endif
}

void PassEnd(uint8_t* base) {
  if (!t_pass_empty) return;
  t_pass_empty = false;
  if (Waiting()) IdleWait(t_render_thread, base);
}

void GpuWaitStart(uint32_t caller) {
  t_gpu_seen = rex::graphics::GpuWrites().count();
  t_fence_wait_start = FrameQpc();
  t_fence_wait_swap = caller == kSwapFenceReturn;
#if FM4EVER_DEV_TOOLS
  t_wait_caller = caller;
  t_wait_start = t_fence_wait_start;
#endif
}

void GpuWaitEnd() {
  if (t_fence_wait_start) {
    const int64_t now = FrameQpc();
    (t_fence_wait_swap ? t_frame_swap : t_frame_fence) += now - t_fence_wait_start;
    t_fence_wait_start = 0;
  }
#if FM4EVER_DEV_TOOLS
  if (t_wait_caller) AddSite(t_wait_caller, Qpc() - t_wait_start);
  t_wait_caller = 0;
#endif
}

void FrameWaitsBegin() { t_frame_swap = t_frame_fence = t_frame_poll = 0; }

FrameWaits FrameWaitsTake() {
  FrameWaits w;
  w.swap_ms = FrameQpcMs(t_frame_swap);
  w.fence_ms = FrameQpcMs(t_frame_fence);
  w.poll_ms = FrameQpcMs(t_frame_poll);
  return w;
}

void BeforeGpuTurn(PPCContext& ctx, uint8_t* base) {
  // A turn of a direct poll loop (not inside sub_822B06B8, which times itself): timed for the frame's waits.
  if (!t_fence_wait_start) {
    t_poll_turn_start = FrameQpc();
    t_poll_turn_swap = uint32_t(ctx.lr) == kSwapPollReturn;
  }
#if FM4EVER_DEV_TOOLS
  g_counts.gpu_turns.fetch_add(1, std::memory_order_relaxed);
  if (!t_wait_caller) {
    // A poll loop of its own: consecutive turns from one caller are one wait.
    const int64_t now = Qpc();
    const uint32_t caller = uint32_t(ctx.lr);
    if (caller != t_turn_caller || QpcMs(now - t_turn_end) > 0.05) {
      if (t_turn_caller) AddSite(t_turn_caller, t_turn_end - t_turn_start);
      t_turn_caller = caller;
      t_turn_start = now;
    }
  }
#endif
  if (!Waiting()) return;
  auto& writes = rex::graphics::GpuWrites();
  // A write since the caller's last test (or no test seen yet on this thread): test again first.
  if (writes.count() != t_gpu_seen) return;
#if FM4EVER_DEV_TOOLS
  const auto before = ReadGpuWords(ctx, base);
  g_counts.gpu_waits.fetch_add(1, std::memory_order_relaxed);
  if (!writes.Wait(t_gpu_seen, kGpuTimeout)) {
    g_counts.gpu_timeouts.fetch_add(1, std::memory_order_relaxed);
    const auto after = ReadGpuWords(ctx, base);
    if (after != before) {
      if (NotifiedLate(writes, t_gpu_seen)) {
        g_counts.gpu_late.fetch_add(1, std::memory_order_relaxed);
        return;
      }
      // The first few in the log: the caller and the word that changed.
      if (g_counts.gpu_missed.fetch_add(1, std::memory_order_relaxed) < 40) {
        for (size_t i = 0; i < after.size(); ++i) {
          if (after[i] != before[i]) {
            REXLOG_INFO("[render-wait] GPU wait timed out with a change and no notification: caller "
                        "{:08X}, thread {}, word {} {:08X} -> {:08X}",
                        uint32_t(ctx.lr), GetCurrentThreadId(), i, before[i], after[i]);
          }
        }
      }
    }
  }
#else
  (void)ctx;
  (void)base;
  writes.Wait(t_gpu_seen, kGpuTimeout);
#endif
}

// The caller tests after the turn returns: what it sees is at least as new as this count.
void AfterGpuTurn() {
  t_gpu_seen = rex::graphics::GpuWrites().count();
  if (t_poll_turn_start) {
    (t_poll_turn_swap ? t_frame_swap : t_frame_poll) += FrameQpc() - t_poll_turn_start;
    t_poll_turn_start = 0;
  }
#if FM4EVER_DEV_TOOLS
  if (!t_wait_caller) t_turn_end = Qpc();
#endif
}

}  // namespace fm4::game::render_wait

// The game's Sleep (KeDelayExecutionThread): the render loop's idle call waits first.
REX_HOOK_RAW(sub_8238C278) {
  if (ctx.lr == kIdleSleepReturn) {
#if FM4EVER_DEV_TOOLS
    g_counts.idle_passes.fetch_add(1, std::memory_order_relaxed);
#endif
    if ((ctx.r21.u32 & 0xFF) == 0 && Waiting()) IdleWait(ctx.r26.u32 - kQueueOffset, base);
  }
  __imp__sub_8238C278(ctx, base);
}

// AcquireFrame (r3 = the deferred queue): from the render loop's pass (not one that draws its own
// screen, r21), an empty FIFO makes the pass end without a frame; the loop's hook then sleeps
// (render_wait::PassEnd).
REX_HOOK_RAW(sub_822C0370) {
  const uint32_t caller = uint32_t(ctx.lr);
  const bool own_screen = (ctx.r21.u32 & 0xFF) != 0;
  __imp__sub_822C0370(ctx, base);
  if ((caller == kAcquireReturn || caller == kAcquireSkipReturn) && (ctx.r3.u32 & 0xFF) == 0 &&
      !own_screen) {
    t_pass_empty = true;
#if FM4EVER_DEV_TOOLS
    g_counts.empty_passes.fetch_add(1, std::memory_order_relaxed);
#endif
  }
}

// The writers of what the render loop's pass tests: each notifies after the original's write.
REX_HOOK_RAW(sub_82379A00) {  // SubmitFrame (the queue's frame counter +0x78)
  __imp__sub_82379A00(ctx, base);
  RenderWork();
}
REX_HOOK_RAW(sub_82451188) {  // request 1 into the list rt+4
  __imp__sub_82451188(ctx, base);
  RenderWork();
}
REX_HOOK_RAW(sub_824511E8) {  // request 2
  __imp__sub_824511E8(ctx, base);
  RenderWork();
}
REX_HOOK_RAW(sub_82451248) {  // request 3
  __imp__sub_82451248(ctx, base);
  RenderWork();
}
REX_HOOK_RAW(sub_8245E3E0) {  // rt+0x820 and the list rt+0x10
  __imp__sub_8245E3E0(ctx, base);
  RenderWork();
}
REX_HOOK_RAW(sub_82439368) {  // rt+0xAFC, the reset request
  __imp__sub_82439368(ctx, base);
  RenderWork();
}
REX_HOOK_RAW(sub_824399A0) {  // rt+0xBEA
  __imp__sub_824399A0(ctx, base);
  RenderWork();
}
REX_HOOK_RAW(sub_82448F50) {  // rt+0xB00
  __imp__sub_82448F50(ctx, base);
  RenderWork();
}
