// The log's [stutter], [slow open] and [music] lines and [slow screen]; see stutter_log.h.
//
// Guest pieces (default.xex 0.0.4.8, FM4ever's own analysis):
//   sub_828CD318  the music engine's song open (out, music, std::string* name, slot, stream, ...): called by CMusic's
//                 per-frame update (sub_822AFF50, 0x822B0238) when a song has ended; it opens the file through the
//                 audio engine (CAudioEngine slot 42, sub_828C4B70: a synchronous stream open). The name is an STL
//                 string: capacity at +0x14, the text inline at +0 below 16, else a pointer at +0.
//   sub_82365938  CAudioManagerDeferred::IAudioManagerOnCollision's poster: one collision sound queued.
//   sub_822BF728  CCarPresentationDeferred::IApplyDamage's worker: one damage update of a car.
//   sub_822A4038  the event queue's getter; sub_822BF728 calls it to post a CCarPartDetachEvent (vtable 0x8200F360)
//                 at 0x822BFE28 and 0x822BFFEC (returning to 0x822BFE2C and 0x822BFFF0): a part falls off.
#include "game/stutter_log.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/filesystem/vfs.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/dev_tools.h"
#include "app/system_load.h"
#include "game/guest_call.h"
#include "game/loop_rate.h"
#include "game/save_timing.h"
#include "game/stutter_log_math.h"
#include "gpu/render_rate.h"

FM4_DEV_CVAR_INT32(fm4_debug_slow_open_ms, 0, "FM4",
                   "Test aid: file opens whose guest path holds fm4_debug_slow_open_match take this many ms "
                   "more in their host part (outside the global lock), as a first open under an "
                   "antivirus scan can: shows the [slow open] line and that it no longer delays a frame. 0 = off")
    .range(0, 5000);
FM4_DEV_CVAR_STRING(fm4_debug_slow_open_match, ".xma", "FM4",
                    "Test aid: the part of a guest path (any case) fm4_debug_slow_open_ms slows");
FM4_DEV_CVAR_INT32(fm4_debug_force_stutter_ms, 0, "FM4",
                   "Test aid: every 10 s the game thread stops this many ms once at the end of a loop "
                   "iteration's work, a late frame to show the [stutter] line. 0 = off")
    .range(0, 1000);
FM4_DEV_CVAR_INT32(fm4_debug_collision_burst, 0, "FM4",
                   "Test aid: every collision sound the game queues is queued this many times more, as a "
                   "bowling strike's dozens of pin hits in one frame. 0 = off")
    .range(0, 200);

REX_EXTERN(__imp__sub_828CD318);
REX_EXTERN(__imp__sub_82365938);
REX_EXTERN(__imp__sub_822BF728);
REX_EXTERN(__imp__sub_822A4038);

namespace fm4::stutter {
namespace {

using Clock = std::chrono::steady_clock;

double Seconds(Clock::time_point t) { return std::chrono::duration<double>(t.time_since_epoch()).count(); }

// Since the last swap (each taken and cleared by OnFrame on the GPU command thread).
std::atomic<uint32_t> g_song_opens{0}, g_collisions{0}, g_damage{0}, g_detaches{0};
std::atomic<uint32_t> g_save_writes{0}, g_achievement_steps{0}, g_slow_opens{0}, g_slow_open_max_us{0};
std::atomic<uint64_t> g_game{0};    // Pack(iteration, worked, CPU): the iteration that worked longest
std::atomic<uint64_t> g_render{0};  // Pack(0, wall, CPU): the render thread's longest frame
// Pack(swap, fence, poll): that frame's waits (game\render_wait.h), stored with it.
std::atomic<uint64_t> g_render_waits{0};
// The presents since the last swap: their count, the longest hold before a call and the longest call
// (microseconds), the frames shown late after an on-time call and after a late one.
std::atomic<uint32_t> g_presents{0}, g_present_hold_us{0}, g_present_call_us{0};
std::atomic<uint32_t> g_late_flips_on_time{0}, g_late_flips_late_call{0};

// Keeps the record whose middle field (the work's wall time) is the larger.
void KeepLongest(std::atomic<uint64_t>& slot, uint64_t packed) {
  uint64_t old = slot.load(std::memory_order_relaxed);
  while (PackedB(packed) > PackedB(old) &&
         !slot.compare_exchange_weak(old, packed, std::memory_order_relaxed)) {
  }
}

void KeepMax(std::atomic<uint32_t>& slot, uint32_t value) {
  uint32_t old = slot.load(std::memory_order_relaxed);
  while (value > old && !slot.compare_exchange_weak(old, value, std::memory_order_relaxed)) {
  }
}

Detector g_detector;  // the GPU command thread's

// The [slow screen] window's sums: the game thread, the render thread and the file opens add to them;
// the GPU command thread takes them when a window ends. Microseconds.
std::atomic<uint32_t> g_win_iterations{0}, g_win_longest_iteration_us{0}, g_win_render_frames{0};
std::atomic<uint64_t> g_win_iteration_us{0}, g_win_worked_us{0}, g_win_game_cpu_us{0};
std::atomic<uint64_t> g_win_render_us{0}, g_win_render_cpu_us{0}, g_win_render_swap_us{0};
std::atomic<uint32_t> g_win_opens{0}, g_win_profile_saves{0};
std::atomic<uint64_t> g_win_slow_open_us{0}, g_win_profile_save_us{0};
std::atomic<uint32_t> g_scene{0xFFFFFFFFu};  // the last go-to-scene's id (none yet: all ones)
std::atomic<int64_t> g_scene_since_ns{0};    // and when (Clock's epoch)
thread_local bool t_game_thread = false;

int64_t Ns(Clock::time_point t) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
}
uint64_t Us(double ms) { return ms <= 0.0 ? 0 : uint64_t(ms * 1000.0 + 0.5); }
double Ms(uint64_t us) { return double(us) / 1000.0; }

// The GPU command thread's: the window's per-frame sums, and the rule.
struct WindowSums {
  double command_cpu_ms = 0, gpu_ms = 0, gpu_wait_ms = 0, longest_frame_ms = 0;
  double pipelines_built = 0, pipeline_waits = 0, readback_waits = 0, touch_waits = 0, touch_wait_ms = 0;
  double textures_new = 0, texture_create_ms = 0;
  uint64_t songs = 0, save_writes = 0, slow_opens = 0;
};
WindowSums g_window;
SlowScreen g_slow;

// [slow open]: one a second at most, 200 a session; those left out are counted into the next.
constexpr uint64_t kSlowOpenNs = 10'000'000;
std::mutex g_slow_open_mutex;
Clock::time_point g_slow_open_last{};
uint32_t g_slow_open_lines = 0;
uint32_t g_slow_open_skipped = 0;

void ObserveOpen(const rex::filesystem::OpenFileEvent& e) {
  g_win_opens.fetch_add(1, std::memory_order_relaxed);
  if (e.elapsed_ns < kSlowOpenNs) return;
  g_win_slow_open_us.fetch_add(e.elapsed_ns / 1000, std::memory_order_relaxed);
  g_slow_opens.fetch_add(1, std::memory_order_relaxed);
  KeepMax(g_slow_open_max_us, uint32_t(std::min<uint64_t>(e.elapsed_ns / 1000, 0xFFFFFFFFu)));
  uint32_t skipped = 0;
  {
    std::lock_guard lock(g_slow_open_mutex);
    const Clock::time_point now = Clock::now();
    if (g_slow_open_lines >= 200 || (g_slow_open_lines && now - g_slow_open_last < std::chrono::seconds(1))) {
      ++g_slow_open_skipped;
      return;
    }
    ++g_slow_open_lines;
    g_slow_open_last = now;
    skipped = std::exchange(g_slow_open_skipped, 0);
  }
  const double ms = double(e.elapsed_ns) / 1e6;
  std::string how = e.host_open_unlocked
                        ? fmt::format("the host open {:.1f} ms of it, outside the global lock",
                                      double(e.host_open_ns) / 1e6)
                        : std::string("under the global lock");
  if (e.status != 0) how += fmt::format(", failed {:08X}", uint32_t(e.status));
  REXLOG_INFO("[slow open] {:.1f} ms: {} ({}){}", ms, LogPath(std::string(e.path)), how,
              skipped ? fmt::format("; {} more slow opens since the last line", skipped) : std::string());
}

// A guest STL string's text (capacity at +0x14; inline below 16, else a pointer at +0), at most 260 bytes.
std::string GuestString(const uint8_t* base, uint32_t str) {
  using fm4::guest::Load32;
  if (str < 0x10000u) return {};
  const uint32_t capacity = Load32(base, str + 0x14);
  const uint32_t text = capacity >= 16 ? Load32(base, str) : str;
  if (text < 0x10000u) return {};
  std::string out;
  for (uint32_t i = 0; i < 260; ++i) {
    const char c = char(base[text + i]);
    if (!c) break;
    out += std::isprint(static_cast<unsigned char>(c)) ? c : '?';
  }
  return out;
}

std::string FileName(const std::string& path) {
  const size_t slash = path.find_last_of("\\/");
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

// The [slow screen] line: this swap's figures into the window; when the window ends slow, its line.
void SlowScreenFrame(const Frame& f, Clock::time_point now, uint32_t songs, uint32_t save_writes,
                     uint32_t slow_opens) {
  WindowSums& w = g_window;
  w.command_cpu_ms += f.cpu_ms;
  w.gpu_ms += f.gpu_ms;
  w.gpu_wait_ms += f.gpu_wait_ms;
  w.longest_frame_ms = std::max(w.longest_frame_ms, f.wall_ms);
  w.pipelines_built += f.pipelines_built;
  w.pipeline_waits += f.pipeline_waits;
  w.readback_waits += f.readback_waits;
  w.touch_waits += f.touch_waits;
  w.touch_wait_ms += f.touch_wait_ms;
  w.textures_new += f.textures_new;
  w.texture_create_ms += f.texture_create_ms;
  w.songs += songs;
  w.save_writes += save_writes;
  w.slow_opens += slow_opens;
  const SlowScreen::Verdict verdict = g_slow.Frame(Seconds(now), double(fm4::game::GameLoopCapFps()));
  if (verdict == SlowScreen::Verdict::kOpen) return;
  // The window ended: its sums taken, whether it is logged or not.
  const WindowSums sums = std::exchange(g_window, WindowSums{});
  const uint32_t iterations = g_win_iterations.exchange(0, std::memory_order_relaxed);
  const uint32_t longest_iteration_us = g_win_longest_iteration_us.exchange(0, std::memory_order_relaxed);
  const uint64_t worked_us = g_win_worked_us.exchange(0, std::memory_order_relaxed);
  const uint64_t game_cpu_us = g_win_game_cpu_us.exchange(0, std::memory_order_relaxed);
  g_win_iteration_us.exchange(0, std::memory_order_relaxed);
  const uint32_t render_frames = g_win_render_frames.exchange(0, std::memory_order_relaxed);
  const uint64_t render_us = g_win_render_us.exchange(0, std::memory_order_relaxed);
  const uint64_t render_cpu_us = g_win_render_cpu_us.exchange(0, std::memory_order_relaxed);
  const uint64_t render_swap_us = g_win_render_swap_us.exchange(0, std::memory_order_relaxed);
  const uint32_t opens = g_win_opens.exchange(0, std::memory_order_relaxed);
  const uint64_t slow_open_us = g_win_slow_open_us.exchange(0, std::memory_order_relaxed);
  const uint32_t profile_saves = g_win_profile_saves.exchange(0, std::memory_order_relaxed);
  const uint64_t profile_save_us = g_win_profile_save_us.exchange(0, std::memory_order_relaxed);
  if (verdict != SlowScreen::Verdict::kLog) return;

  WindowFacts facts;
  facts.window_ms = g_slow.seconds() * 1000.0;
  facts.game_worked_ms = Ms(worked_us);
  facts.game_cpu_ms = Ms(game_cpu_us);
  facts.render_ms = Ms(render_us);
  facts.render_cpu_ms = Ms(render_cpu_us);
  facts.render_swap_ms = Ms(render_swap_us);
  facts.command_cpu_ms = sums.command_cpu_ms;
  facts.gpu_wait_ms = sums.gpu_wait_ms;
  facts.pipelines = sums.pipelines_built + sums.pipeline_waits;
  facts.cpu_read_wait_ms = sums.touch_wait_ms;
  facts.slow_open_ms = Ms(slow_open_us);

  const uint32_t scene = g_scene.load(std::memory_order_relaxed);
  std::string line = scene == 0xFFFFFFFFu
                         ? std::string("scene not known yet")
                         : fmt::format("scene {:X} for {:.1f} s", scene,
                                       double(Ns(now) - g_scene_since_ns.load(std::memory_order_relaxed)) / 1e9);
  line += fmt::format(" (world mode {}): {:.1f} fps over {:.2f} s (expected {:.0f}; {} frames, longest {:.1f} ms)",
                      fm4::gpu::GameWorldMode(), g_slow.fps(), g_slow.seconds(), g_slow.expected_fps(),
                      g_slow.frames(), sums.longest_frame_ms);
  line += fmt::format("; likely: {}", SlowCause(facts));
  line += fmt::format("; game thread {} iterations, worked {:.1f} ms (CPU {:.1f}), longest iteration {:.1f} ms",
                      iterations, facts.game_worked_ms, facts.game_cpu_ms, Ms(longest_iteration_us));
  line += fmt::format("; render thread {} frames, {:.1f} ms (CPU {:.1f}; waits for the previous swap {:.1f})",
                      render_frames, facts.render_ms, facts.render_cpu_ms, facts.render_swap_ms);
  line += fmt::format("; GPU thread CPU {:.1f} ms, GPU {:.1f} ms, GPU wait {:.1f} ms", sums.command_cpu_ms,
                      sums.gpu_ms, sums.gpu_wait_ms);
  line += fmt::format("; file opens {} (slow {}, {:.1f} ms)", opens, sums.slow_opens, facts.slow_open_ms);
  line += profile_saves ? fmt::format("; profile saves {} ({:.1f} ms), save writes {}", profile_saves,
                                      Ms(profile_save_us), sums.save_writes)
                        : fmt::format("; profile saves 0, save writes {}", sums.save_writes);
  line += fmt::format("; pipelines {:.0f} built, {:.0f} waits", sums.pipelines_built, sums.pipeline_waits);
  line += fmt::format("; CPU reads of GPU results {:.0f} waited, first touches {:.0f} ({:.2f} ms)",
                      sums.readback_waits, sums.touch_waits, sums.touch_wait_ms);
  line += fmt::format("; textures {:.0f} new ({:.1f} ms); song changes {}", sums.textures_new,
                      sums.texture_create_ms, sums.songs);
  double system = 0, process = 0;
  line += fm4::system_load::LastSecondCpu(&system, &process)
              ? fmt::format("; system CPU {:.0f} % (FM4ever {:.0f} %)", system, process)
              : std::string("; system CPU not read");
  if (g_slow.logged() >= kMaxSlowLines) line += "; the last [slow screen] line this session";
  REXLOG_INFO("[slow screen] {}", line);
}

}  // namespace

void Install(rex::filesystem::VirtualFileSystem* vfs) {
  if (!vfs) return;
  vfs->set_open_observer(ObserveOpen);
#if FM4EVER_DEV_TOOLS
  if (REXCVAR_GET(fm4_debug_slow_open_ms) > 0) {
    vfs->set_before_unlocked_host_open([](std::string_view path) {
      std::string lower(path), match = REXCVAR_GET(fm4_debug_slow_open_match);
      std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
      std::transform(match.begin(), match.end(), match.begin(), [](unsigned char c) { return char(std::tolower(c)); });
      if (!match.empty() && lower.find(match) == std::string::npos) return;
      std::this_thread::sleep_for(std::chrono::milliseconds(REXCVAR_GET(fm4_debug_slow_open_ms)));
    });
    REXLOG_INFO("[slow open] test aid: opens of '{}' slowed by {} ms (fm4_debug_slow_open_ms)",
                REXCVAR_GET(fm4_debug_slow_open_match), REXCVAR_GET(fm4_debug_slow_open_ms));
  }
#endif
}

void NoteGameIteration(double iteration_ms, double worked_ms, double cpu_ms) {
  t_game_thread = true;
  KeepLongest(g_game, Pack(iteration_ms, worked_ms, cpu_ms));
  g_win_iterations.fetch_add(1, std::memory_order_relaxed);
  g_win_iteration_us.fetch_add(Us(iteration_ms), std::memory_order_relaxed);
  g_win_worked_us.fetch_add(Us(worked_ms), std::memory_order_relaxed);
  g_win_game_cpu_us.fetch_add(Us(cpu_ms), std::memory_order_relaxed);
  KeepMax(g_win_longest_iteration_us, uint32_t(std::min<uint64_t>(Us(iteration_ms), 0xFFFFFFFFu)));
}

bool OnGameThread() { return t_game_thread; }

void NoteProfileSave(double total_ms) {
  g_win_profile_saves.fetch_add(1, std::memory_order_relaxed);
  g_win_profile_save_us.fetch_add(Us(total_ms), std::memory_order_relaxed);
}

void NoteScene(uint32_t scene) {
  g_scene_since_ns.store(Ns(Clock::now()), std::memory_order_relaxed);
  g_scene.store(scene, std::memory_order_relaxed);
}

uint32_t CurrentScene() { return g_scene.load(std::memory_order_relaxed); }

void GameWorkStarted() {
#if FM4EVER_DEV_TOOLS
  if (const int32_t stop = REXCVAR_GET(fm4_debug_force_stutter_ms); stop > 0) {
    static Clock::time_point last = Clock::now();
    if (Clock::now() - last >= std::chrono::seconds(10)) {
      last = Clock::now();
      REXLOG_INFO("[stutter] test aid: the game thread stops {} ms now (fm4_debug_force_stutter_ms)", stop);
      std::this_thread::sleep_for(std::chrono::milliseconds(stop));
    }
  }
#endif
}

void NoteRenderFrame(double wall_ms, double cpu_ms, double swap_ms, double fence_ms, double poll_ms) {
  // The longest frame and its waits (the render thread writes both; the GPU command thread takes them at a swap,
  // so a frame noted at that moment can pair with the other's waits: a log line, not a measure).
  const uint64_t packed = Pack(0.0, wall_ms, cpu_ms);
  uint64_t old = g_render.load(std::memory_order_relaxed);
  while (PackedB(packed) > PackedB(old)) {
    if (g_render.compare_exchange_weak(old, packed, std::memory_order_relaxed)) {
      g_render_waits.store(Pack(swap_ms, fence_ms, poll_ms), std::memory_order_relaxed);
      break;
    }
  }
  g_win_render_frames.fetch_add(1, std::memory_order_relaxed);
  g_win_render_us.fetch_add(Us(wall_ms), std::memory_order_relaxed);
  g_win_render_cpu_us.fetch_add(Us(cpu_ms), std::memory_order_relaxed);
  g_win_render_swap_us.fetch_add(Us(swap_ms), std::memory_order_relaxed);
}

void NoteSaveWrite() { g_save_writes.fetch_add(1, std::memory_order_relaxed); }

void NoteAchievementStep() { g_achievement_steps.fetch_add(1, std::memory_order_relaxed); }

void NoteSongOpen() { g_song_opens.fetch_add(1, std::memory_order_relaxed); }
void NotePresent(double hold_ms, double call_ms) {
  g_presents.fetch_add(1, std::memory_order_relaxed);
  KeepMax(g_present_hold_us, uint32_t(std::min<uint64_t>(Us(hold_ms), UINT32_MAX)));
  KeepMax(g_present_call_us, uint32_t(std::min<uint64_t>(Us(call_ms), UINT32_MAX)));
}
void NoteLateFlip(bool on_time_call) {
  (on_time_call ? g_late_flips_on_time : g_late_flips_late_call).fetch_add(1, std::memory_order_relaxed);
}
void NoteCollision() { g_collisions.fetch_add(1, std::memory_order_relaxed); }
void NoteDamage() { g_damage.fetch_add(1, std::memory_order_relaxed); }
void NoteDetach() { g_detaches.fetch_add(1, std::memory_order_relaxed); }

void OnFrame(const Frame& f) {
  const Clock::time_point now = Clock::now();
  const Detector::Verdict verdict = g_detector.Frame(f.wall_ms, f.cpu_ms, Seconds(now));
  // The frame's counters, taken at every swap so a line holds its own frame's only.
  const uint64_t game = g_game.exchange(0, std::memory_order_relaxed);
  const uint64_t render = g_render.exchange(0, std::memory_order_relaxed);
  const uint64_t render_waits = g_render_waits.exchange(0, std::memory_order_relaxed);
  const uint32_t songs = g_song_opens.exchange(0, std::memory_order_relaxed);
  const uint32_t collisions = g_collisions.exchange(0, std::memory_order_relaxed);
  const uint32_t damage = g_damage.exchange(0, std::memory_order_relaxed);
  const uint32_t detaches = g_detaches.exchange(0, std::memory_order_relaxed);
  const uint32_t saves = g_save_writes.exchange(0, std::memory_order_relaxed);
  const uint32_t steps = g_achievement_steps.exchange(0, std::memory_order_relaxed);
  const uint32_t slow_opens = g_slow_opens.exchange(0, std::memory_order_relaxed);
  const uint32_t slow_open_us = g_slow_open_max_us.exchange(0, std::memory_order_relaxed);
  const uint32_t presents = g_presents.exchange(0, std::memory_order_relaxed);
  const uint32_t present_hold_us = g_present_hold_us.exchange(0, std::memory_order_relaxed);
  const uint32_t present_call_us = g_present_call_us.exchange(0, std::memory_order_relaxed);
  const uint32_t late_on_time = g_late_flips_on_time.exchange(0, std::memory_order_relaxed);
  const uint32_t late_call = g_late_flips_late_call.exchange(0, std::memory_order_relaxed);
  SlowScreenFrame(f, now, songs, saves, slow_opens);
  fm4::save_timing::FlushPending();                   // a profile save's line not yet written
  if (verdict != Detector::Verdict::kLog) return;

  FrameFacts facts;
  facts.wall_ms = f.wall_ms;
  facts.typical_ms = g_detector.typical_ms();
  facts.game_worked_ms = PackedB(game);
  facts.game_cpu_ms = PackedC(game);
  facts.render_ms = PackedB(render);
  facts.render_cpu_ms = PackedC(render);
  facts.render_swap_ms = PackedA(render_waits);
  facts.render_fence_ms = PackedB(render_waits);
  facts.render_poll_ms = PackedC(render_waits);
  facts.command_cpu_ms = f.cpu_ms;
  facts.command_typical_cpu_ms = g_detector.typical_cpu_ms();
  facts.gpu_wait_ms = f.gpu_wait_ms;
  facts.pipelines = f.pipelines_built + f.pipeline_waits;
  facts.cpu_read_wait_ms = f.touch_wait_ms;
  facts.slow_open_ms = double(slow_open_us) / 1000.0;
  facts.present_ms = Ms(present_hold_us) + Ms(present_call_us);

  std::string line = fmt::format("frame {}: {:.1f} ms (typical {:.1f}); likely cause: {}", f.frame, f.wall_ms,
                                 facts.typical_ms, Cause(facts));
  line += game ? fmt::format("; game thread worked {:.1f} ms (CPU {:.1f}) of a {:.1f} ms iteration",
                             facts.game_worked_ms, facts.game_cpu_ms, PackedA(game))
               : std::string("; no game loop iteration ended");
  line += render ? fmt::format("; render thread {:.1f} ms (CPU {:.1f}; waits: previous swap {:.1f}, GPU command "
                               "thread {:.1f}, GPU polls {:.1f})",
                               facts.render_ms, facts.render_cpu_ms, facts.render_swap_ms, facts.render_fence_ms,
                               facts.render_poll_ms)
                 : std::string("; no render thread frame ended");
  line += fmt::format("; GPU thread CPU {:.1f} ms (typical {:.1f}), GPU wait {:.1f} ms", f.cpu_ms,
                      facts.command_typical_cpu_ms, f.gpu_wait_ms);
  // The presents in the frame - the present path's longest hold before a call, the longest Present()
  // call, and frames the display showed late (the swap chain's statistics, where it gives them).
  if (presents) {
    line += fmt::format("; presents {}, held up to {:.1f} ms, Present() up to {:.2f} ms", presents,
                        Ms(present_hold_us), Ms(present_call_us));
    if (late_on_time || late_call) {
      line += fmt::format(", shown late {} (after an on-time Present() {})", late_on_time + late_call,
                          late_on_time);
    }
  }
  line += fmt::format("; pipelines {:.0f} built, {:.0f} waits", f.pipelines_built, f.pipeline_waits);
  line += fmt::format("; CPU reads of GPU results {:.0f} waited, first touches {:.0f} ({:.2f} ms)",
                      f.readback_waits, f.touch_waits, f.touch_wait_ms);
  line += fmt::format("; textures {:.0f} new ({:.1f} ms)", f.textures_new, f.texture_create_ms);
  line += slow_opens ? fmt::format("; slow file opens {} (longest {:.1f} ms)", slow_opens, facts.slow_open_ms)
                     : std::string("; slow file opens 0");
  line += fmt::format("; song changes {}; collision sounds {}, damage updates {}, parts detached {}", songs,
                      collisions, damage, detaches);
  line += fmt::format("; profile save writes {}, achievement steps {}", saves, steps);
  double system = 0, process = 0;
  line += fm4::system_load::LastSecondCpu(&system, &process)
              ? fmt::format("; system CPU {:.0f} % (FM4ever {:.0f} %)", system, process)
              : std::string("; system CPU not read");
  if (const uint64_t capped = g_detector.TakeCapped()) {
    line += fmt::format("; {} more late frames since the last line", capped);
  }
  if (g_detector.logged() >= kMaxLines) line += "; the last [stutter] line this session";
  REXLOG_INFO("[stutter] {}", line);
}

}  // namespace fm4::stutter

using fm4::stutter::NoteCollision;
using fm4::stutter::NoteDamage;
using fm4::stutter::NoteDetach;
using fm4::stutter::NoteSongOpen;

// The music engine opens a song: timed, logged and counted (a song change).
REX_HOOK_RAW(sub_828CD318) {
  const std::string name = fm4::stutter::LogPath(fm4::stutter::GuestString(base, ctx.r5.u32));
  const auto start = std::chrono::steady_clock::now();
  __imp__sub_828CD318(ctx, base);
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  NoteSongOpen();
  static std::atomic<uint32_t> lines{0};
  if (lines.fetch_add(1, std::memory_order_relaxed) < 500) {
    const std::string file = fm4::stutter::FileName(name);
    REXLOG_INFO("[music] song opened: {}, {:.1f} ms", file.empty() ? "(no name)" : file, ms);
  }
}

REX_HOOK_RAW(sub_82365938) {  // a collision sound queued
  NoteCollision();
#if FM4EVER_DEV_TOOLS
  const int32_t burst = REXCVAR_GET(fm4_debug_collision_burst);
  if (burst > 0) {
    // The same sound again on the caller's registers (the record is built from r4-r10 and the caller's stack).
    const PPCContext saved = ctx;
    const auto start = std::chrono::steady_clock::now();
    __imp__sub_82365938(ctx, base);
    for (int32_t i = 0; i < burst; ++i) {
      ctx = saved;
      NoteCollision();
      __imp__sub_82365938(ctx, base);
    }
    static std::atomic<uint32_t> lines{0};
    if (lines.fetch_add(1, std::memory_order_relaxed) < 20) {
      REXLOG_INFO("[stutter] test aid: a collision sound queued {} times more on {} in {:.2f} ms "
                  "(fm4_debug_collision_burst)",
                  burst, fm4::stutter::OnGameThread() ? "the game thread" : "another thread",
                  std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    return;
  }
#endif
  __imp__sub_82365938(ctx, base);
}

REX_HOOK_RAW(sub_822BF728) {  // a car's damage updated
  NoteDamage();
  __imp__sub_822BF728(ctx, base);
}

REX_HOOK_RAW(sub_822A4038) {  // the event queue, asked for: from 0x822BF728's two part-detach posts
  if (ctx.lr == 0x822BFE2Cu || ctx.lr == 0x822BFFF0u) NoteDetach();
  __imp__sub_822A4038(ctx, base);
}
