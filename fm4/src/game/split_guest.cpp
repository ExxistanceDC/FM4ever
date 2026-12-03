// Split-screen: player 2 always joins as a guest. The PC has one
// profile, signed in on controller 1, so the Xbox 360's question for
// player 2 - "Use Player 2's gamer profile" or "Play as guest" - had
// one working answer; the first only led to "No gamer profile signed
// in for Player 2". A press of A at "Player 2 press the A button" now
// joins player 2 as a guest at once. A fix built into the base port.
//
// Guest pieces (default.xex 0.0.4.8, own analysis with a runtime trace):
//   CSplash          ForzaUI::CSplash (vtable 0x82046AD4; the mode select and Free Play's tiles).
//                    Slot 30 sub_826013D8(this, context, ?, result) takes its popups' results,
//                    switching on the context it gave each popup; a result is UI4PopupResults
//                    (vtable 0x82024778): +4 the item chosen, +0xC set when cancelled (B).
//   sub_825EAA78     opens PLAYER 2 SELECTION (CPopupSplitP2SelectionBox, scene 0xBF, context 3;
//                    its input sub_825C78B8: A on a controller other than player 1's, or B).
//   context 3        A: sub_825F5858 - player 2's controller ([0x82DC380C] slot 0x4C) already a
//                    player (sub_823EDCE0): the lobby; signed in (sub_823EDC70): sub_825EADA8;
//                    neither (always, on PC): sub_825EAAE0. B: back to one player (slot 0x54 with
//                    1), the tiles.
//   sub_825EAAE0     P2 GAMER PROFILE SIGN IN: sets two players ([0x82DC380C] slot 0x54 with 2) and
//                    opens a CPopupMenu (scene 0xAA, context 4) with "Use Player 2's gamer profile"
//                    (item 0) and "Play as guest" (item 1). Also reached from sub_825F5760 (after
//                    the "No gamer profile signed in" message) and context 2.
//   context 4        B: back to PLAYER 2 SELECTION (sub_825EAA78); item 0: sub_825F56F8 (the
//                    sign-in check and its message); item 1: sub_825E4650 - player 2's controller
//                    joins as a guest (sub_823F5178 on the players object) and the screen goes on
//                    to the SPLIT-SCREEN LOBBY (scene 0xDE).
//   Here: sub_825EAAE0 does what it and the guest answer did together - two players, then
//   sub_825E4650 - without opening the menu. B at PLAYER 2 SELECTION is unchanged.
#include <cstdint>

#include <rex/hook.h>
#include <rex/logging.h>

#include "game/guest_call.h"

REX_EXTERN(sub_825E4650);  // CSplash: player 2 joins as a guest, on to the lobby

namespace {

constexpr uint32_t kPlayers = 0x82DC380C;      // the local players object
constexpr uint32_t kSetPlayerCount = 0x54;     // its vtable slot: the number of local players

}  // namespace

// CSplash: open the P2 GAMER PROFILE SIGN IN menu -> join player 2 as a guest straight away.
REX_HOOK_RAW(sub_825EAAE0) {
  const uint32_t splash = ctx.r3.u32;
  fm4::guest::Guest g(ctx, base);
  if (const uint32_t players = fm4::guest::Load32(base, kPlayers)) {
    g.CallVirtual(players, kSetPlayerCount, {players, 2});
  }
  g.Call(sub_825E4650, {splash});
  REXLOG_INFO("[split-screen] player 2 joins as a guest");
}
