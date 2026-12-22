// My Profile's MY STATS and OPPONENTS pages: one A press, one action and one sound; see my_profile_stats.h.
//
// Guest pieces (default.xex
// 0.0.4.8, FM4ever's own analysis):
//   CMyProfile input  sub_8255B018 (vtable 0x8203EB04 slot 9), every frame the screen has the input. Page mode +0x350
//                 3 (AFFINITY) gives the input to AFFINITY's list alone; otherwise the menu (+0x364, a CMenuCtrl) has
//                 it first (bctrl at 0x8255B0AC, return 0x8255B0B0), and in page modes 1 (MY STATS: the enter event
//                 of column 1 in sub_82591DF8 sets it) and 2 (OPPONENTS: sub_8255B280) the stats list (+0x2B8,
//                 "COMPONENT_STATS_LIST", a ForzaUI::CAnimatedScrollingListCtrl) gets the same input after it (bctrl
//                 at 0x8255B0DC, return 0x8255B0E0), whatever the menu did with it; its result is not used.
//   The menu      CMenuCtrl's input sub_8263EA88 reads ACCEPT (0x42, context 8) without consuming it and runs its
//                 list's activate (sub_82648E98: "Accept" and the item's event 2), result 1.
//   The list      sub_82638DE0 reads the same ACCEPT (its +0x174 set: the stats list's is) and runs its own activate
//                 (part vtable +0x24, sub_826390C0): the list's event 2 (sub_8299B788) and "Accept" again
//                 (0x826391B8, the control's play +0x40). Its up / down are the right stick's (LIST_STYLE 5: actions
//                 0x6A / 0x6B), so the D-pad and left stick move only the menu.
// So every A on MY STATS and OPPONENTS (the A that opens the page included: the page mode is set inside the menu's
// activate, before the list's call) started "Accept" twice in the same frame, sample-aligned: +5.5 dB in the mix
// (fm4_debug_audio_dump, -19.8 dB one, -14.3 dB two), the "louder menu sounds" of GitHub issue 181. Both calls and
// both sounds are the game's own code; the stats list shows no A on those pages and its activate does nothing there.
// The fix: when the menu has acted on A, a consuming read of ACCEPT goes first (sub_822D0AC8 consume 1: the press's
// bit set in the input's +0x1B8, later reads this frame find nothing; uses the same), so the list's own
// read finds no A. Everything else of the list's input stays the game's. The other screens with a CMenuCtrl
// (CMainMenu, CSplash, CCommunityMenu, CPublicLobbySelect, CNatalHomespace) hand no second control the menu's input;
// CMyClan (online only) does.
#include "game/my_profile_stats.h"

#include <rex/logging.h>
#include <rex/ppc/func.h>

REX_EXTERN(sub_822D0AC8);  // a menu action read (input, context, action, consume)

namespace fm4::my_profile_stats {
namespace {

using fm4::guest::Guest;

constexpr uint32_t kMenuCall = 0x8255B0B0;  // CMyProfile's input: return address of its menu's input
constexpr uint32_t kListCall = 0x8255B0E0;  // ... and of its stats list's, page modes 1 and 2
constexpr uint32_t kMenuContext = 8, kAccept = 0x42;

// The game's thread only (screen input).
thread_local bool t_accept_down = false;   // A was down before My Profile's menu read it
thread_local uint32_t t_acted_input = 0;   // the input whose A the menu acted on this frame (0 none)

bool Read(Guest& g, uint32_t input, bool consume) {
  return (g.Call(sub_822D0AC8, {input, kMenuContext, kAccept, consume ? 1u : 0u}) & 0xFF) != 0;
}

}  // namespace

void BeforeMenuInput(PPCContext& ctx, uint8_t* base, uint32_t caller, uint32_t input) {
  t_accept_down = false;
  if (caller != kMenuCall || !input) return;
  Guest g(ctx, base);
  t_accept_down = Read(g, input, false);
}

void AfterMenuInput(uint32_t caller, uint32_t input, bool handled) {
  if (caller != kMenuCall) return;
  // The menu checks A first and returns 1 after its activate, so A down and handled = it acted on A.
  t_acted_input = t_accept_down && handled ? input : 0;
  t_accept_down = false;
}

void BeforeListInput(PPCContext& ctx, uint8_t* base, uint32_t caller, uint32_t input) {
  if (caller != kListCall) return;
  const uint32_t acted = t_acted_input;
  t_acted_input = 0;
  if (!acted || acted != input) return;
  Guest g(ctx, base);
  if (Read(g, input, true)) {
    REXLOG_INFO("[my profile] A kept from the stats list: the menu acted on it (one activate, one sound)");
  }
}

}  // namespace fm4::my_profile_stats
