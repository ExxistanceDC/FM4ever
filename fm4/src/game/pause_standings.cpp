// The pause menu's standings with more
// than 12 drivers (see pause_standings.h).
//
// Guest pieces (default.xex 0.0.4.8, own analysis):
//   ForzaUI::CPauseMenu (vtable 0x820413C4; scene 925_pause_menu, which every race's pause uses, online
//   ones too: its Multiplayer_Timer and LOBBY_MIC) makes its lists in sub_825B3288: the menu
//   (COMPONENT_OPTION_LIST, screen + 0x164) and the standings (COMPONENT_STANDING_LIST, screen + 0x168,
//   an ANIMATED_SCROLLING_LIST) with a CDataSource at screen + 0x16C (vtable 0x8202B308; items at + 0x18
//   / + 0x1C): one driver item per driver (vtable 0x82055020; its row index at + 0x52 picks the driver
//   in place order whenever the row is drawn, sub_82665C98) and, in multi-class races, class headings
//   (vtable 0x820552AC). The screen's input, sub_825A4B40 (vtable slot 9), hands every input to both
//   lists, but the standings list's handler, sub_82638DE0, acts only while it is the focused component,
//   which it never is there: the game has no way to scroll it, online either. A list longer than its 12
//   rows shows its SCROLL_BAR (ForzaUI::CScrollBar), whose orange pointer sits at focus / (count - 1)
//   down the track. The list (component): + 0x6C its list interface (vtable + 0x28: refresh,
//   sub_82639790, which re-reads the count, binds the visible rows from the top and updates the scroll
//   bar, sub_82624970, without moving the top while the focus is a valid row), + 0x140 the scroll bar, +
//   0x150 the rows shown (12), + 0x154 the top row, + 0x158 the focus, + 0x168 a fixed focus slot (-1:
//   none). The scroll bar's update, sub_8264C600 (vtable 0x82053FB4 + 0x74), runs at every refresh of
//   the list, which the pause menu repeats while it is open (sub_825A4A48, its vtable slot 2): each run
//   starts a new 0.25 s eased slide of the pointer from where it is, unless the bar was hidden (+ 0x10C
//   set) or the top was set with its snap flag (+ 0x10D). Restarted every frame, the ease barely moves:
//   the pointer creeps to its place over about 4 s (from the top to the bottom of the track in 290
//   frames, slowing all the way), the "float" both captures showed. For the scrolling standings the bar
//   is updated as if it had been hidden, so the pointer goes straight to its place at every step.
// So: above 12 rows the top is set here - at open, the leader first or the player's own row at the bottom of
// the view (StandingsOpenTop), then a row per step of the right stick (the keyboard's I / K: the menus' right
// stick, app\keyboard_pad.cpp) or per notch of the mouse wheel, which the pause menu does not use - with the
// focus placed so the game's own marker runs down its track as the list scrolls (StandingsMarkerFocus), and
// the list refreshed. 12 rows or fewer, class headings, split screen (CPauseSplitscreen): nothing changes.
#include "game/pause_standings.h"

#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/ui/ui_event.h>
#include <rex/ui/window.h>
#include <rex/ui/window_listener.h>

#include "app/grid_scroll_bar.h"
#include "app/host_input.h"
#include "app/keyboard_input.h"
#include "game/grid_size_rules.h"
#include "game/paint_names.h"
#include "game/guest_call.h"
#include "game/guide_game.h"

REX_EXTERN(__imp__sub_825B3288);  // CPauseMenu: its OPTION and STANDING lists made (screen)
REX_EXTERN(__imp__sub_825A4B40);  // CPauseMenu: the screen's input (screen, input)
REX_EXTERN(__imp__sub_8264C600);  // CScrollBar: place its window and pointer (bar)
REX_EXTERN(__imp__sub_82601CD0);  // CStartingGrid: its STANDING list made (screen)
REX_EXTERN(__imp__sub_825E2328);  // CStartingGrid: the screen's input (screen, input)
REX_EXTERN(__imp__sub_82639790);  // ANIMATED_SCROLLING_LIST: refresh (the list's interface, list + 0x6C)
REX_EXTERN(__imp__sub_825C7C38);  // CPostRace (results): its DRIVER list made (screen; the list at + 0x174)
REX_EXTERN(__imp__sub_8254D548);  // the other post-race results screen's (screen; the list at + 0x164)
REX_EXTERN(sub_8251BCD0);         // the active user's CForzaProfile, or 0
REX_EXTERN(sub_8297AEF8);         // a profile's user id (profile)
REX_EXTERN(sub_8249E400);         // the race's driver of a user (drivers, user id, 0)

namespace fm4::pause_standings {
namespace {

using guest::Load32;
using guest::Store32;
using grid_size::StandingsMarkerFocus;
using grid_size::StandingsOpenTop;
using grid_size::StandingsScroll;
using grid_size::StickRepeat;

constexpr uint32_t kScreenList = 0x168, kScreenSource = 0x16C;
constexpr uint32_t kSourceItems = 0x18;
constexpr uint32_t kDriverItemVtable = 0x82055020, kItemRow = 0x52;
constexpr uint32_t kListInterface = 0x6C, kRefresh = 0x28;
constexpr uint32_t kListScrollBar = 0x140, kListShown = 0x150, kListTop = 0x154, kListFocus = 0x158;
constexpr uint32_t kListFixedFocus = 0x168;
constexpr uint32_t kScrollBarWasHidden = 0x10C;
constexpr uint32_t kRaceDrivers = 0x82DC3844, kDriverList = 0x310;

bool Plausible(uint32_t p) { return p >= 0x00100000u && p < 0xE0000000u && !(p & 3); }

long long NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// The screen whose standings scroll (0: none), its scroll bar and its row count; game thread.
uint32_t g_screen = 0;
uint32_t g_bar = 0;
int g_rows = 0;
bool g_opened = false;  // the opening top is in place
int g_player = -1;
StickRepeat g_stick;

// The mouse wheel, in notches (up positive), counted while the pause menu reads input (UI thread -> game thread).
std::atomic<int> g_wheel{0};
std::atomic<long long> g_input_ms{0};

// The standings' rows when they are a list of more than 12 drivers this code can scroll, else 0.
int ScrollableRows(const uint8_t* base, uint32_t screen) {
  const uint32_t source = Load32(base, screen + kScreenSource), list = Load32(base, screen + kScreenList);
  if (!Plausible(source) || !Plausible(list)) return 0;
  const uint32_t begin = Load32(base, source + kSourceItems), end = Load32(base, source + kSourceItems + 4);
  if (!Plausible(begin) || end <= begin || (end - begin) % 4 || end - begin > 64 * 4) return 0;
  const int rows = int((end - begin) / 4);
  if (rows <= 12) return 0;
  for (int i = 0; i < rows; ++i) {
    const uint32_t item = Load32(base, begin + uint32_t(i) * 4);
    if (!Plausible(item) || Load32(base, item) != kDriverItemVtable || base[item + kItemRow] != uint32_t(i)) return 0;
  }
  return rows;
}

// The player's row in the race's driver list (place order), -1 if not found: the game's own lookup of the active
// user's driver, as the pause menu's player box does (sub_825AEC38).
int PlayerRow(PPCContext& ctx, uint8_t* base) {
  const uint32_t drivers = Load32(base, kRaceDrivers);
  if (!Plausible(drivers)) return -1;
  guest::Guest g(ctx, base);
  const uint32_t profile = g.Call(sub_8251BCD0, {});
  const uint32_t user = profile ? g.Call(sub_8297AEF8, {profile}) : 0;
  const uint32_t driver = profile ? g.Call(sub_8249E400, {drivers, user, 0}) : 0;
  const uint32_t first = Load32(base, drivers + kDriverList), last = Load32(base, drivers + kDriverList + 4);
  for (uint32_t at = first, i = 0; driver && at < last && i < 64; at += 4, ++i) {
    if (Load32(base, at) == driver) return int(i);
  }
  return -1;
}

// The list's rows shown, or 0 while it is not set up for a scroll here.
int Shown(const uint8_t* base, uint32_t list) {
  const int shown = int(Load32(base, list + kListShown));
  if (shown <= 0 || shown >= g_rows || int(Load32(base, list + kListFixedFocus)) != -1) return 0;
  return shown;
}

// The list at `top`, the marker placed, the rows bound (`refresh`: the list was drawn already).
void Place(PPCContext& ctx, uint8_t* base, uint32_t list, int top, int shown, bool snap, bool refresh) {
  Store32(base, list + kListTop, uint32_t(top));
  Store32(base, list + kListFocus, uint32_t(StandingsMarkerFocus(top, g_rows, shown)));
  const uint32_t bar = Load32(base, list + kListScrollBar);
  if (Plausible(bar)) g_bar = bar;
  if (snap && Plausible(bar)) base[bar + kScrollBarWasHidden] = 1;
  if (!refresh) return;
  guest::Guest g(ctx, base);
  g.CallVirtual(list + kListInterface, kRefresh, {list + kListInterface});
}

// The standings were made (game thread).
void OnMade(PPCContext& ctx, uint8_t* base, uint32_t screen) {
  g_screen = 0;
  g_bar = 0;
  g_opened = false;
  g_wheel = 0;
  g_stick = StickRepeat{};
  g_rows = ScrollableRows(base, screen);
  if (!g_rows) return;
  g_screen = screen;
  g_player = PlayerRow(ctx, base);
  const uint32_t list = Load32(base, screen + kScreenList);
  // Before the list's first refresh: the top and focus set now are the ones it draws.
  if (const int shown = Shown(base, list)) {
    Place(ctx, base, list, StandingsOpenTop(g_rows, shown, g_player), shown, true, false);
    g_opened = true;
  }
  REXLOG_INFO("[pause standings] {} drivers: the list scrolls (the player's row {})", g_rows,
              g_player < 0 ? std::string("not found") : std::to_string(g_player + 1));
}

// The pause menu reads its input (game thread, every frame it has the controller).
void OnInput(PPCContext& ctx, uint8_t* base, uint32_t screen) {
  const long long now = NowMs();
  g_input_ms = now;
  if (!g_screen || screen != g_screen) return;
  const uint32_t list = Load32(base, screen + kScreenList);
  const int shown = Plausible(list) ? Shown(base, list) : 0;
  if (!shown) return;
  const int top = int(Load32(base, list + kListTop));
  if (!g_opened) {
    g_opened = true;
    Place(ctx, base, list, StandingsOpenTop(g_rows, shown, g_player), shown, true, true);
    return;
  }
  int steps = 0;
  host_input::PadState pads;
  if (host_input::GameWindowFocused() && host_input::ReadPads(&pads)) steps += g_stick.Update(pads.right_y, now);
  steps -= g_wheel.exchange(0);
  if (!steps) return;
  const int moved = StandingsScroll(top, steps, g_rows, shown);
  if (moved != top) Place(ctx, base, list, moved, shown, false, true);
}

// The mouse wheel, while the pause menu reads input.
class WheelListener final : public rex::ui::WindowInputListener {
 public:
  void OnMouseWheel(rex::ui::MouseEvent& e) override {
    if (NowMs() - g_input_ms.load() > 250) return;
    if (host_input::GuestBlocked()) return;  // a page of FM4ever's over it (the in-game guide)
    // A wheel direction the menus' key bindings use is theirs: it presses that control in the
    // pause menu instead of scrolling.
    const int scroll = int(keyboard_input::FreeWheel(float(e.scroll_y())));
    if (!scroll) return;
    remainder_ += scroll;
    const int notches = remainder_ / rex::ui::MouseEvent::kScrollPerDetent;
    remainder_ -= notches * rex::ui::MouseEvent::kScrollPerDetent;
    if (notches) g_wheel += notches;
  }

 private:
  int remainder_ = 0;
};
WheelListener g_wheel_listener;
constexpr size_t kWheelZOrder = 3;

}  // namespace


// ---------------------------------------------------------------------------------------------
// The pre-race STARTING
// GRID (ForzaUI::CStartingGrid, scene 923_starting_grid).
//
// Its list (screen + 0x160, made in sub_82601CD0) is an animated ANIMATED_SCROLLING_LIST of 16 row slots
// (I_LIST_ITEM1-16): the list's bind, sub_82631520, takes the slots as + 0x130 / + 0x134 and, being animated
// (+ 0x149), shows 2 fewer rows than it has slots (+ 0x150 = 14): slot 0 holds the row above the view and the
// last slot the row below it (refresh binds slot i to row top + i - 1), the rows a scroll step slides in. The
// list takes the pad's up / down itself (sub_825E2328 hands the screen's input to it), so it scrolls. The pause
// menu's scene clips those two slots with a MASK; this scene has none, so with 15 or 16 cars the slot below the
// view draws its row past the lower grey line (and, scrolled down, the slot above the view would draw over the
// heading). Refresh, sub_82639790, is the only code that binds or clears a slot (an empty slot gets its vtable
// + 0x80, as a row past the end does). So after each refresh of this list, while it has more rows than it shows,
// the two slots outside the view are cleared the same way: only the rows between the grey lines draw, and a row
// sliding in during a scroll step appears as the step ends. 14 or fewer rows (every field the Xbox 360 races):
// nothing changes.
namespace {

constexpr uint32_t kGridScreenList = 0x160;
constexpr uint32_t kListSlots = 0x130, kListAnimated = 0x149, kListSource = 0x70, kListSourceArg = 0x74;
constexpr uint32_t kSlotClear = 0x80, kSourceCount = 4;
constexpr uint32_t kGridSlots = 16;

uint32_t g_grid_list = 0;  // the starting grid's list, game thread
uint32_t g_results_lists[2] = {};  // the results screens' lists, game thread
constexpr uint32_t kBarCount = 0xF8;

// The list's rows (its data source's count, as refresh reads it), or -1.
int SourceRows(PPCContext& ctx, uint8_t* base, uint32_t list) {
  const uint32_t source = Load32(base, list + kListSource);
  if (!Plausible(source)) return -1;
  guest::Guest g(ctx, base);
  return int(g.CallVirtual(source, kSourceCount, {source, Load32(base, list + kListSourceArg)}));
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// The STARTING GRID's scroll marker (the follow-up). The pause standings and the results draw the
// game's CScrollBar beside their lists; this scene has none: its list's contract has
// BOOLEAN_HAS_POSITION_INDICATOR 0 and CONTROL_POSITION_INDICATOR 'this' (the pause standings': 1
// and 'parent.NAV_POSITION_INDICATOR', the bar's elements under the list; the list's bind
// sub_82631520 makes the bar from them, list + 0x140), and the scene's files cannot take new
// elements as they are read. So FM4ever draws the pause menu's marker over it
// (app\grid_scroll_bar.cpp) at the place those screens use (game\grid_size_rules.h
// StartingGridMarker), worked out from the scene's own values while the screen has the controller
// (its input, sub_825E2328, every frame), the list's rows past what it shows and the list slid in:
//   the component's scene binding at + 0x54: + 0xC the element its contract is read on (sub_829988E0), found as
//   STANDING_LIST (or a child of it), whose parent (element + 0xC) is Group_STARTING_GRID (names checked, full
//   32-bit hashes as the tree keeps them, paint_names::SceneNameHash); their position.x / position.y read from the
//   elements' attribute records as the game's animation leaves them (sub_8233C638's walk, as game\paint_name.cpp
//   reads them): the group slides in from x 640 to -369 (the scene's tracks); the marker shows once it is there.
//   The list's top (+ 0x154) of its rows (the data source's count) past the rows shown (+ 0x150, 14).
namespace {

constexpr uint32_t kComponentBinding = 0x54, kBindingElement = 0xC;
constexpr uint32_t kElementName = 0, kElementParent = 0xC;
constexpr uint32_t kAttrPositionX = 0x027C230D, kAttrPositionY = 0x027D234C;
constexpr uint32_t kNameStandingList = paint_names::SceneNameHash("STANDING_LIST");
constexpr uint32_t kNameGridGroup = paint_names::SceneNameHash("Group_STARTING_GRID");

// An element's float attribute as the game keeps it (sub_8233C638's records); false when it has none.
bool ReadAttribute(const uint8_t* base, uint32_t element, uint32_t hash, float* value) {
  if (!Plausible(element)) return false;
  uint16_t flags;
  std::memcpy(&flags, base + element + 0x1C, 2);
  flags = __builtin_bswap16(flags);
  uint32_t at = element + ((flags & 1) ? 0x44 : 0x20);
  const uint8_t count = base[element + 0x1F];
  for (uint8_t i = 0; i < count; ++i, at += 8) {
    if ((Load32(base, at) >> 5) == hash) {
      *value = std::bit_cast<float>(Load32(base, at + 4));
      return true;
    }
  }
  return false;
}

// STANDING_LIST's element and its parent group for the starting grid's list, or false.
bool GridElements(const uint8_t* base, uint32_t list, uint32_t* list_element, uint32_t* group) {
  const uint32_t binding = Load32(base, list + kComponentBinding);
  if (!Plausible(binding)) return false;
  uint32_t e = Load32(base, binding + kBindingElement);
  for (int up = 0; up < 3 && Plausible(e); ++up, e = Load32(base, e + kElementParent)) {
    if (Load32(base, e + kElementName) != kNameStandingList) continue;
    const uint32_t parent = Load32(base, e + kElementParent);
    if (!Plausible(parent) || Load32(base, parent + kElementName) != kNameGridGroup) return false;
    *list_element = e;
    *group = parent;
    return true;
  }
  return false;
}

bool g_marker_logged = false;  // game thread: the first marker of a screen logged

// The starting grid has the controller this frame (its input, before the game's own).
void OnGridInput(PPCContext& ctx, uint8_t* base, uint32_t screen) {
  const uint32_t list = Plausible(screen) ? Load32(base, screen + kGridScreenList) : 0;
  if (!list || list != g_grid_list) {
    grid_scroll_bar::Hide();
    return;
  }
  const int shown = int(Load32(base, list + kListShown));
  const int rows = SourceRows(ctx, base, list);
  uint32_t list_element = 0, group = 0;
  float gx = 0, gy = 0, lx = 0, ly = 0;
  if (shown <= 0 || rows <= shown || rows > 64 || !GridElements(base, list, &list_element, &group) ||
      !ReadAttribute(base, group, kAttrPositionX, &gx) || !ReadAttribute(base, group, kAttrPositionY, &gy) ||
      !ReadAttribute(base, list_element, kAttrPositionY, &ly)) {
    grid_scroll_bar::Hide();
    return;
  }
  ReadAttribute(base, list_element, kAttrPositionX, &lx);  // 0 in the scene; absent reads as 0
  if (std::abs(gx - grid_size::kGridGroupRestX) > 0.5f) {  // sliding in or out
    grid_scroll_bar::Hide();
    return;
  }
  const int top = int(Load32(base, list + kListTop));
  const grid_size::Marker m = grid_size::StartingGridMarker(gx, gy, lx, ly, top, rows, shown);
  grid_scroll_bar::Show(m.x0, m.y0, m.x1, m.y1, m.track_x0, m.track_y0, m.track_x1, m.track_y1);
  if (!g_marker_logged) {
    g_marker_logged = true;
    REXLOG_INFO("[starting grid] {} rows, {} shown: the scroll marker drawn beside the list (group at {:.0f},{:.0f}, "
                "list at {:.0f},{:.0f})", rows, shown, gx, gy, lx, ly);
  }
}

void OnGridRefreshed(PPCContext& ctx, uint8_t* base, uint32_t list) {
  if (!g_grid_list || list != g_grid_list || !base[list + kListAnimated]) return;
  const uint32_t first = Load32(base, list + kListSlots), last = Load32(base, list + kListSlots + 4);
  if (!Plausible(first) || last <= first || (last - first) % 4 || last - first > 32 * 4) return;
  const uint32_t slots = (last - first) / 4;
  if (slots != kGridSlots) return;  // the scene's 16 (a later list at the same address is left alone)
  const int shown = int(Load32(base, list + kListShown));
  if (shown <= 0 || uint32_t(shown) + 2 != slots) return;
  const uint32_t source = Load32(base, list + kListSource);
  if (!Plausible(source)) return;
  guest::Guest g(ctx, base);
  const int rows = int(g.CallVirtual(source, kSourceCount, {source, Load32(base, list + kListSourceArg)}));
  if (rows <= shown) return;
  for (const uint32_t at : {first, last - 4}) {
    const uint32_t slot = Load32(base, at);
    if (Plausible(slot)) g.CallVirtual(slot, kSlotClear, {slot, 1});
  }
}

}  // namespace

void Install(rex::ui::Window* window) {
  if (window) window->AddInputListener(&g_wheel_listener, kWheelZOrder);
}

// The starting grid's list made. Its first fill happens inside the set-up (sub_825EBA48, before the list is
// known here), so the slots outside its view are emptied now too, before the screen's first frame.
void OnGridMade(PPCContext& ctx, uint8_t* base, uint32_t list) {
  g_grid_list = list;
  g_marker_logged = false;
  grid_scroll_bar::Hide();
  if (list) OnGridRefreshed(ctx, base, list);
}

void OnGridScreenInput(PPCContext& ctx, uint8_t* base, uint32_t screen) { OnGridInput(ctx, base, screen); }

// The results screens' lists (CPostRace, scene 924_post_race: a scrolling
// DRIVER list with the scroll bar of the pause standings, scrolled, showed none
// past its lines - but its marker crept as the pause menu's did). Game thread.
void SetResultsList(int which, uint32_t list) { g_results_lists[which & 1] = list; }

// Whether scroll bar `bar` is placed without the game's restarted slide: the scrolling pause standings' bar, or
// a results list's while it holds more than 12 rows (12 or fewer show no bar: the Xbox 360's fields untouched).
bool SnapsMarker(const uint8_t* base, uint32_t bar) {
  if (!bar) return false;
  if (bar == g_bar) return true;
  for (const uint32_t list : g_results_lists) {
    if (list && Load32(base, list + kListScrollBar) == bar) return int(Load32(base, bar + kBarCount)) > 12;
  }
  return false;
}

void OnListRefreshed(PPCContext& ctx, uint8_t* base, uint32_t list) { OnGridRefreshed(ctx, base, list); }

}  // namespace fm4::pause_standings

// CPauseMenu's list set-up (r3 the screen).
REX_HOOK_RAW(sub_825B3288) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_825B3288(ctx, base);
  if (screen) fm4::pause_standings::OnMade(ctx, base, screen);
}

// CPauseMenu's input (r3 the screen, r4 the input): the standings scroll before the menu reads its own.
REX_HOOK_RAW(sub_825A4B40) {
  const uint32_t screen = ctx.r3.u32;
  fm4::pause_standings::OnInput(ctx, base, screen);
  fm4::guide_game::OnPauseMenuInput(ctx, base, screen);  // the in-game guide's MAIN MENU
  __imp__sub_825A4B40(ctx, base);
}

// The scroll bar's update (r3 the bar): the scrolling standings' pointer goes straight to its place (see the top).
REX_HOOK_RAW(sub_8264C600) {
  const uint32_t bar = ctx.r3.u32;
  if (fm4::pause_standings::SnapsMarker(base, bar)) base[bar + 0x10C] = 1;
  __imp__sub_8264C600(ctx, base);
}

// CStartingGrid's list set-up (r3 the screen): the list whose slots outside the view are cleared.
REX_HOOK_RAW(sub_82601CD0) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_82601CD0(ctx, base);
  fm4::pause_standings::OnGridMade(ctx, base, screen ? fm4::guest::Load32(base, screen + 0x160) : 0);
}

// CStartingGrid's input (r3 the screen, r4 the input; every frame it has the controller): its scroll marker.
REX_HOOK_RAW(sub_825E2328) {
  fm4::pause_standings::OnGridScreenInput(ctx, base, ctx.r3.u32);
  __imp__sub_825E2328(ctx, base);
}

// Every ANIMATED_SCROLLING_LIST's refresh (r3 its interface, list + 0x6C): the starting grid's is trimmed to its
// view (see above).
REX_HOOK_RAW(sub_82639790) {
  const uint32_t list = ctx.r3.u32 ? ctx.r3.u32 - 0x6C : 0;
  __imp__sub_82639790(ctx, base);
  if (list) fm4::pause_standings::OnListRefreshed(ctx, base, list);
}

// The results screens' list set-ups: the lists whose scroll marker snaps above 12 rows (see SnapsMarker).
REX_HOOK_RAW(sub_825C7C38) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_825C7C38(ctx, base);
  fm4::pause_standings::SetResultsList(0, screen ? fm4::guest::Load32(base, screen + 0x174) : 0);
}

REX_HOOK_RAW(sub_8254D548) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_8254D548(ctx, base);
  fm4::pause_standings::SetResultsList(1, screen ? fm4::guest::Load32(base, screen + 0x164) : 0);
}
