// Unit test of the menus' LB / RB page jump (game\page_jump.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_page_jump_test
//   out\fm4\fm4_page_jump_test.exe        (exit code 0 = every case passed)
//
// The step is a model of FM4's own fast scroll (sub_82627468 with the list's controller, sub_82624DB8 /
// sub_82624DC8): a page on or back, clamped to the rows the focus may take; the decision is when a press pages.
#include <cstdio>

#include "game/page_jump.h"

using namespace fm4::page_jump;

namespace {

int g_failed = 0;

void Expect(const char* what, long long got, long long want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got %lld, want %lld\n", what, got, want);
}
void Expect(const char* what, Verdict got, Verdict want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got %s, want %s\n", what, Name(got), Name(want));
}

// A vertical options page: 30 rows, 9 on the screen.
List Options(int32_t selected) {
  List l;
  l.selected = selected;
  l.count = 30;
  l.visible = 9;
  l.style = kStyleNone;
  l.vertical_screen = true;
  return l;
}

Press Rb() {
  Press p;
  p.direction = 1;
  p.list_known_ms = 1000;
  return p;
}

}  // namespace

int main() {
  // The page: the rows on the screen, or the scene's own amount.
  List l = Options(0);
  Expect("page = rows on the screen", Page(l), 9);
  l.amount = 5;
  Expect("page = the scene's amount", Page(l), 5);

  // Steps, clamped at both ends (no wrap).
  l = Options(0);
  Expect("RB from the top", Target(l, true), 9);
  Expect("LB from the top stays", Target(l, false), 0);
  l.selected = 4;
  Expect("LB near the top stops at row 0", Target(l, false), 0);
  l.selected = 12;
  Expect("LB mid-list", Target(l, false), 3);
  Expect("RB mid-list", Target(l, true), 21);
  l.selected = 25;
  Expect("RB near the end stops at the last row", Target(l, true), 29);
  l.selected = 29;
  Expect("RB at the end stays", Target(l, true), 29);
  // A range the focus may take (first / last set).
  l = Options(5);
  l.first = 2;
  l.last = 20;
  Expect("LB stops at the first row allowed", Target(l, false), 2);
  l.selected = 15;
  Expect("RB stops at the last row allowed", Target(l, true), 20);
  // From the top to the bottom of 30 rows: 0, 9, 18, 27, 29.
  l = Options(0);
  int presses = 0;
  while (l.selected != 29 && presses < 10) {
    l.selected = Target(l, true);
    ++presses;
  }
  Expect("RB presses from the top to the end", presses, 4);

  // When a press pages.
  l = Options(3);
  Press p = Rb();
  Expect("free vertical list pages", Decide(l, p), Verdict::kJump);
  p.direction = 0;
  Expect("no press", Decide(l, p), Verdict::kNone);
  p = Rb();
  p.game_own = true;
  Expect("FM4's own fast scroll is left to the game", Decide(l, p), Verdict::kGameOwn);
  p = Rb();
  p.shoulders_read = true;
  Expect("LB / RB read on the screen", Decide(l, p), Verdict::kTaken);
  p = Rb();
  p.list_known_ms = kKnownMs - 1;
  Expect("a list just opened", Decide(l, p), Verdict::kTooNew);
  p = Rb();
  l.count = 1;
  Expect("one row", Decide(l, p), Verdict::kShort);

  // A short menu, every row on the screen (the career home: 7 rows in 9 slots): kShortListJumpRows a press,
  // stopping at the ends.
  l = Options(2);
  l.count = 7;
  Expect("short menu jumps", Decide(l, Rb()), Verdict::kJump);
  Expect("short menu: the jump", Page(l), kShortListJumpRows);
  Expect("short menu: RB two rows", Target(l, true), 4);
  Expect("short menu: LB two rows", Target(l, false), 0);
  l.selected = 5;
  Expect("short menu: RB stops at the last row", Target(l, true), 6);
  l.selected = 6;
  Expect("short menu: RB at the last row stays", Target(l, true), 6);
  l.selected = 1;
  Expect("short menu: LB stops at the first row", Target(l, false), 0);
  l.amount = 5;
  l.selected = 0;
  Expect("short menu: the scene's amount is a page's, not used", Target(l, true), 2);
  // Exactly as many rows as slots: still short.
  l = Options(0);
  l.count = 9;
  Expect("rows = slots: two rows", Target(l, true), 2);
  // No row slots counted: two rows.
  l = Options(1);
  l.count = 5;
  l.visible = 0;
  Expect("no slots: two rows", Page(l), kShortListJumpRows);
  Expect("no slots: RB", Target(l, true), 3);
  // From the top of the career home's 7 rows to its last: 0, 2, 4, 6.
  l = Options(0);
  l.count = 7;
  presses = 0;
  while (l.selected != 6 && presses < 10) {
    l.selected = Target(l, true);
    ++presses;
  }
  Expect("RB presses down a short menu", presses, 3);

  // Vertical or not.
  l = Options(3);
  l.vertical_screen = false;
  Expect("a list its screen steps, screen not known", Decide(l, Rb()), Verdict::kNotVertical);
  l.style = kStyleUpDown;
  Expect("its own step pair up / down", Decide(l, Rb()), Verdict::kJump);
  l.style = kStyleRightStick;
  Expect("its own step pair the right stick up / down", Decide(l, Rb()), Verdict::kJump);
  l.style = kStyleLeftRight;
  Expect("a carousel (left / right)", Decide(l, Rb()), Verdict::kNotVertical);
  l.style = kStyleShoulders;
  Expect("a tab row (LB / RB)", Decide(l, Rb()), Verdict::kNotVertical);
  l.style = kStyleTriggers;
  Expect("LT / RT steps", Decide(l, Rb()), Verdict::kNotVertical);
  l.style = kStyleLeftRight;
  l.vertical_screen = true;
  Expect("a screen that steps it up / down wins over its own pair", Decide(l, Rb()), Verdict::kJump);

  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all cases passed\n");
  return 0;
}
