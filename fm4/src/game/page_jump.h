// LB / RB a page at a time in FM4's vertical lists.
//
// FM4 already pages some of its lists with LB / RB (the make, car and track
// selects and other carousels, the career's event list, the load / save pop-ups):
// the list control's own fast scroll. game\page_jump.cpp lends that same fast
// scroll to the vertical lists whose screen leaves LB and RB free (and short menus
// too, two rows a jump). This header is the pure logic (no game state): the step
// FM4's fast scroll takes and when a press pages; page_jump_test.cpp checks it.
#pragma once

#include <algorithm>
#include <cstdint>

namespace fm4::page_jump {

// The list's LIST_STYLE (the scene's, less one; the list's step pair, table 0x8204B918).
enum Style : int32_t {
  kStyleNone = -1,       // the screen steps the list itself
  kStyleLeftRight = 0,
  kStyleUpDown = 1,
  kStyleShoulders = 2,   // LB / RB step it (a tab row)
  kStyleTriggers = 3,
  kStyleRightStick = 4,  // right stick up / down
};

// A list control as the hook reads it (ForzaUI::CAnimatedScrollingListCtrl; offsets in page_jump.cpp).
struct List {
  int32_t selected = -1;    // the focused row, -1 none
  int32_t count = 0;        // rows in its data
  int32_t visible = 0;      // rows on the screen at once (its row slots)
  int32_t amount = 0;       // the scene's fast-scroll amount (LONG_FAST_SCROLL_AMOUNT), 0 none
  int32_t first = -1;       // the first row the focus may take, -1 = row 0
  int32_t last = -1;        // the last, -1 = the last row
  int32_t style = kStyleNone;
  bool vertical_screen = false;  // a screen known to step it with up / down (page_jump.cpp: kVerticalScreens, the
                                 // career home)
};

// The rows a jump moves in a list
// whose rows all fit on the screen.
constexpr int32_t kShortListJumpRows = 2;

// The rows a jump moves: in a list longer than the screen, a page - the scene's own fast-scroll amount where it sets
// one, else the rows on the screen (what FM4's fast-scroll set-up, sub_82624D50, gives a list); in a list that fits
// on the screen (or has no row slots counted), kShortListJumpRows.
inline int32_t Page(const List& l) {
  if (l.visible <= 0 || l.count <= l.visible) return kShortListJumpRows;
  return l.amount > 0 ? l.amount : l.visible;
}

// The row FM4's fast scroll (sub_82627468, its step sub_82624DB8 / sub_82624DC8) lands on from `selected`: a page
// on (next) or back, kept within first..last. FM4's lists do not wrap (the control's wrap flag is never set), so a
// jump stops at the first or last row, as a single step does.
inline int32_t Target(const List& l, bool next) {
  const int32_t lo = l.first == -1 ? 0 : l.first;
  const int32_t hi = l.last == -1 ? l.count - 1 : l.last;
  const int32_t to = next ? l.selected + Page(l) : l.selected - Page(l);
  return std::max(lo, std::min(to, hi));
}

// More rows than fit on the screen.
inline bool Scrolls(const List& l) { return l.visible > 0 && l.count > l.visible; }

// A row to go to: at least two rows.
inline bool Movable(const List& l) { return l.count > 1; }

// Up and down move its focus: a screen known to step it with up / down, or its own step pair is up / down (or the
// right stick's).
inline bool Vertical(const List& l) {
  return l.vertical_screen || l.style == kStyleUpDown || l.style == kStyleRightStick;
}

// What a press on a list comes to.
enum class Verdict : uint8_t {
  kJump,        // pages (FM4's fast scroll, through the hook)
  kGameOwn,     // the list has FM4's own LB / RB fast scroll: the game pages it itself, as before
  kNotVertical, // left / right (a carousel), a tab row, or a screen not known to step it up and down: untouched
  kShort,       // one row or none: nowhere to go
  kTaken,       // something else on the screen reads LB / RB: the press keeps its meaning there
  kTooNew,      // the list has not had the controller long enough to know what else reads LB / RB
  kNone,        // no press
};

struct Press {
  int direction = 0;            // -1 a page back (LB), +1 on (RB), 0 none
  bool game_own = false;        // the list has FM4's fast scroll set up
  bool shoulders_read = false;  // other game code read LB / RB within kTakenWindowMs
  int64_t list_known_ms = 0;    // how long the list has had input without a gap
};

// Other code that read LB / RB this recently means the buttons do something on the screen.
constexpr int64_t kTakenWindowMs = 300;
// A list pages only after this long with the controller, so a screen's own readers have been seen (they read every
// frame the screen has the controller, pressed or not).
constexpr int64_t kKnownMs = 150;
// A list not given input for this long starts again (another screen had the controller meanwhile).
constexpr int64_t kGapMs = 500;

inline Verdict Decide(const List& l, const Press& p) {
  if (p.direction == 0) return Verdict::kNone;
  if (p.game_own) return Verdict::kGameOwn;
  if (!Vertical(l)) return Verdict::kNotVertical;
  if (!Movable(l)) return Verdict::kShort;
  if (p.shoulders_read) return Verdict::kTaken;
  if (p.list_known_ms < kKnownMs) return Verdict::kTooNew;
  return Verdict::kJump;
}

inline const char* Name(Verdict v) {
  switch (v) {
    case Verdict::kJump:
      return "pages";
    case Verdict::kGameOwn:
      return "FM4's own page jump";
    case Verdict::kNotVertical:
      return "not a vertical list";
    case Verdict::kShort:
      return "one row";
    case Verdict::kTaken:
      return "LB / RB used on this screen";
    case Verdict::kTooNew:
      return "list just opened";
    default:
      return "no press";
  }
}

}  // namespace fm4::page_jump
