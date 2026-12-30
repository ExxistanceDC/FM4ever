// Unit test of the new version's notice (update_notice_layout.h): where it goes on the mode select at each screen shape,
// and when it shows. Built only when asked for (fm4/CMakeLists.txt); exit code 0 = every case passed.
#include <cstdio>
#include <string>

#include "app/update_notice_layout.h"

using namespace fm4::update_notice;
using Phase = Timing::Phase;

static int g_failed = 0;

static void Expect(const std::string& what, bool ok) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++g_failed;
}

// The achievement pop-up's height rule (achievement_toast_art.cpp HeightFor).
static float Height(float display_h) { return std::max(24.0f, 2.0f * std::round(display_h * 0.07f * 0.5f)); }

static void Places() {
  const struct {
    const char* what;
    float w, h;
  } shapes[] = {{"16:9 1280x720", 1280, 720},  {"16:9 1920x1080", 1920, 1080}, {"16:9 3840x2160", 3840, 2160},
                {"21:9 3440x1440", 3440, 1440}, {"32:9 5120x1440", 5120, 1440}, {"16:10 1280x800", 1280, 800},
                {"16:10 1920x1200", 1920, 1200}, {"4:3 1280x960", 1280, 960}};
  for (const auto& d : shapes) {
    const float s = std::min(d.h / 720.0f, d.w / 1280.0f), origin = d.h * 0.5f - 360.0f * s;
    const float height = Height(d.h), top = TopOf(d.w, d.h, height), bottom = top + height;
    const float middle = top + height * 0.5f, logo = origin + 0.5f * (kLogoTop + kLogoBottom) * s;
    Expect(std::string(d.what) + ": on the logo's line, on the screen, clear of the rule",
           std::abs(middle - logo) <= 1.0f && top > 0.0f && bottom < origin + kRuleTop * s - 8.0f * s);
  }
}

// Steps a Timing at 60 frames a second from `from` to `to`; the phase at the end.
static Phase Run(Timing& t, double from, double to, Timing::Now n, double lasts = 6.4) {
  Phase p = Phase::kWaiting;
  for (double now = from; now < to; now += 1.0 / 60.0) p = t.Step(now, n, lasts);
  return p;
}

static void Times() {
  const Timing::Now clear{true, true, true}, covered{true, false, true}, gone{false, false, true}, undrawn{true, true, false};
  {
    Timing t;
    Expect("waits for the screen to settle", Run(t, 0.0, 1.4, clear) == Phase::kWaiting);
    Expect("then shows", Run(t, 1.4, 1.7, clear) == Phase::kShowing);
    Expect("stays its time", Run(t, 1.7, 7.7, clear) == Phase::kShowing);
    Expect("and goes by itself", Run(t, 7.7, 8.2, clear) == Phase::kOver);
    Expect("for good", Run(t, 8.2, 60.0, clear) == Phase::kOver);
  }
  {
    Timing t;
    Expect("never over a pop-up, a movie, the guide or an achievement", Run(t, 0.0, 30.0, covered) == Phase::kWaiting);
    Expect("settles again after it", Run(t, 30.0, 31.4, clear) == Phase::kWaiting && Run(t, 31.4, 31.7, clear) == Phase::kShowing);
  }
  {
    Timing t;
    Expect("waits for its pictures", Run(t, 0.0, 10.0, undrawn) == Phase::kWaiting && Run(t, 10.0, 10.1, clear) == Phase::kShowing);
  }
  {
    Timing t;
    Run(t, 0.0, 2.5, clear);
    Expect("goes when the player leaves the screen", Run(t, 2.5, 2.9, gone) == Phase::kLeaving && Run(t, 2.9, 3.2, gone) == Phase::kOver);
    Expect("too soon to count as told", !t.Told(3.2));
  }
  {
    Timing t;
    Run(t, 0.0, 1.0, clear);
    Run(t, 1.0, 1.3, covered);
    Expect("slow frames don't hold it back", Run(t, 1.3, 1.6, clear) == Phase::kShowing);
    Run(t, 1.6, 1.9, gone);
    Expect("nor take it away", Run(t, 1.9, 2.5, clear) == Phase::kShowing);
  }
  {
    Timing t;
    Run(t, 0.0, 1.0, clear);
    Run(t, 1.0, 1.6, covered);
    Expect("a longer break starts the wait again", Run(t, 1.6, 3.0, clear) == Phase::kWaiting && Run(t, 3.0, 3.3, clear) == Phase::kShowing);
  }
  {
    Timing t;
    Run(t, 0.0, 4.5, clear);
    Expect("told once it could be read", t.Told(4.5));
    Run(t, 4.5, 5.0, gone);
    Expect("and stays told when the player then leaves", t.Told(5.0));
  }
  {
    Timing t;
    Run(t, 0.0, 2.5, clear);
    Expect("something opening over it doesn't stop it", Run(t, 2.5, 4.0, covered) == Phase::kShowing);
  }
}

static void Opening() {
  const double lasts = 6.4;
  Expect("starts as a thin line", Openness(0.0, lasts) == kLine);
  Expect("open once it has come in", Openness(kOpenTime, lasts) > 0.998f && Openness(lasts * 0.5, lasts) == 1.0f);
  Expect("whole until it goes", Openness(lasts - kCloseTime, lasts) > 0.998f);
  Expect("and a thin line at the end", Openness(lasts, lasts) == kLine);
  bool grows = true, shrinks = true;
  for (double t = 0.0; t + 0.01 <= kOpenTime; t += 0.01) grows = grows && Openness(t + 0.01, lasts) > Openness(t, lasts);
  for (double t = lasts - kCloseTime; t + 0.01 <= lasts; t += 0.01) shrinks = shrinks && Openness(t + 0.01, lasts) < Openness(t, lasts);
  Expect("only ever growing as it comes, shrinking as it goes", grows && shrinks);
}

int main() {
  Places();
  Opening();
  Times();
  std::printf(g_failed ? "%d FAILED\n" : "update notice: all cases passed\n", g_failed);
  return g_failed ? 1 : 0;
}
