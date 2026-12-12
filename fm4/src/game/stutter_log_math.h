// The [stutter] line's rule and its cause (game\stutter_log.h): which frames are late, and what the
// frame's counters say was late in it. No system calls: game\stutter_log_test.cpp tests it.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace fm4::stutter {

// A frame is late when it took over kFactor times the typical frame (the median of the last kHistory) and over
// kMinMs, while the frames before ran at kMaxTypicalMs or less (not the game's own 30 fps menus and loading
// screens). At most one line every kSpacingSeconds and kMaxLines a session; the late frames left out are counted
// into the next line.
constexpr double kFactor = 1.75;
constexpr double kMinMs = 28.0;
constexpr double kMaxTypicalMs = 20.5;
constexpr double kSpacingSeconds = 2.0;
constexpr uint32_t kMaxLines = 100;
constexpr size_t kHistory = 60;

class Detector {
 public:
  enum class Verdict { kOnTime, kLog, kCapped };

  // One frame (the GPU command thread's swap to swap): its wall time and the command thread's CPU time in it,
  // at `now_seconds` (any steady clock). typical_ms() / typical_cpu_ms() are then the frames before it.
  Verdict Frame(double wall_ms, double cpu_ms, double now_seconds) {
    Verdict verdict = Verdict::kOnTime;
    if (count_ >= kHistory / 2) {
      typical_ms_ = Median(wall_);
      typical_cpu_ms_ = Median(cpu_);
      if (wall_ms > kMinMs && wall_ms > kFactor * typical_ms_ && typical_ms_ <= kMaxTypicalMs) {
        const bool spaced = logged_ == 0 || now_seconds - last_log_seconds_ >= kSpacingSeconds;
        if (spaced && logged_ < kMaxLines) {
          verdict = Verdict::kLog;
          ++logged_;
          last_log_seconds_ = now_seconds;
        } else {
          verdict = Verdict::kCapped;
          ++capped_;
        }
      }
    }
    wall_[next_] = wall_ms;
    cpu_[next_] = cpu_ms;
    next_ = (next_ + 1) % kHistory;
    count_ = std::min(count_ + 1, kHistory);
    return verdict;
  }

  double typical_ms() const { return typical_ms_; }
  double typical_cpu_ms() const { return typical_cpu_ms_; }
  uint32_t logged() const { return logged_; }
  // Late frames not logged (the spacing or the session's cap) since the last call.
  uint64_t TakeCapped() {
    const uint64_t c = capped_;
    capped_ = 0;
    return c;
  }

 private:
  double Median(const std::array<double, kHistory>& values) const {
    std::array<double, kHistory> v;
    std::copy_n(values.begin(), count_, v.begin());
    const size_t mid = count_ / 2;
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(mid), v.begin() + std::ptrdiff_t(count_));
    return v[mid];
  }

  std::array<double, kHistory> wall_{}, cpu_{};
  size_t next_ = 0, count_ = 0;
  double typical_ms_ = 0.0, typical_cpu_ms_ = 0.0;
  uint32_t logged_ = 0;
  uint64_t capped_ = 0;
  double last_log_seconds_ = 0.0;
};

// What a late frame held, from the counters of that frame (all ms unless said).
struct FrameFacts {
  double wall_ms = 0, typical_ms = 0;
  double game_worked_ms = 0, game_cpu_ms = 0;  // the game thread's longest iteration's work (none: 0)
  double render_ms = 0, render_cpu_ms = 0;     // the guest render thread's longest frame (none: 0)
  // That frame's waits (game\render_wait.h): the swap's wait for the previous frame's swap, D3D's other fence waits
  // (the render thread ahead of the GPU command thread), the other polls of a GPU-written word.
  double render_swap_ms = 0, render_fence_ms = 0, render_poll_ms = 0;
  double command_cpu_ms = 0, command_typical_cpu_ms = 0;  // the GPU command thread's own CPU time
  double gpu_wait_ms = 0;
  double pipelines = 0;  // built on the draw thread, or waited for
  double cpu_read_wait_ms = 0;
  double slow_open_ms = 0;  // the longest slow file open that ended in the frame
  double present_ms = 0;    // the present path's longest hold before a call plus its longest Present() call
};

// What the render thread's frame waited on most when it was blocked: its swap's wait for the previous
// frame, D3D's other fence waits, its other polls, or none of those (a lock, the system).
inline std::string RenderBlockedOn(const FrameFacts& f) {
  const double other = std::max(0.0, f.render_ms - f.render_cpu_ms - f.render_swap_ms - f.render_fence_ms -
                                         f.render_poll_ms);
  const double most = std::max({f.render_swap_ms, f.render_fence_ms, f.render_poll_ms, other});
  if (most <= 0.0) return "blocked";
  if (most == f.render_swap_ms) return "blocked: the previous frame's swap";
  if (most == f.render_fence_ms) return "blocked: the GPU command thread";
  if (most == f.render_poll_ms) return "blocked: a GPU poll";
  return "blocked: not in a GPU wait";
}

// The likely cause, in words, from the most specific to the least: a slow file open, a pipeline, a CPU read of a
// GPU result, a wait for the GPU, then which thread was late and whether it worked or waited ("blocked": less
// than half of its time on the CPU). The render thread's frame includes its swap's wait for the previous frame, so
// one paced by the display fills the typical frame: it is named only when its own frame was late by half the
// lateness or more (frames of 16.7-17.6 ms in a 33 ms frame were named before).
inline std::string Cause(const FrameFacts& f) {
  const double late = std::max(0.0, f.wall_ms - f.typical_ms);
  const double half = 0.5 * late;
  std::string cause;
  auto add = [&](const std::string& what) {
    if (!cause.empty()) cause += ", ";
    cause += what;
  };
  auto how = [](double wall, double cpu) { return cpu < 0.5 * wall ? "blocked" : "busy"; };
  if (f.slow_open_ms > half && late > 0) add("a slow file open");
  if (f.pipelines > 0) add("a pipeline built on the draw thread");
  if (f.cpu_read_wait_ms > half && late > 0) add("a CPU read of a GPU result");
  if (f.gpu_wait_ms > half && late > 0) add("waiting for the GPU");
  if (f.present_ms > half && late > 0) add("the present (waiting for the display)");
  if (f.game_worked_ms > f.typical_ms) {
    add(std::string("the game thread (") + how(f.game_worked_ms, f.game_cpu_ms) + ")");
  }
  if (late > 0 && f.render_ms > f.typical_ms + half) {
    const bool busy = f.render_cpu_ms >= 0.5 * f.render_ms;
    add(std::string("the game's render thread (") + (busy ? std::string("busy") : RenderBlockedOn(f)) + ")");
  }
  if (late > 0 && (f.command_cpu_ms > f.command_typical_cpu_ms + half || f.command_cpu_ms > f.typical_ms)) {
    add("the GPU command thread (busy)");
  }
  return cause.empty() ? "none of the game's threads (another program, or the system)" : cause;
}

// The [slow screen] line: a whole screen slow, which the [stutter] rule above cannot see once the slow
// frames are the typical ones (the results screen after a race at 4-16 fps). The frames are counted in windows of
// at least kWindowSeconds (a window ends at the first swap after it, so a picture frozen for 5 s is one window of
// 5 s); a window is slow when its rate is under kSlowFraction of the rate expected: the lowest of 60, the game's
// cap now (30 on its own 30 fps screens at FRAME RATE DEFAULT) and the PC's usual rate (the median of the last
// kRateHistory windows, slow ones included, so a level that lasts becomes the usual one after about 30 s). Each
// slow window is logged, kMaxSlowLines a session.
constexpr double kWindowSeconds = 1.0;
constexpr double kSlowFraction = 0.5;
constexpr double kExpectedCeilingFps = 60.0;
constexpr size_t kRateHistory = 60;
constexpr size_t kMinRateHistory = 5;
constexpr uint32_t kMaxSlowLines = 600;

class SlowScreen {
 public:
  enum class Verdict { kOpen, kNormal, kLog, kCapped };

  // One swap at now_seconds; cap_fps the game's cap now (0 none). kOpen: the window goes on; otherwise it ended
  // with this swap (fps(), seconds(), frames(), expected_fps() describe it) and the next one starts here.
  Verdict Frame(double now_seconds, double cap_fps) {
    if (!started_) {
      started_ = true;
      start_ = now_seconds;
      return Verdict::kOpen;
    }
    ++count_;
    if (now_seconds - start_ < kWindowSeconds) return Verdict::kOpen;
    seconds_ = now_seconds - start_;
    frames_ = count_;
    fps_ = double(frames_) / seconds_;
    start_ = now_seconds;
    count_ = 0;
    double expected = kExpectedCeilingFps;
    if (cap_fps > 0.0) expected = std::min(expected, cap_fps);
    if (rates_count_ >= kMinRateHistory) expected = std::min(expected, Median());
    expected_ = expected;
    rates_[rates_next_] = fps_;
    rates_next_ = (rates_next_ + 1) % kRateHistory;
    rates_count_ = std::min(rates_count_ + 1, kRateHistory);
    if (fps_ >= kSlowFraction * expected) return Verdict::kNormal;
    if (logged_ >= kMaxSlowLines) {
      ++capped_;
      return Verdict::kCapped;
    }
    ++logged_;
    return Verdict::kLog;
  }

  double fps() const { return fps_; }
  double seconds() const { return seconds_; }
  uint32_t frames() const { return frames_; }
  double expected_fps() const { return expected_; }
  uint32_t logged() const { return logged_; }
  uint64_t capped() const { return capped_; }

 private:
  double Median() const {
    std::array<double, kRateHistory> v;
    std::copy_n(rates_.begin(), rates_count_, v.begin());
    const size_t mid = rates_count_ / 2;
    std::nth_element(v.begin(), v.begin() + std::ptrdiff_t(mid), v.begin() + std::ptrdiff_t(rates_count_));
    return v[mid];
  }

  bool started_ = false;
  double start_ = 0.0;
  uint32_t count_ = 0;
  double seconds_ = 0.0, fps_ = 0.0, expected_ = 0.0;
  uint32_t frames_ = 0;
  std::array<double, kRateHistory> rates_{};
  size_t rates_next_ = 0, rates_count_ = 0;
  uint32_t logged_ = 0;
  uint64_t capped_ = 0;
};

// What a slow window held (sums over the window, ms).
struct WindowFacts {
  double window_ms = 0;
  double game_worked_ms = 0, game_cpu_ms = 0;  // the game thread's iterations' work
  double render_ms = 0, render_cpu_ms = 0;     // the guest render thread's frames
  double render_swap_ms = 0;                   // of them, their swaps' waits for the previous frame
  double command_cpu_ms = 0;                   // the GPU command thread's own CPU time
  double gpu_wait_ms = 0;
  double pipelines = 0;  // built on the draw thread, or waited for
  double cpu_read_wait_ms = 0;
  double slow_open_ms = 0;  // the slow file opens' time
};

// Which side held the window, from the most specific: slow file opens, pipelines, CPU reads of GPU results, the wait
// for the GPU (each a third of the window or more; pipelines any), then each thread that was occupied for half of
// it or more ("blocked": less than half of that on the CPU). The render thread's swaps' waits for the previous
// frame do not count as its own (frames paced by the display or the game's 30 fps fill the window).
inline std::string SlowCause(const WindowFacts& f) {
  const double third = f.window_ms / 3.0, half = 0.5 * f.window_ms;
  std::string cause;
  auto add = [&](const std::string& what) {
    if (!cause.empty()) cause += ", ";
    cause += what;
  };
  auto how = [](double wall, double cpu) { return cpu < 0.5 * wall ? "blocked" : "busy"; };
  if (f.slow_open_ms >= third) add("slow file opens");
  if (f.pipelines > 0) add("pipelines built on the draw thread");
  if (f.cpu_read_wait_ms >= third) add("CPU reads of GPU results");
  if (f.gpu_wait_ms >= third) add("waiting for the GPU");
  if (f.game_worked_ms >= half) add(std::string("the game thread (") + how(f.game_worked_ms, f.game_cpu_ms) + ")");
  const double render_own = std::max(0.0, f.render_ms - f.render_swap_ms);
  if (render_own >= half) add(std::string("the game's render thread (") + how(render_own, f.render_cpu_ms) + ")");
  if (f.command_cpu_ms >= half) add("the GPU command thread (busy)");
  return cause.empty() ? "none of the game's threads (another program, or the system)" : cause;
}

// A packed record of one thread's longest piece of work in a frame, for one atomic word: its wall and CPU time
// and (for the game thread) the whole iteration, in microseconds, each clamped to its field.
constexpr uint64_t kField21 = (uint64_t(1) << 21) - 1;  // 2.1 s
constexpr uint64_t kField22 = (uint64_t(1) << 22) - 1;  // 4.2 s
inline uint64_t Pack(double a_ms, double b_ms, double c_ms) {
  auto us = [](double ms, uint64_t field) {
    const double v = ms * 1000.0;
    return v <= 0.0 ? uint64_t(0) : std::min(field, uint64_t(v + 0.5));
  };
  return us(a_ms, kField22) << 42 | us(b_ms, kField21) << 21 | us(c_ms, kField21);
}
inline double PackedA(uint64_t p) { return double(p >> 42) / 1000.0; }
inline double PackedB(uint64_t p) { return double((p >> 21) & kField21) / 1000.0; }
inline double PackedC(uint64_t p) { return double(p & kField21) / 1000.0; }

// A guest path for the log: a component of 16 hex digits (a profile's ID in a content path) is left out.
inline std::string LogPath(const std::string& path) {
  std::string out;
  size_t start = 0;
  while (start <= path.size()) {
    size_t end = path.find_first_of("\\/", start);
    if (end == std::string::npos) end = path.size();
    const std::string part = path.substr(start, end - start);
    const bool id = part.size() == 16 && std::all_of(part.begin(), part.end(), [](char c) {
                      return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f');
                    });
    out += id ? std::string("<profile>") : part;
    if (end < path.size()) out += path[end];
    start = end + 1;
  }
  return out;
}

}  // namespace fm4::stutter
