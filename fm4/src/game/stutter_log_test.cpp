// Unit test of the [stutter] line's rule and cause (game\stutter_log_math.h), the [slow screen] line's
// rule and cause and the profile save's stage clock (game\save_timing_math.h): built only when asked for,
// then run:
//   cmake --build out\fm4 --target fm4_stutter_test
//   out\fm4\fm4_stutter_test.exe        (exit code 0 = every case passed)
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "game/save_timing_math.h"
#include "game/stutter_log_math.h"

using namespace fm4::stutter;

namespace {

int g_failed = 0;

template <typename T>
void Expect(const char* what, const T& got, const T& want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s\n", what);
}
void ExpectNear(const char* what, double got, double want) {
  if (std::fabs(got - want) < 1e-3) return;
  ++g_failed;
  std::printf("FAIL %s: got %.4f, want %.4f\n", what, got, want);
}
void ExpectHas(const char* what, const std::string& text, const char* part) {
  if (text.find(part) != std::string::npos) return;
  ++g_failed;
  std::printf("FAIL %s: \"%s\" has no \"%s\"\n", what, text.c_str(), part);
}

using V = Detector::Verdict;

void TestRule() {
  Detector d;
  double t = 0.0;
  // Not judged until half the history is there.
  for (int i = 0; i < 29; ++i) Expect("warming up", d.Frame(i == 10 ? 80.0 : 16.7, 5.0, t += 0.0167), V::kOnTime);
  for (int i = 0; i < 40; ++i) d.Frame(16.7, 5.0, t += 0.0167);
  ExpectNear("typical", d.typical_ms(), 16.7);
  // 27 ms is under the 28 ms floor; 29 ms is over it but under 1.75 x 16.7 = 29.2; 36 ms is late.
  Expect("under the floor", d.Frame(27.0, 5.0, t += 0.027), V::kOnTime);
  Expect("under the factor", d.Frame(29.0, 5.0, t += 0.029), V::kOnTime);
  Expect("late", d.Frame(36.0, 5.0, t += 0.036), V::kLog);
  ExpectNear("typical before it", d.typical_ms(), 16.7);
  // Within 2 s of the last line: counted, not logged.
  Expect("spaced", d.Frame(40.0, 5.0, t += 0.040), V::kCapped);
  Expect("one capped", d.TakeCapped(), uint64_t(1));
  Expect("taken", d.TakeCapped(), uint64_t(0));
  t += 2.0;
  Expect("after 2 s", d.Frame(40.0, 5.0, t), V::kLog);
  Expect("logged", d.logged(), uint32_t(2));
}

void TestThirtyFps() {
  // The game's own 30 fps screens: a 60 ms frame is not a stutter there (typical 33.3 is over 20.5).
  Detector d;
  double t = 0.0;
  for (int i = 0; i < 60; ++i) d.Frame(33.3, 3.0, t += 0.0333);
  Expect("30 fps", d.Frame(70.0, 3.0, t += 0.07), V::kOnTime);
}

void TestHighRate() {
  // At 120 fps (8.3 ms) the floor of 28 ms decides: 20 ms is not logged, 30 ms is.
  Detector d;
  double t = 0.0;
  for (int i = 0; i < 60; ++i) d.Frame(8.3, 4.0, t += 0.0083);
  Expect("120: 20 ms", d.Frame(20.0, 4.0, t += 0.02), V::kOnTime);
  Expect("120: 30 ms", d.Frame(30.0, 4.0, t += 0.03), V::kLog);
}

void TestCap() {
  Detector d;
  double t = 0.0;
  for (int i = 0; i < 60; ++i) d.Frame(16.7, 5.0, t += 0.0167);
  uint32_t logged = 0;
  for (int i = 0; i < 150; ++i) {
    t += 3.0;
    if (d.Frame(50.0, 5.0, t) == V::kLog) ++logged;
    for (int j = 0; j < 5; ++j) d.Frame(16.7, 5.0, t += 0.0167);
  }
  Expect("session cap", logged, kMaxLines);
}

void TestCause() {
  FrameFacts f;
  f.wall_ms = 36.0;
  f.typical_ms = 16.7;
  f.game_worked_ms = 31.0;
  f.game_cpu_ms = 2.0;
  f.render_ms = 2.0;
  f.render_cpu_ms = 1.5;
  f.command_cpu_ms = 8.0;
  f.command_typical_cpu_ms = 7.9;
  Expect("game blocked", Cause(f), std::string("the game thread (blocked)"));
  f.game_cpu_ms = 29.0;
  Expect("game busy", Cause(f), std::string("the game thread (busy)"));
  f.slow_open_ms = 28.0;
  ExpectHas("slow open first", Cause(f), "a slow file open, the game thread (busy)");
  FrameFacts quiet;
  quiet.wall_ms = 34.0;
  quiet.typical_ms = 16.7;
  quiet.game_worked_ms = 6.0;
  quiet.game_cpu_ms = 5.5;
  quiet.render_ms = 3.0;
  quiet.render_cpu_ms = 2.5;
  quiet.command_cpu_ms = 7.0;
  quiet.command_typical_cpu_ms = 7.0;
  ExpectHas("nobody", Cause(quiet), "none of the game's threads");
  quiet.command_cpu_ms = 20.0;
  Expect("command busy", Cause(quiet), std::string("the GPU command thread (busy)"));
  // A loading frame: the command thread's CPU over a whole typical frame, its own typical tiny.
  quiet.command_cpu_ms = 22.3;
  quiet.command_typical_cpu_ms = 0.6;
  quiet.wall_ms = 73.2;
  Expect("command over a frame", Cause(quiet), std::string("the GPU command thread (busy)"));
  quiet.wall_ms = 34.0;
  quiet.command_typical_cpu_ms = 7.0;
  quiet.command_cpu_ms = 7.0;
  quiet.gpu_wait_ms = 15.0;
  Expect("gpu", Cause(quiet), std::string("waiting for the GPU"));
  quiet.gpu_wait_ms = 0.0;
  quiet.pipelines = 1;
  Expect("pipeline", Cause(quiet), std::string("a pipeline built on the draw thread"));
  // A render thread frame paced by the display (its swap's wait fills the frame) is not the late one.
  FrameFacts paced;
  paced.wall_ms = 33.4;
  paced.typical_ms = 16.6;
  paced.game_worked_ms = 3.3;
  paced.game_cpu_ms = 3.2;
  paced.render_ms = 16.8;
  paced.render_cpu_ms = 4.7;
  paced.render_swap_ms = 11.5;
  paced.command_cpu_ms = 9.4;
  paced.command_typical_cpu_ms = 5.2;
  ExpectHas("paced render frame", Cause(paced), "none of the game's threads");
  // Its own frame two refreshes long, nearly all in the swap's wait.
  paced.render_ms = 32.7;
  paced.render_cpu_ms = 1.5;
  paced.render_swap_ms = 30.9;
  Expect("render on the swap", Cause(paced), std::string("the game's render thread (blocked: the previous frame's swap)"));
  paced.render_swap_ms = 0.2;
  paced.render_fence_ms = 30.5;
  Expect("render on a fence", Cause(paced), std::string("the game's render thread (blocked: the GPU command thread)"));
  paced.render_fence_ms = 0.0;
  paced.render_poll_ms = 29.0;
  Expect("render on a poll", Cause(paced), std::string("the game's render thread (blocked: a GPU poll)"));
  // The frame: 332 ms with no GPU wait at all.
  paced.wall_ms = 343.4;
  paced.typical_ms = 10.9;
  paced.render_ms = 332.1;
  paced.render_cpu_ms = 3.5;
  paced.render_swap_ms = 0.0;
  paced.render_poll_ms = 0.0;
  Expect("render elsewhere", Cause(paced), std::string("the game's render thread (blocked: not in a GPU wait)"));
  paced.render_cpu_ms = 300.0;
  Expect("render busy", Cause(paced), std::string("the game's render thread (busy)"));
}

void TestPack() {
  const uint64_t p = Pack(33.25, 31.5, 2.125);
  ExpectNear("pack a", PackedA(p), 33.25);
  ExpectNear("pack b", PackedB(p), 31.5);
  ExpectNear("pack c", PackedC(p), 2.125);
  const uint64_t big = Pack(10000.0, 5000.0, -1.0);
  ExpectNear("clamp a", PackedA(big), double(kField22) / 1000.0);
  ExpectNear("clamp b", PackedB(big), double(kField21) / 1000.0);
  ExpectNear("negative", PackedC(big), 0.0);
}

using SV = SlowScreen::Verdict;

// Runs `seconds` of frames at `fps` (one swap every 1/fps s) from *t; the verdicts of the windows that ended.
std::vector<SV> Run(SlowScreen& s, double* t, double fps, double seconds, double cap) {
  std::vector<SV> out;
  const int frames = int(fps * seconds + 0.5);
  for (int i = 0; i < frames; ++i) {
    *t += 1.0 / fps;
    const SV v = s.Frame(*t, cap);
    if (v != SV::kOpen) out.push_back(v);
  }
  return out;
}

int Count(const std::vector<SV>& v, SV what) {
  int n = 0;
  for (SV x : v) n += x == what;
  return n;
}

void TestSlowScreen() {
  {
    // 60 fps throughout: nothing logged; then the results screen at 5 fps for 10 s: about one line a second; back
    // at 60: nothing.
    SlowScreen s;
    double t = 0.0;
    Expect("60: first swap opens", s.Frame(t, 60.0), SV::kOpen);
    std::vector<SV> v = Run(s, &t, 60.0, 30.0, 60.0);
    Expect("60: none logged", Count(v, SV::kLog), 0);
    ExpectNear("60: rate", s.fps(), 60.0);
    v = Run(s, &t, 5.0, 10.0, 60.0);
    Expect("5 fps: lines", Count(v, SV::kLog) >= 9, true);
    ExpectNear("5 fps: expected", s.expected_fps(), 60.0);
    v = Run(s, &t, 60.0, 10.0, 60.0);
    Expect("back at 60: none", Count(v, SV::kLog), 0);
  }
  {
    // A picture frozen for 6 s: one window of 6 s with one frame, logged.
    SlowScreen s;
    double t = 0.0;
    s.Frame(t, 60.0);
    Run(s, &t, 60.0, 20.0, 60.0);
    t += 6.0;
    Expect("frozen: logged", s.Frame(t, 60.0), SV::kLog);
    Expect("frozen: seconds", s.seconds() >= 6.0 && s.seconds() < 7.0, true);
    Expect("frozen: rate", s.fps() < 10.0, true);
  }
  {
    // The game's own 30 fps screens (cap 30): 30 is not slow, 20 is not, 12 is.
    SlowScreen s;
    double t = 0.0;
    s.Frame(t, 30.0);
    Expect("cap 30: 30 fps", Count(Run(s, &t, 30.0, 20.0, 30.0), SV::kLog), 0);
    Expect("cap 30: 20 fps", Count(Run(s, &t, 20.0, 3.0, 30.0), SV::kLog), 0);
    Expect("cap 30: 12 fps", Count(Run(s, &t, 12.0, 3.0, 30.0), SV::kLog) >= 2, true);
  }
  {
    // A PC that runs at 40: 25 is not slow (over half of 40); 15 is. UNLIMITED at 200 in menus: a race at 90 is not
    // slow (the expected rate is never over 60).
    SlowScreen s;
    double t = 0.0;
    s.Frame(t, 60.0);
    Run(s, &t, 40.0, 30.0, 60.0);
    Expect("40 PC: 25 fps", Count(Run(s, &t, 25.0, 3.0, 60.0), SV::kLog), 0);
    Expect("40 PC: 15 fps", Count(Run(s, &t, 15.0, 3.0, 60.0), SV::kLog) >= 2, true);
    SlowScreen u;
    double tu = 0.0;
    u.Frame(tu, 0.0);
    Run(u, &tu, 200.0, 20.0, 0.0);
    Expect("unlimited: 90 fps", Count(Run(u, &tu, 90.0, 5.0, 0.0), SV::kLog), 0);
    Expect("unlimited: 20 fps", Count(Run(u, &tu, 20.0, 3.0, 0.0), SV::kLog) >= 2, true);
  }
  {
    // A slow level that lasts becomes the usual one: logged for about the first 30 s, then no more.
    SlowScreen s;
    double t = 0.0;
    s.Frame(t, 60.0);
    Run(s, &t, 60.0, 60.0, 60.0);
    const std::vector<SV> v = Run(s, &t, 20.0, 120.0, 60.0);
    const int logged = Count(v, SV::kLog);
    Expect("lasting: logged at first", logged >= 25 && logged <= 35, true);
    Expect("lasting: then not", Count(Run(s, &t, 20.0, 10.0, 60.0), SV::kLog), 0);
  }
  {
    // The session's cap.
    SlowScreen s;
    double t = 0.0;
    s.Frame(t, 60.0);
    uint32_t logged = 0;
    uint64_t capped = 0;
    for (int i = 0; i < 700; ++i) {
      Run(s, &t, 60.0, 60.0, 60.0);
      const std::vector<SV> v = Run(s, &t, 2.0, 3.0, 60.0);
      logged += uint32_t(Count(v, SV::kLog));
      capped += uint64_t(Count(v, SV::kCapped));
    }
    Expect("slow cap", logged, kMaxSlowLines);
    Expect("slow capped", capped > 0, true);
  }
}

void TestSlowCause() {
  // A replay at the game's 30 fps, the render thread's frames filled by their swaps' waits.
  WindowFacts paced;
  paced.window_ms = 1000.0;
  paced.game_worked_ms = 56.0;
  paced.game_cpu_ms = 55.9;
  paced.render_ms = 986.3;
  paced.render_cpu_ms = 69.0;
  paced.render_swap_ms = 900.0;
  ExpectHas("slow: paced render frames", SlowCause(paced), "none of the game's threads");
  paced.render_swap_ms = 0.0;
  Expect("slow: render blocked elsewhere", SlowCause(paced), std::string("the game's render thread (blocked)"));
  WindowFacts f;
  f.window_ms = 1000.0;
  f.game_worked_ms = 900.0;
  f.game_cpu_ms = 880.0;
  f.render_ms = 40.0;
  f.render_cpu_ms = 30.0;
  f.command_cpu_ms = 30.0;
  Expect("slow: game busy", SlowCause(f), std::string("the game thread (busy)"));
  f.game_cpu_ms = 100.0;
  Expect("slow: game blocked", SlowCause(f), std::string("the game thread (blocked)"));
  f.slow_open_ms = 700.0;
  Expect("slow: opens first", SlowCause(f), std::string("slow file opens, the game thread (blocked)"));
  WindowFacts q;
  q.window_ms = 1000.0;
  q.game_worked_ms = 100.0;
  q.game_cpu_ms = 90.0;
  ExpectHas("slow: nobody", SlowCause(q), "none of the game's threads");
  q.gpu_wait_ms = 500.0;
  Expect("slow: gpu", SlowCause(q), std::string("waiting for the GPU"));
  q.gpu_wait_ms = 0.0;
  q.render_ms = 800.0;
  q.render_cpu_ms = 780.0;
  Expect("slow: render", SlowCause(q), std::string("the game's render thread (busy)"));
}

void TestStageClock() {
  using namespace fm4::save_timing;
  // The database part: outer 0-500 ms; change log 1-61; tables 61-461 with serialise 361-460 inside, deflate
  // 370-440 and a write 450-455 inside that; the change log again 461-499.
  StageClock c;
  Expect("enter outer", c.Enter(kRest, 0.0), true);
  c.Enter(kChangeLog, 1.0);
  c.Leave(61.0);
  c.Enter(kTables, 61.0);
  c.Enter(kSerialise, 361.0);
  c.Enter(kDeflate, 370.0);
  c.Leave(440.0);
  c.Enter(kWrite, 450.0);
  c.Leave(455.0);
  c.Leave(460.0);
  Expect("not outer yet", c.Leave(461.0), false);
  c.Enter(kChangeLog, 461.0);
  c.Leave(499.0);
  Expect("outer", c.Leave(500.0), true);
  ExpectNear("total", c.total_ms(), 500.0);
  ExpectNear("rest", c.ms(kRest), 2.0);
  ExpectNear("change log", c.ms(kChangeLog), 98.0);
  ExpectNear("tables", c.ms(kTables), 301.0);
  ExpectNear("serialise", c.ms(kSerialise), 24.0);
  ExpectNear("deflate", c.ms(kDeflate), 70.0);
  ExpectNear("write", c.ms(kWrite), 5.0);
  Expect("encrypt not entered", c.entered(kEncrypt), false);
  double sum = 0.0;
  for (int s = 0; s < kStageCount; ++s) sum += c.ms(Stage(s));
  ExpectNear("stages add up", sum, c.total_ms());
  // The profile file part after it: one line for both.
  StageClock p;
  p.Enter(kRest, 600.0);
  p.Enter(kProfileFile, 600.5);
  p.Leave(603.0);
  p.Leave(604.0);
  c.Add(p);
  ExpectNear("merged total", c.total_ms(), 504.0);
  ExpectNear("merged rest", c.ms(kRest), 3.5);
  Expect("list", c.List(),
         std::string("change log 98.0 ms, tables copied 301.0 ms, serialise 24.0 ms, deflate 70.0 ms, file write "
                     "5.0 ms, profile file 2.5 ms, rest 3.5 ms"));
  // Too deep: the time stays with the stage around it.
  StageClock d;
  d.Enter(kRest, 0.0);
  for (int i = 1; i < StageClock::kMaxDepth; ++i) d.Enter(kWrite, 0.0);
  Expect("too deep", d.Enter(kDeflate, 0.0), false);
  for (int i = 1; i < StageClock::kMaxDepth; ++i) d.Leave(1.0);
  Expect("deep outer", d.Leave(1.0), true);
  ExpectNear("deep write", d.ms(kWrite), 1.0);
  ExpectNear("deep deflate", d.ms(kDeflate), 0.0);
}

void TestPath() {
  Expect("plain", LogPath("game:\\Media\\audio\\Music\\song04.xma"),
         std::string("game:\\Media\\audio\\Music\\song04.xma"));
  Expect("profile id", LogPath("\\Device\\Content\\E0000123456789AB\\4D5309C9\\00000002\\pack"),
         std::string("\\Device\\Content\\<profile>\\4D5309C9\\00000002\\pack"));
  Expect("trailing", LogPath("a/"), std::string("a/"));
  Expect("empty", LogPath(""), std::string(""));
}

}  // namespace

int main() {
  TestRule();
  TestThirtyFps();
  TestHighRate();
  TestCap();
  TestCause();
  TestPack();
  TestPath();
  TestSlowScreen();
  TestSlowCause();
  TestStageClock();
  if (g_failed) {
    std::printf("%d failed\n", g_failed);
    return 1;
  }
  std::printf("all passed\n");
  return 0;
}
