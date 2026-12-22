// My Profile's ACHIEVEMENTS entry; see achievements_menu.h.
//
// Guest pieces (default.xex 0.0.4.8, FM4ever's own analysis):
//   CMyProfile  sub_82572478 builds the menu tree on its menu control (this+0x368): the sub-lists
//               (columns) 0 EDIT PLAYERCARD, 1 MY STATS, 2 AFFINITY, 3 OPPONENTS, 4 MEDIA, 5 OPTIONS
//               by sub_826756B0(menu, TRef* label (consumed), column, enabled, 0), then item 6 TEAM
//               CREDITS by sub_82675768(menu, TRef* label (consumed), item, enabled, 0).
//               sub_82591DF8(this, event, ?, data) takes the menu's events: 2 an item activated
//               (sub_8258F868(this, item)); 0x30001 a column entered (data+0 its id: 0 -> sub_8254FA30,
//               1 MY STATS, 2 AFFINITY sub_825622C8, 3 OPPONENTS sub_8255B280; the menu itself collapses
//               to the "MY PROFILE / <column>" breadcrumb); 0x30002 a column left (data+0 its id, 0..6
//               -> sub_8254F820: the side title back to MY PROFILE, the pane's home state); 0x30003 the
//               scene's per-row animations.
//               The side title is the text element at this+0x2C0 (sub_82360908(element, TRef*)); a
//               page's enter handler sets it (AFFINITY: the "MyProfile" string table's).
//               sub_8255B018 (vtable 0x8203EB04 slot 9) is its input, every frame the screen has it
//               (+0x350 the page mode: 3 AFFINITY's list takes the input, else the menu does).
//   Menu nodes  Both builders make a 0x34-byte node (sub_82675580: +4 kind, 0 a column, 1 an item; +8 its
//               id; +0xC the label; +0x10 a column's own list; +0x14 enabled), insert it in the list's
//               id map at +0x18 and push it on the list's vector {first, last, end} at +0x28, which
//               holds the rows in screen order.
// ACHIEVEMENTS is a column of its own with no rows, as AFFINITY is: the game's menu then enters and
// leaves it itself - the breadcrumb, the button bar (B BACK and the Back button's home), the sounds
// and the menu's animation are the game's. The column is added after the game has built the tree
// and moved in the vector to just after AFFINITY's, before the screen first shows. On entering it
// the side title becomes ACHIEVEMENTS and the page (app\achievements_page.cpp) shows in the right-
// hand pane; on leaving it the game's own leave handler (sub_8254F820) puts the side title and the
// pane back, as for its columns, and the page goes.
// While the menu is in the column it still takes the input (FM4's AFFINITY routes its input to its own list
// instead, page mode 3); its A on the empty column read through null (GitHub issue 179), so the menu's
// A, up and down are taken first and its activate is skipped on the column (game\achievements_menu_rules.h).
#include "game/achievements_menu.h"
#include "app/dev_tools.h"

#include <atomic>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/achievements_page.h"
#include "game/achievements_menu_rules.h"

FM4_DEV_CVAR_BOOL(fm4_debug_profile_events, false, "FM4",
                  "Test aid: log every event of My Profile's menu (CMyProfile "
                  "sub_82591DF8: the event, its data words)");

REX_EXTERN(sub_826756B0);  // a menu list: add a column (list, TRef* label (consumed), column, enabled, 0)
REX_EXTERN(sub_82360908);  // text element: set text (TRef*)
REX_EXTERN(sub_8254F820);  // CMyProfile: a column left (the side title and the pane back home)
REX_EXTERN(sub_822D0AC8);  // a menu action read (input, context, action, consume)
REX_EXTERN(__imp__sub_82591DF8);

namespace fm4::achievements_menu {
namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;
using fm4::guest::Store32;

constexpr uint32_t kColumn = 0x44;          // after the game's 0x00..0x16 and the PC pages' 0x40..0x43
constexpr uint32_t kAfterColumn = 2;        // AFFINITY
constexpr uint32_t kRows = 0x28;            // a menu list: its rows' vector {first, last, end}
constexpr uint32_t kNodeKind = 0x4, kNodeId = 0x8, kNodeList = 0x10;
constexpr uint32_t kKindColumn = 0;
constexpr uint32_t kSideTitle = 0x2C0;      // CMyProfile: the side title's text element
constexpr uint32_t kEventEnter = 0x30001, kEventLeave = 0x30002;
constexpr uint32_t kMenuStack = 0xC0;       // the menu list (CMenuCtrl +0x6C): its stack {first, last}
constexpr const char* kLabel = "ACHIEVEMENTS";

std::atomic<uint32_t> g_screen{0};  // the CMyProfile showing the page (0 = none)
std::atomic<uint32_t> g_list{0};    // the column's own list in the menu last built (0 = none)

// The menu list `part` (CMenuCtrl +0x6C) is about to activate: false when the list it shows is the column's own and
// has no rows (game\achievements_menu_rules.h).
bool ActivateAllowedOn(const uint8_t* base, uint32_t part) {
  const uint32_t top = TopEntry(Load32(base, part + kMenuStack), Load32(base, part + kMenuStack + 4));
  if (!top) return true;
  const uint32_t list = Load32(base, top + kEntryList);
  if (!list || list != g_list.load()) return true;
  return ActivateAllowed(list, g_list.load(), Load32(base, list + kRows), Load32(base, list + kRows + 4));
}

}  // namespace

void AddRow(Guest& g, uint32_t menu) {
  // A My Profile being built is not in the column (a page still up belonged to the last one).
  if (g_screen.exchange(0)) fm4::achievements_page::Close();
  g_list = 0;
  if (!menu) return;
  const uint32_t label = g.String(kLabel);  // the column takes this reference
  g.Call(sub_826756B0, {menu, g.Slot(label), kColumn, 1, 0});
  g.Reset();
  uint8_t* base = g.base();
  const uint32_t first = Load32(base, menu + kRows), last = Load32(base, menu + kRows + 4);
  if (last <= first || (last - first) % 4 != 0) {
    REXLOG_WARN("[achievements] My Profile menu {:08X}: no rows after adding {}", menu, kLabel);
    return;
  }
  std::vector<uint32_t> nodes;
  for (uint32_t at = first; at < last; at += 4) nodes.push_back(Load32(base, at));
  const uint32_t ours = nodes.back();
  if (Load32(base, ours + kNodeKind) != kKindColumn || Load32(base, ours + kNodeId) != kColumn) {
    REXLOG_WARN("[achievements] My Profile menu {:08X}: the last row is not {}; left where it is", menu, kLabel);
    return;
  }
  g_list = Load32(base, ours + kNodeList);
  size_t after = nodes.size();
  for (size_t i = 0; i + 1 < nodes.size(); ++i) {
    if (Load32(base, nodes[i] + kNodeKind) == kKindColumn && Load32(base, nodes[i] + kNodeId) == kAfterColumn) {
      after = i;
      break;
    }
  }
  if (after == nodes.size()) {
    REXLOG_WARN("[achievements] My Profile menu {:08X}: no AFFINITY row; {} added last", menu, kLabel);
    return;
  }
  nodes.pop_back();
  nodes.insert(nodes.begin() + std::ptrdiff_t(after + 1), ours);
  for (size_t i = 0; i < nodes.size(); ++i) Store32(base, first + 4 * uint32_t(i), nodes[i]);
  REXLOG_INFO("[achievements] My Profile menu {:08X}: {} added, row {} of {}", menu, kLabel, after + 2,
              nodes.size());
}

}  // namespace fm4::achievements_menu

using namespace fm4::achievements_menu;

// CMyProfile: its menu's events. The fourth argument is the event's record (a pointer) only for the
// menu's own events 0x3000x; for event 2 (an item activated) it is the item's id itself.
REX_HOOK_RAW(sub_82591DF8) {
  const uint32_t screen = ctx.r3.u32, event = ctx.r4.u32, data = ctx.r6.u32;
  const bool record = (event & 0xFFFF0000u) == 0x30000u && data >= 0x10000u;
  const uint32_t id = record ? Load32(base, data) : 0xFFFFFFFFu;
  if (REXCVAR_GET(fm4_debug_profile_events)) {
    if (record) {
      REXLOG_INFO("[achievements] My Profile {:08X} event {:X} data {:08X}: {:08X} {:08X} {:08X} {:08X}", screen,
                  event, data, id, Load32(base, data + 4), Load32(base, data + 8), Load32(base, data + 0xC));
    } else {
      REXLOG_INFO("[achievements] My Profile {:08X} event {:X} value {:08X}", screen, event, data);
    }
  }
  __imp__sub_82591DF8(ctx, base);
  if (!record || id != kColumn) return;
  if (event == kEventEnter) {
    // The side title, as the game's pages set theirs.
    Guest g(ctx, base);
    const uint32_t title = g.String(kLabel);
    g.Call(sub_82360908, {screen + kSideTitle, g.Slot(title)});
    g.Reset();
    g.Release(title);
    g_screen = screen;
    REXLOG_INFO("[achievements] {} entered (My Profile {:08X})", kLabel, screen);
    fm4::achievements_page::Open();
  } else if (event == kEventLeave) {
    // The game's leave handler for its own columns (FM4ever's is outside its 0..6).
    Guest g(ctx, base);
    g.Call(sub_8254F820, {screen});
    g_screen = 0;
    REXLOG_INFO("[achievements] {} left", kLabel);
    fm4::achievements_page::Close();
  }
}

namespace fm4::achievements_menu {

void OnProfileInput(uint32_t screen) {
  if (screen && screen == g_screen.load()) fm4::achievements_page::Alive();
}

// A, up and down in the column. The column has no rows, so the game's menu has nothing to move to
// or select: its input (CMenuCtrl sub_8263EA88) reads up / down (0x50 / 0x53, context 8) and steps the column list
// shown (menu +0x140; sub_82645C30 / sub_82645BA0 -> the list's single step sub_82624588 / sub_82624770), which with
// no rows takes its end branch (0x826245E0 / 0x826247C8) and plays FM4's end sound "GridScroll_end" (0x82624650 /
// 0x82624840) on every press - on top of the page's own move / end sound; and A (0x42) runs the activate on no row,
// which read through null and crashed the game (GitHub issue 179). From the frame the column is entered to the frame
// it is left (g_screen, set and cleared by the game's own events on the game thread, whether or not the page has drawn
// yet), those three reads are taken first: a consuming read that matches (sub_822D0AC8 -> sub_822D90E8, consume 1)
// sets the button's bit in the input's +0x1B8 (0x822D92FC), and every later read of that button this frame finds it
// there and reads nothing (sub_82378CF8, 0x82378D08-0x82378D34). The page reads the pad on the host side, so it still
// moves; A does nothing on it (DETAILS always shows the focused achievement; the button bar has no A). BACK stays the
// game's: it leaves the column. Only a menu whose shown list has no rows (the list's model +0x70, vtable +4 with
// +0x74, as the step counts them) is touched, so any other column, AFFINITY and OPTIONS keep the game's own presses.
// LB / RB are not read here.
void OnMenuInput(PPCContext& ctx, uint8_t* base, uint32_t menu, uint32_t input) {
  constexpr uint32_t kMenuPart = 0x6C, kMenuPartVtable = 0x82051DFC, kMenuList = 0x140;
  constexpr uint32_t kListVtable = 0x8204D82C, kModel = 0x70, kModelKey = 0x74, kModelCount = 0x4;
  const bool in_column = g_screen.load() != 0;
  if (!in_column || !menu || !input) return;
  if (Load32(base, menu + kMenuPart) != kMenuPartVtable) return;
  const uint32_t list = Load32(base, menu + kMenuList);
  if (!list || Load32(base, list) != kListVtable) return;
  Guest g(ctx, base);
  const uint32_t model = Load32(base, list + kModel);
  const uint32_t rows = model ? g.CallVirtual(model, kModelCount, {model, Load32(base, list + kModelKey)}) : 0;
  auto take = [&](uint32_t action) {
    return TakeAction(in_column, rows, action) && (g.Call(sub_822D0AC8, {input, kMenuContext, action, 1}) & 0xFF) != 0;
  };
  const bool accept = take(kAccept);
  const bool up = take(kUp);
  const bool down = take(kDown);
  if (accept) {
    // The activate's own guard (OnMenuActivate) would hold too: logged so a run shows both.
    REXLOG_INFO("[achievements] A taken from the game's empty column (nothing to select; its activate {})",
                ActivateAllowedOn(base, menu + kMenuPart) ? "would run" : "would be skipped too");
  }
  if ((up || down) && REXCVAR_GET(fm4_debug_profile_events)) {
    REXLOG_INFO("[achievements] {} taken from the game's empty column list (the page's sound only)",
                up ? "up" : "down");
  }
}

bool OnMenuActivate(const uint8_t* base, uint32_t part) {
  if (ActivateAllowedOn(base, part)) return true;
  REXLOG_INFO("[achievements] the game's menu activated {}'s empty column: skipped (nothing to select)", kLabel);
  return false;
}

}  // namespace fm4::achievements_menu
