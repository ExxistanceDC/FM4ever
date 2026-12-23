// Unit test of SELECT on the mode select: when SELECT opens OPTIONS, and when SELECT inside the OPTIONS
// it opened goes on to the career home (game\mode_select_options_gate.h), and where the OPTIONS prompt
// goes (app\options_prompt_layout.h); and where FM4ever's version goes on the mode select's bar and the
// title (app\options_prompt_layout.h, app\title_version_layout.h). Built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_mode_select_options_test
//   out\fm4\fm4_mode_select_options_test.exe        (exit code 0 = every case passed)
#include <cmath>
#include <cstdio>

#include "app/options_prompt_layout.h"
#include "app/title_version_layout.h"
#include "game/mode_select_options_gate.h"

namespace {

int g_failed = 0;

void Expect(const char* what, bool ok) {
  if (ok) return;
  ++g_failed;
  std::printf("FAIL %s\n", what);
}

void Near(const char* what, float got, float want) {
  if (std::abs(got - want) < 0.01f) return;
  ++g_failed;
  std::printf("FAIL %s: got %.3f, want %.3f\n", what, got, want);
}

using fm4::mode_select_options::PressGate;

// Frames 16 ms apart from `from`; SELECT down in [down_from, down_to). Returns how many times it fired.
int Run(PressGate& gate, int64_t from, int frames, int64_t down_from, int64_t down_to, bool can_offer = true,
        int64_t* last = nullptr) {
  int fired = 0;
  for (int i = 0; i < frames; ++i) {
    const int64_t t = from + int64_t(i) * 16;
    bool offered = false;
    if (gate.Frame(t, t >= down_from && t < down_to, can_offer, &offered)) ++fired;
    if (last) *last = t;
  }
  return fired;
}

void GateCases() {
  {
    // A press on the screen opens once, however long it is held.
    PressGate g;
    Expect("a tap opens", Run(g, 0, 60, 400, 500) == 1);
    PressGate h;
    Expect("held 3 s opens once", Run(h, 0, 300, 400, 3400) == 1);
  }
  {
    // SELECT already held as the mode select comes up (back from My Profile or the career home) does nothing until
    // it is let go and pressed again.
    PressGate g;
    Expect("held from before: nothing", Run(g, 0, 60, 0, 2000) == 0);
    Expect("then a new press opens", Run(g, 960, 60, 1300, 1400) == 1);
  }
  {
    // After it opens, the screen is leaving: a second press before it has gone does nothing.
    PressGate g;
    Expect("first press", Run(g, 0, 40, 100, 200) == 1);
    Expect("second press while leaving", Run(g, 640, 40, 700, 800) == 0);
    // Back after a gap (My Profile, then B B): offered again, a new press opens.
    bool offered = false;
    g.Frame(5000, false, true, &offered);
    Expect("offered when back", offered);
    Expect("a press when back opens", Run(g, 5016, 40, 5200, 5300) == 1);
  }
  {
    // The screen never went (3 s with its input running): offered again.
    PressGate g;
    int64_t t = 0;
    Run(g, 0, 100, 100, 200, true, &t);  // opens at 112, frames to 1584
    bool offered = true;
    g.Frame(t + 16, false, true, &offered);
    Expect("not offered while leaving", !offered);
    Run(g, t + 32, 120, -1, -1, true, &t);  // to 3536
    g.Frame(t + 16, false, true, &offered);
    Expect("offered after 3 s", offered);
  }
  {
    // Not offered (Free Play's sub list, a popup): no prompt, SELECT does nothing.
    PressGate g;
    bool offered = true;
    g.Frame(0, false, false, &offered);
    Expect("not offered: no prompt", !offered);
    Expect("not offered: SELECT does nothing", Run(g, 16, 60, 300, 400, false) == 0);
    Expect("offered again: a press opens", Run(g, 976, 60, 1300, 1400) == 1);
  }
}

using fm4::mode_select_options::OptionsRoute;
using Home = OptionsRoute::Home;

void RouteCases() {
  {
    // SELECT (home) in OPTIONS after the opening press was let go: back on the mode select (after a gap), the career
    // home opens, once.
    OptionsRoute r;
    r.Opened(1000);
    Expect("route while My Profile shows", r.active());
    Expect("home on the route", r.OnHome(4000, false) == Home::kHome);
    Expect("career home on the way back", r.ModeSelect(4300, true));
    Expect("route over", !r.active());
    Expect("only once", !r.ModeSelect(4316, false) && !r.ModeSelect(9000, true));
  }
  {
    // The SELECT that opened OPTIONS, still held as My Profile reads it: nothing (one press never opens OPTIONS and
    // goes home); once let go, the next press goes home.
    OptionsRoute r;
    r.Opened(1000);
    Expect("opening press held: nothing", r.OnHome(1300, true) == Home::kHeld);
    Expect("held, read again: still nothing", r.OnHome(2500, true) == Home::kHeld);
    Expect("no career home after a held press", !r.ModeSelect(2600, true));
    OptionsRoute s;
    s.Opened(1000);
    s.OnHome(1300, true);
    Expect("let go, pressed again: home", s.OnHome(3000, false) == Home::kHome);
    Expect("and the career home follows", s.ModeSelect(3300, true));
  }
  {
    // B B: back on the mode select with no home - nothing opens, the route is over, a later SELECT is not its.
    OptionsRoute r;
    r.Opened(1000);
    Expect("B B: nothing opens", !r.ModeSelect(6000, true));
    Expect("B B: route over", !r.active());
    Expect("SELECT elsewhere afterwards: not the route's", r.OnHome(9000, false) == Home::kNotOurs);
  }
  {
    // The mode select's own frames right after SELECT (no gap yet) keep the route.
    OptionsRoute r;
    r.Opened(1000);
    Expect("frames after SELECT: no career home", !r.ModeSelect(1016, false));
    Expect("frames after SELECT: route kept", r.active());
    // ... and 3 s on with no gap (the screen never went) end it.
    r.ModeSelect(4100, false);
    Expect("never went: route over after 3 s", !r.active());
  }
  {
    // The way back took over 5 s: no career home then (something else happened).
    OptionsRoute r;
    r.Opened(1000);
    r.OnHome(2000, false);
    Expect("late: no career home", !r.ModeSelect(7100, true));
  }
  {
    // Off the route, SELECT is the game's own.
    OptionsRoute r;
    Expect("no route: SELECT is the game's", r.OnHome(500, false) == Home::kNotOurs);
  }
}
using namespace fm4::options_prompt;

void LayoutCases() {
  // The 16:9 frame in a 2560x1440 window: the A quad 64 pixels tall at y 1314 (the mode select's bar).
  const Anchor a{2057.0f / 2560.0f, 1314.0f / 1440.0f, 2121.0f / 2560.0f, 1378.0f / 1440.0f, 16.0f / 9.0f, false};
  Layout l = LayOut(a, 2560.0f, 1440.0f, true);
  Expect("16:9 shown", l.ok);
  Near("16:9 scale", l.s, 2.0f);
  Near("16:9 label end", l.label_right, 2057.0f - 27.0f);
  Near("16:9 label top", l.label_cap_top, 1314.0f + 20.5f);
  Near("16:9 picture top", l.picture_top, 1314.0f);
  Near("16:9 picture height", l.picture_height, 64.0f);
  Near("16:9 picture left", PictureLeft(l, 1920.0f, 1.0f), 1920.0f - 13.0f - 64.0f);
  // The same frame letterboxed in a 3440x1440 window: 440 pixels of bar at each side.
  l = LayOut(a, 3440.0f, 1440.0f, true);
  Near("letterboxed label end", l.label_right, 440.0f + 2057.0f - 27.0f);
  Near("letterboxed scale", l.s, 2.0f);
  // Stretched to the window when the presenter does not letterbox.
  l = LayOut(a, 3440.0f, 1440.0f, false);
  Near("stretched label end", l.label_right, 2057.0f / 2560.0f * 3440.0f - 27.0f);
  // A 16:10 window (1920x1200) with the 16:9 frame letterboxed: bars of 60 rows above and below.
  l = LayOut(a, 1920.0f, 1200.0f, true);
  Near("16:10 scale", l.s, 1.5f);
  Near("16:10 picture top", l.picture_top, 60.0f + 1314.0f * 0.75f);
  // A wide frame (21:9) filling a 3440x1440 window.
  const Anchor w{2497.0f / 3440.0f, 1314.0f / 1440.0f, 2561.0f / 3440.0f, 1378.0f / 1440.0f, 3440.0f / 1440.0f, false};
  l = LayOut(w, 3440.0f, 1440.0f, true);
  Near("21:9 label end", l.label_right, 2497.0f - 27.0f);
  // The keyboard's long key: half a unit further left, the picture a unit lower, the label where it was.
  Anchor k = a;
  k.long_key = true;
  l = LayOut(k, 2560.0f, 1440.0f, true);
  Near("long key label end", l.label_right, 2057.0f - 1.0f - 27.0f);
  Near("long key picture top", l.picture_top, 1316.0f);
  Near("long key label top", l.label_cap_top, 1334.5f);
  // No prompt for an anchor in the frame's upper half or of no size.
  Anchor up = a;
  up.y0 = 0.3f;
  up.y1 = 0.35f;
  Expect("upper half: none", !LayOut(up, 2560.0f, 1440.0f, true).ok);
  Anchor flat = a;
  flat.y1 = flat.y0;
  Expect("no size: none", !LayOut(flat, 2560.0f, 1440.0f, true).ok);
}

// FM4ever's version at the mode select bar's left end (app\options_prompt_layout.h).
void VersionBarCases() {
  // 16:9 at 2560x1440: under the logo's left edge, 176 (88 units at 2 pixels a unit), on OPTIONS' line.
  const Anchor a{2057.0f / 2560.0f, 1314.0f / 1440.0f, 2121.0f / 2560.0f, 1378.0f / 1440.0f, 16.0f / 9.0f, false};
  Layout l = LayOut(a, 2560.0f, 1440.0f, true);
  Near("16:9 version left", l.version_left, 176.0f);
  // Letterboxed in a 3440x1440 window: 440 pixels of bar first.
  Near("letterboxed version left", LayOut(a, 3440.0f, 1440.0f, true).version_left, 440.0f + 176.0f);
  // A 16:10 window (1280x800, the Deck) with a 16:10 frame: columns as drawn, 88 of 1280.
  Anchor d = a;
  d.frame_aspect = 1.6f;
  Near("16:10 version left", LayOut(d, 1280.0f, 800.0f, true).version_left, 88.0f);
  // A wide frame (3440x1440, k = 1.34375) whose left third is squeezed about P = 129.4: 88 / k + P (1 - 1 / k)
  // = 98.6 of the frame's 1280, 265 pixels (the design's measure of the logo there).
  const float k = 3440.0f / 1440.0f / (16.0f / 9.0f);
  Anchor w{2934.0f / 3440.0f, 1314.0f / 1440.0f, 2998.0f / 3440.0f, 1378.0f / 1440.0f, 3440.0f / 1440.0f, false};
  w.left_a = 1.0f / k;
  w.left_b = 129.4f * (1.0f - 1.0f / k);
  Near("21:9 version left", std::round(LayOut(w, 3440.0f, 1440.0f, true).version_left), 265.0f);
  // Which text: the full one with room, the short one when only it fits, none when neither does (a picture at 1000:
  // room 1000 - 80 - 176 = 744 pixels).
  Expect("room: full", ChooseVersion(l, 520.0f, 165.0f, 1000.0f) == VersionText::kFull);
  Expect("full just fits", ChooseVersion(l, 744.0f, 165.0f, 1000.0f) == VersionText::kFull);
  Expect("no room for full: short", ChooseVersion(l, 745.0f, 165.0f, 1000.0f) == VersionText::kShort);
  Expect("no room: none", ChooseVersion(l, 520.0f, 165.0f, 400.0f) == VersionText::kNone);
  Expect("picture left of the version: none", ChooseVersion(l, 520.0f, 165.0f, 100.0f) == VersionText::kNone);
  Layout off;
  Expect("no layout: none", ChooseVersion(off, 1.0f, 1.0f, 5000.0f) == VersionText::kNone);
}

// FM4ever's version in the title's bottom-right corner (app\title_version_layout.h); capitals 8.91 tall.
void VersionTitleCases() {
  using fm4::title_version::CornerOf;
  constexpr float cap = 8.91f;
  // 16:9 at 2560x1440: ink ending 30 pixels in, the baseline 24 pixels up (the design: 2530, capitals from 1398).
  auto c = CornerOf(2560.0f, 1440.0f, 1.0f, cap);
  Expect("title 16:9 shown", c.ok);
  Near("title 16:9 scale", c.s, 2.0f);
  Near("title 16:9 right", c.right, 2530.0f);
  Near("title 16:9 capitals", c.cap_top, 1440.0f - 24.0f - 17.82f);
  // The player's 3440x1440 with the title as wide as the window (k = 1.34375): the frame's own corner.
  c = CornerOf(3440.0f, 1440.0f, 3440.0f / 1440.0f / (16.0f / 9.0f), cap);
  Near("title 21:9 right", c.right, 3410.0f);
  Near("title 21:9 capitals", c.cap_top, 1440.0f - 24.0f - 17.82f);
  // 32:9 (5120x1440, k = 2).
  Near("title 32:9 right", CornerOf(5120.0f, 1440.0f, 2.0f, cap).right, 5090.0f);
  // The title at 16:9 in a 3440x1440 window (no wide art): the 16:9 frame's corner, 440 pixels in.
  Near("title letterboxed right", CornerOf(3440.0f, 1440.0f, 1.0f, cap).right, 440.0f + 2530.0f);
  // Below 16:9 (the Deck's 1280x800, factor 0.9): the title laid out taller, no dark corner - none.
  Expect("title 16:10: none", !CornerOf(1280.0f, 800.0f, 0.9f, cap).ok);
  // A 16:10 window with the frame kept 16:9 (ASPECT RATIO 16:9: factor 1): the 16:9 frame's corner, 40 rows of bar
  // above and below.
  c = CornerOf(1280.0f, 800.0f, 1.0f, cap);
  Near("title 16:9 in 16:10 scale", c.s, 1.0f);
  Near("title 16:9 in 16:10 right", c.right, 1265.0f);
  Near("title 16:9 in 16:10 capitals", c.cap_top, 760.0f - 12.0f - 8.91f);
  Expect("title no window: none", !CornerOf(0.0f, 0.0f, 1.0f, cap).ok);
  // A version of three parts keeps its size; a hotfix's four parts fit the same width, the baseline unmoved.
  using fm4::title_version::FittedCap;
  Near("title version of three parts", FittedCap(cap, 81.2f), cap);
  const float small = FittedCap(cap, 89.8f);
  Near("title version of four parts", 89.8f * small / cap, 81.0f);
  Near("title version of four parts, baseline", CornerOf(2560.0f, 1440.0f, 1.0f, small).cap_top + small * 2.0f,
       1440.0f - 24.0f);
}

}  // namespace

int main() {
  GateCases();
  RouteCases();
  LayoutCases();
  VersionBarCases();
  VersionTitleCases();
  if (g_failed) {
    std::printf("%d failed\n", g_failed);
    return 1;
  }
  std::printf("all passed\n");
  return 0;
}
