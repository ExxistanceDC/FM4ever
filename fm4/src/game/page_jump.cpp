// LB / RB jump through FM4's vertical lists (page_jump.h).
//
// FM4's list control has a fast scroll of its own: LB / RB move the focus a page (the rows on the screen) back or
// on, with the scene's FAST_SCROLL event and the shoulder sound; twelve screens switch it on (the make, car and track
// selects and the other carousels, the career's events, the load / save pop-ups, the upgrade shop's first page).
// Here the vertical lists get the same fast scroll, through the game's own step, on a press of LB or RB, where no
// other game code on the screen uses LB / RB (tabs, filters, the photo and replay controls, grids, FM4's own fast
// scroll: those keep their meaning): a page in a list longer than the screen, page_jump::kShortListJumpRows rows in
// one that fits. Lists that move left and right are left as they are. A jump stops at the
// first or last row: FM4's lists do not wrap, its own fast scroll stops there too. The keyboard's [ and ] are LB and
// RB in the menus (app\keyboard_pad.cpp), and other pads' L1 / R1 or L / R are LB / RB to the game.
//
// Three ways a vertical list gets its input, three entry points:
//   - a list handed the screen's leftover input (its own LIST_STYLE up / down, or a screen that steps it with up /
//     down: kVerticalScreens) - the list's input hook;
//   - a CMenuCtrl menu (My Profile's columns) - the menu's input hook; the menu keeps the focus of the column shown,
//     so a jump updates it as the menu's own step does;
//   - the career home (CMainMenu), which steps its menu itself and hands it nothing - its input (hooked in
//     game\thumbnail_render.cpp) calls CareerHomeInput.
//
// How "no other game code uses LB / RB" is known: every menu action is read through one function (below), every
// frame the screen has the controller, pressed or not (a screen's action list, a tab row's step pair, a grid's
// paging, the scene's own input events). A read of LB / RB in the menus' context by other game code within
// page_jump::kTakenWindowMs means the buttons are taken on the screen, and the press is left to the game as it is.
// The list must also have had the controller for kKnownMs, so a screen that reads after its list has been seen. A
// wrong answer can only be "taken" (no jump), never a jump where the screen uses the buttons. One reader is known
// to read without using them and is not counted: the career home's (below).
//
// Guest pieces (default.xex 0.0.4.8, own analysis):
//   ForzaUI::CAnimatedScrollingListCtrl  the list control (ctor sub_8263B990, called by the component factory
//                 sub_824B5288). Vtables: 0x8204D82C at +0, 0x8204D74C at +0x6C, 0x8204D740 at +0x12C (its
//                 IFastScrollController: slot 0 sub_82624DB8 = row + [+0x16C], slot 1 sub_82624DC8 = row - it).
//                 Fields: +0x70 its data model (vtable +4 the row count, +0xC its state, 2 = ready; both take
//                 [+0x74]); +0x78 / +0x7C the first / last row the focus may take (-1: row 0 / the last); +0x14B wrap
//                 (written only by the ctor, 0); +0x150 rows on the screen (its row slots, minus 2 when animated:
//                 init sub_82631520); +0x158 the focused row (-1 none); +0x16C the fast-scroll amount (the scene's
//                 LONG_FAST_SCROLL_AMOUNT); +0x170 LIST_STYLE - 1 (-1 none; its step pairs in table 0x8204B918:
//                 left / right, up / down, LB / RB, LT / RT, right stick up / down); +0x176 takes input; +0x17C the
//                 fast-scroll controller (0 none); +0x180 / +0x184 its back / on actions.
//   sub_82638DE0  the list's input (vtable 0x8204D82C +0x30, its only reference; r3 the list, r4 the input, r3 out
//                 handled): with a focused row, a ready model and +0x176: multi-select, A, its LIST_STYLE's step
//                 pair, then with a controller at +0x17C its two actions -> sub_82627468; unhandled, the focused
//                 row's input and the scene's input events (sub_824B14B0). Screens hand it what their own actions
//                 did not take.
//   sub_82624588 / sub_82624770  a single step back / on (the +0x6C part's vtable +0x1C / +0x20). Screens that
//                 step their list themselves (the list's LIST_STYLE none) call them for their own actions: with up
//                 / down (0x50 / 0x53) CHudOptions (sub_8253D878: every OPTIONS page, FM4ever's PC pages, the pause
//                 menu's HUD page), CLobbyOptions, CSplitscreenLobbyOptions; left / right the car view, the auction
//                 house, the storefronts, the public lobby list; LB / RB the tuning menu's tabs (CTuneMenu).
//   ForzaUI::CMenuCtrl  a menu of columns (vtable 0x82051ED4 at +0, 0x82051DFC at +0x6C, its "part"): part + 0xC0 /
//                 + 0xC4 a stack of 0x14-byte entries (the depths shown), part + 0xD4 (menu + 0x140) the column list
//                 shown, a CAnimatedScrollingListCtrl. Its input sub_8263EA88 (vtable +0x30; r3 the menu, r4 the
//                 input): A -> part +0x24, B -> +0x5C, up / down -> part +0x1C / +0x20 (sub_82645C30 /
//                 sub_82645BA0), the rest to the column list's input (return address 0x8263EBA4). Its step: the
//                 list's single step, then the top stack entry's -0x10 = list part's vtable +0x2C and -0x8 = the
//                 list's vtable +0x64 (sub_82645C30) - the column's focus as the menu keeps it.
//   sub_82554410  ForzaUI::CMainMenu's input, the career home (vtable 0x8203E9C4 +0x24; r3 the screen, r4 the
//                 input). Its action list (14, through sub_82519408): up, down, A, B, left, right, up, down, 0x68,
//                 0x69, X, Y, RB, LB. A match first wakes a faded menu (+0x1D8 set: sub_8254B738, nothing else) or
//                 restarts its idle timer (sub_822D5478(this + 0x180)); then A activates, B backs out, up / down step
//                 its menu ([this + 0x174], a CMenuCtrl, part +0x1C / +0x20); every other match, LB and RB among
//                 them, does nothing more (the shared sub_8252F1A0 after it reads LT, B and Back only). So LB / RB on
//                 the career home only keep its menu awake, as any of those buttons does.
//   sub_82624D50  FM4's fast-scroll set-up: +0x17C = this + 0x12C, +0x16C = +0x150 when 0, actions 0x78 / 0x7B.
//                 Its 12 callers are the screens that page with LB / RB.
//   sub_82627468  (list, on) the fast-scroll step: the controller's slot, clamped to first..last, the scene's
//                 FAST_SCROLL_NEXT / _PREV (string ids at 0x82DC4224 / 0x82DC4218) and the shoulder sound (+0x40
//                 with 0x82E02534 / 0x82E02734; a move of one row the single step's event instead), then the select
//                 (sub_82626E28: the screen hears focus lost and gained, sub_8299B788 3 / 1, as on a single step);
//                 no move at an end: the edge sound (0x82E02758), as a single step there.
//   sub_822D0AC8  every menu action read: (input, context, action, consume) -> sub_822D90E8, 214 callers. The
//                 menus' context is 8; its bindings (sub_823E6388): 0x78 / 0x79 / 0x7A LB pressed / released /
//                 repeating, 0x7B / 0x7C / 0x7D RB (buttons 8 / 9 of the name table at 0x82D5CD68: "lb", "rb").
#include "game/page_jump.h"
#include "app/dev_tools.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <unordered_set>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "game/achievements_menu.h"
#include "game/guest_call.h"
#include "game/my_profile_stats.h"
#include "game/page_jump_menu.h"

REXCVAR_DEFINE_BOOL(fm4_page_jump, true, "FM4",
                    "LB / RB jump through the menus' vertical lists where the screen leaves them free; "
                    "false = the Xbox 360");
FM4_DEV_CVAR_BOOL(fm4_page_jump_log, false, "FM4",
                  "Test aid: log every list that gets the controller (its rows, its jump, what LB / RB would "
                  "do there) and the game code that reads LB / RB in the menus");

REX_EXTERN(__imp__sub_822D0AC8);
REX_EXTERN(__imp__sub_82638DE0);
REX_EXTERN(__imp__sub_8263EA88);
REX_EXTERN(sub_82627468);  // the list's fast-scroll step (list, on)

namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;
using fm4::guest::Store32;
namespace pj = fm4::page_jump;

// CAnimatedScrollingListCtrl.
constexpr uint32_t kListVtable = 0x8204D82C;
constexpr uint32_t kModel = 0x70, kModelKey = 0x74, kFirst = 0x78, kLast = 0x7C;
constexpr uint32_t kListPart = 0x6C;
constexpr uint32_t kControllerSelf = 0x12C;  // its own IFastScrollController
constexpr uint32_t kVisible = 0x150, kSelected = 0x158, kAmount = 0x16C, kStyle = 0x170, kTakesInput = 0x176;
constexpr uint32_t kController = 0x17C;
constexpr uint32_t kModelCount = 0x4, kModelState = 0xC, kModelReady = 2;

// CMenuCtrl.
constexpr uint32_t kMenuPart = 0x6C, kMenuPartVtable = 0x82051DFC;
constexpr uint32_t kMenuStackEnd = 0x6C + 0xC4, kMenuStackBegin = 0x6C + 0xC0, kMenuList = 0x6C + 0xD4;
constexpr uint32_t kMenuInputToList = 0x8263EBA4;  // the menu's input hands its column list the rest

// CMainMenu (the career home).
constexpr uint32_t kHomeMenu = 0x174, kHomeFaded = 0x1D8;

// The menus' input context and its shoulder actions.
constexpr uint32_t kMenuContext = 8;
constexpr uint32_t kLbPressed = 0x78, kRbPressed = 0x7B, kRbRepeating = 0x7D;

// Screens that step their list themselves with up / down (ui_up 0x50 / ui_down 0x53), by where their input hands
// the list the rest (the list input's return address): CHudOptions' sub_8253D878 (bctrl at 0x8253DAC8) - every
// OPTIONS page, FM4ever's PC DISPLAY / PC GRAPHICS / ENHANCEMENTS / KEYBOARD + MOUSE, the pause menu's HUD page;
// CSplitscreenLobbyOptions' sub_825EB228 (bctrl at 0x825EB42C).
constexpr uint32_t kVerticalScreens[] = {0x8253DACC, 0x825EB430};

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// The last read of an LB / RB action by game code (ms; 0 none) and its caller.
std::atomic<int64_t> g_shoulder_read_at{0};
std::atomic<uint32_t> g_shoulder_reader{0};
// Set while the career home's own input runs: its reads of LB / RB do nothing with them (see the top).
thread_local bool t_unused_reads = false;

// The lists that had input lately: since when without a gap, and what was last logged for each.
struct Seen {
  uint32_t list = 0;
  int64_t since = 0, last = 0;
  int logged = -1;    // the Verdict of an RB press last logged (fm4_page_jump_log), -1 none
  bool told = false;  // a press that did not jump was logged
};
std::mutex g_mutex;
std::array<Seen, 16> g_seen;

// `list`'s record, its time without a gap brought up to date.
Seen& Known(uint32_t list, int64_t now) {
  Seen* oldest = &g_seen[0];
  for (Seen& s : g_seen) {
    if (s.list == list) {
      if (now - s.last > pj::kGapMs) s = Seen{list, now, now};
      s.last = now;
      return s;
    }
    if (s.last < oldest->last) oldest = &s;
  }
  *oldest = Seen{list, now, now};
  return *oldest;
}

void NoteShoulderRead(uint32_t caller, uint32_t action, bool pressed) {
  g_shoulder_read_at.store(NowMs(), std::memory_order_relaxed);
  g_shoulder_reader.store(caller, std::memory_order_relaxed);
  if (!REXCVAR_GET(fm4_page_jump_log)) return;
  static std::mutex mutex;
  static std::unordered_set<uint64_t> seen;
  std::lock_guard lock(mutex);
  if (!seen.insert(uint64_t(caller) << 8 | action).second) return;
  const uint32_t kind = (action - kLbPressed) % 3;
  REXLOG_INFO("[page jump] {} {} read by the game at {:08X}{}", action < kRbPressed ? "LB" : "RB",
              kind == 0 ? "press" : (kind == 1 ? "release" : "repeat"), caller, pressed ? " (pressed)" : "");
}

// LB or RB pressed on its own: -1 / +1, else 0 (these reads go past the hook below: not counted).
int Pressed(Guest& g, uint32_t input) {
  const bool lb = (g.Call(__imp__sub_822D0AC8, {input, kMenuContext, kLbPressed, 0}) & 0xFF) != 0;
  const bool rb = (g.Call(__imp__sub_822D0AC8, {input, kMenuContext, kRbPressed, 0}) & 0xFF) != 0;
  return lb == rb ? 0 : (rb ? 1 : -1);
}

// The list as the hook needs it; false when it has no focused row or its data is not ready (as its input tests;
// `takes_input` its +0x176 too, which a menu's own step does not need).
bool Read(Guest& g, uint32_t list, bool takes_input, pj::List* l) {
  const uint8_t* base = g.base();
  if (!list || Load32(base, list) != kListVtable) return false;
  l->selected = int32_t(Load32(base, list + kSelected));
  const uint32_t model = Load32(base, list + kModel);
  if (l->selected == -1 || !model || (takes_input && !base[list + kTakesInput])) return false;
  const uint32_t key = Load32(base, list + kModelKey);
  if (g.CallVirtual(model, kModelState, {model, key}) != kModelReady) return false;
  l->count = int32_t(g.CallVirtual(model, kModelCount, {model, key}));
  l->visible = int32_t(Load32(base, list + kVisible));
  l->amount = int32_t(Load32(base, list + kAmount));
  l->first = int32_t(Load32(base, list + kFirst));
  l->last = int32_t(Load32(base, list + kLast));
  l->style = int32_t(Load32(base, list + kStyle));
  return true;
}

// The game's fast-scroll step on `list` by page_jump::Page rows, its own controller lent for the call.
void Jump(Guest& g, uint32_t list, const pj::List& l, int direction, const char* where) {
  uint8_t* base = g.base();
  const uint32_t amount = Load32(base, list + kAmount);
  Store32(base, list + kController, list + kControllerSelf);
  Store32(base, list + kAmount, uint32_t(pj::Page(l)));
  g.Call(sub_82627468, {list, direction > 0 ? 1u : 0u});
  Store32(base, list + kController, 0);
  Store32(base, list + kAmount, amount);
  const int32_t now = int32_t(Load32(base, list + kSelected));
  const int32_t expected = pj::Target(l, direction > 0);
  REXLOG_INFO("[page jump] {} in {}: list {:08X} row {} -> {} of {} (a jump of {}){}", direction > 0 ? "RB" : "LB",
              where, list, l.selected, now, l.count, pj::Page(l),
              now == expected ? "" : fmt::format(" - expected row {}", expected));
}

// A CMenuCtrl's step done its way: after the column list moved, the top depth's record of its focus (sub_82645C30).
void MenuKeepsFocus(Guest& g, uint32_t menu, uint32_t list) {
  const uint8_t* base = g.base();
  const uint32_t end = Load32(base, menu + kMenuStackEnd);
  if (end == Load32(base, menu + kMenuStackBegin)) return;
  const uint32_t a = g.CallVirtual(list + kListPart, 0x2C, {list + kListPart});
  const uint32_t b = g.CallVirtual(list, 0x64, {list});
  Store32(g.base(), end - 0x10, a);
  Store32(g.base(), end - 0x8, b);
}

// The column list a CMenuCtrl shows, 0 if `menu` is not one.
uint32_t MenuList(const uint8_t* base, uint32_t menu) {
  if (!menu || Load32(base, menu + kMenuPart) != kMenuPartVtable) return 0;
  const uint32_t list = Load32(base, menu + kMenuList);
  return list && Load32(base, list) == kListVtable ? list : 0;
}

// What a press comes to on `list` now, logged with fm4_page_jump_log as it changes (`where` names the entry).
pj::Verdict Judge(uint32_t list, const pj::List& l, pj::Press press, int64_t now, uint32_t caller, const char* where) {
  if (REXCVAR_GET(fm4_page_jump_log)) {
    pj::Press would = press;
    would.direction = 1;
    const pj::Verdict v = pj::Decide(l, would);
    std::lock_guard lock(g_mutex);
    Seen& s = Known(list, now);
    if (s.logged != int(v)) {
      s.logged = int(v);
      const uint32_t reader = g_shoulder_reader.load(std::memory_order_relaxed);
      REXLOG_INFO("[page jump] {}: list {:08X} (input from {:08X}, style {}): {} rows, {} on the screen, a jump of {}, "
                  "at row {}: LB / RB {}{}",
                  where, list, caller, l.style, l.count, l.visible, pj::Page(l), l.selected, pj::Name(v),
                  v == pj::Verdict::kTaken ? fmt::format(" (last read at {:08X})", reader) : "");
    }
  }
  const pj::Verdict verdict = pj::Decide(l, press);
  if (press.direction && verdict != pj::Verdict::kJump && verdict != pj::Verdict::kGameOwn) {
    std::lock_guard lock(g_mutex);
    Seen& s = Known(list, now);
    if (!s.told) {
      s.told = true;
      const uint32_t reader = g_shoulder_reader.load(std::memory_order_relaxed);
      REXLOG_INFO("[page jump] {} in {}: list {:08X} (input from {:08X}, style {}, {} rows, {} on the screen): no "
                  "jump, {}{}",
                  press.direction > 0 ? "RB" : "LB", where, list, caller, l.style, l.count, l.visible,
                  pj::Name(verdict), verdict == pj::Verdict::kTaken ? fmt::format(" (read at {:08X})", reader) : "");
    }
  }
  return verdict;
}

// The press on `list`: direction, FM4's own fast scroll, other readers, how long the list has had input.
pj::Press PressOn(Guest& g, uint32_t list, uint32_t input, int64_t now) {
  pj::Press press;
  press.game_own = Load32(g.base(), list + kController) != 0;
  {
    std::lock_guard lock(g_mutex);
    press.list_known_ms = now - Known(list, now).since;
  }
  press.direction = Pressed(g, input);
  press.shoulders_read = now - g_shoulder_read_at.load(std::memory_order_relaxed) <= pj::kTakenWindowMs;
  return press;
}

}  // namespace

namespace fm4::page_jump {

void CareerHomeInput(PPCContext& ctx, uint8_t* base, PPCFunc* original) {
  const uint32_t screen = ctx.r3.u32, input = ctx.r4.u32;
  const uint32_t list = REXCVAR_GET(fm4_page_jump) && screen ? MenuList(base, Load32(base, screen + kHomeMenu)) : 0;
  if (!list) {
    t_unused_reads = true;
    original(ctx, base);
    t_unused_reads = false;
    return;
  }
  // Decided before the game's input runs: its own reads of LB / RB are not counted, a faded menu only wakes (as
  // up / down there).
  const uint32_t menu = Load32(base, screen + kHomeMenu);
  const bool faded = base[screen + kHomeFaded] != 0;
  const int64_t now = NowMs();
  Guest g(ctx, base);
  pj::Press press = PressOn(g, list, input, now);
  pj::List l;
  pj::Verdict verdict = pj::Verdict::kNone;
  if ((press.direction || REXCVAR_GET(fm4_page_jump_log)) && Read(g, list, false, &l)) {
    l.vertical_screen = true;  // the career home steps it with up / down
    if (faded) press.direction = 0;
    verdict = Judge(list, l, press, now, uint32_t(ctx.lr), "the career home");
  }
  t_unused_reads = true;
  original(ctx, base);
  t_unused_reads = false;
  if (verdict == pj::Verdict::kJump && Load32(base, screen + kHomeMenu) == menu && MenuList(base, menu) == list) {
    Guest after(ctx, base);
    Jump(after, list, l, press.direction, "the career home");
    MenuKeepsFocus(after, menu, list);
  }
}

}  // namespace fm4::page_jump

// Every menu action read: one of LB / RB read by game code marks the buttons as taken on the screen.
REX_HOOK_RAW(sub_822D0AC8) {
  const uint32_t context = ctx.r4.u32, action = ctx.r5.u32, caller = uint32_t(ctx.lr);
  __imp__sub_822D0AC8(ctx, base);
  if (context == kMenuContext && action - kLbPressed <= kRbRepeating - kLbPressed && !t_unused_reads) {
    NoteShoulderRead(caller, action, (ctx.r3.u32 & 0xFF) != 0);
  }
}

// A CMenuCtrl's input (My Profile's columns): a jump in the column shown, kept by the menu as its own step's.
REX_HOOK_RAW(sub_8263EA88) {
  const uint32_t menu = ctx.r3.u32, input = ctx.r4.u32, caller = uint32_t(ctx.lr);
  // My Profile's ACHIEVEMENTS column: up / down taken from the empty column list first.
  fm4::achievements_menu::OnMenuInput(ctx, base, menu, input);
  // My Profile's MY STATS / OPPONENTS: whether the menu acts on A, for its stats list's input after it.
  fm4::my_profile_stats::BeforeMenuInput(ctx, base, caller, input);
  const uint32_t list = REXCVAR_GET(fm4_page_jump) ? MenuList(base, menu) : 0;
  if (!list) {
    __imp__sub_8263EA88(ctx, base);
    fm4::my_profile_stats::AfterMenuInput(caller, input, (ctx.r3.u32 & 0xFF) != 0);
    return;
  }
  const int64_t now = NowMs();
  Guest g(ctx, base);
  const pj::Press press = PressOn(g, list, input, now);
  pj::List l;
  if ((press.direction || REXCVAR_GET(fm4_page_jump_log)) && Read(g, list, false, &l) &&
      Judge(list, l, press, now, uint32_t(ctx.lr), "a menu") == pj::Verdict::kJump) {
    Jump(g, list, l, press.direction, "a menu");
    MenuKeepsFocus(g, menu, list);
    ctx.r3.u64 = 1;  // handled
    fm4::my_profile_stats::AfterMenuInput(caller, input, false);  // a jump, no activate
    return;
  }
  __imp__sub_8263EA88(ctx, base);
  fm4::my_profile_stats::AfterMenuInput(caller, input, (ctx.r3.u32 & 0xFF) != 0);
}

// The list control's input: a jump back or on for LB / RB in a vertical list where they are free.
REX_HOOK_RAW(sub_82638DE0) {
  const uint32_t list = ctx.r3.u32, input = ctx.r4.u32, caller = uint32_t(ctx.lr);
  // My Profile's stats list (MY STATS / OPPONENTS): no second activate for the A its menu acted on.
  fm4::my_profile_stats::BeforeListInput(ctx, base, caller, input);
  // A menu's column list is the menu's (above); FM4's own fast scroll pages its list itself.
  if (!list || !REXCVAR_GET(fm4_page_jump) || caller == kMenuInputToList ||
      (Load32(base, list + kController) != 0 && !REXCVAR_GET(fm4_page_jump_log))) {
    __imp__sub_82638DE0(ctx, base);
    return;
  }
  const int64_t now = NowMs();
  Guest g(ctx, base);
  const pj::Press press = PressOn(g, list, input, now);
  pj::List l;
  if ((press.direction || REXCVAR_GET(fm4_page_jump_log)) && Read(g, list, true, &l)) {
    l.vertical_screen = std::find(std::begin(kVerticalScreens), std::end(kVerticalScreens), caller) !=
                        std::end(kVerticalScreens);
    if (Judge(list, l, press, now, caller, "a list") == pj::Verdict::kJump) {
      Jump(g, list, l, press.direction, "a list");
      ctx.r3.u64 = 1;  // handled, as the original's own fast scroll returns
      return;
    }
  }
  __imp__sub_82638DE0(ctx, base);
}
