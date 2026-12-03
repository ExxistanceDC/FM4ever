// The mode select screen without MARKETPLACE. The tile led to the Xbox
// 360 Marketplace's offer pages, whose every action ends in
// XamShowMarketplaceUI, which the SDK fails: a dead end in the port. A
// fix built into the base port; fm4_hide_marketplace_tile = false gives
// the Xbox 360 screen back (a test aid). COMMUNITY stays for now.
//
// Guest pieces (default.xex 0.0.4.8, FM4ever's own analysis):
//   sub_825EA638  CSplash (scene 0xDD 120_P_PRE_SPLASH): builds the mode select's list, one add-item
//                 call per tile: PLAY CAREER (item 1), COMMUNITY (3), AUTOVISTA (4), FREE PLAY (0,
//                 by sub_826756B0, with its sub list), MARKETPLACE (2: label IDS from [0x82DE0B54],
//                 poster path 0x82046E90, the bl at 0x825EA814), OPTIONS (5, conditional).
//   sub_82675768  a menu list: add an item (list, TRef* label, item, enabled, poster). It ends by
//                 releasing the label (lwz r3,0(r4); if set, vtable +8), so the caller's reference
//                 is consumed either way.
//   The list lays the row out by its item count (sub_82627740 fires "ALIGN_%u", sub_82645DA0
//   "SIZE%u") and navigates by it, so four items take the game's own four-tile layout and the
//   cursor has no gap. The saved selection is clamped to the count (sub_826007C0).
#include <cstdint>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "game/guest_call.h"

REXCVAR_DEFINE_BOOL(fm4_hide_marketplace_tile, true, "FM4",
                    "The mode select screen without the MARKETPLACE tile (the Xbox 360 Marketplace, "
                    "a dead end in the port). false = as on the Xbox 360 (a test aid)");

REX_EXTERN(__imp__sub_82675768);

namespace {

constexpr uint32_t kMarketplaceAddCall = 0x825EA818;  // ctx.lr: after sub_825EA638's bl at +0x1DC
constexpr uint32_t kMarketplaceItem = 2;

}  // namespace

// A menu list's add item: the mode select's MARKETPLACE is not added; its label is released as
// the original would.
REX_HOOK_RAW(sub_82675768) {
  if (uint32_t(ctx.lr) == kMarketplaceAddCall && ctx.r5.u32 == kMarketplaceItem &&
      REXCVAR_GET(fm4_hide_marketplace_tile)) {
    if (const uint32_t label_slot = ctx.r4.u32) {
      if (const uint32_t label = fm4::guest::Load32(base, label_slot)) {
        fm4::guest::Guest g(ctx, base);
        g.CallVirtual(label, 8, {label});  // Release
      }
    }
    static bool logged = false;
    if (!logged) {
      logged = true;
      REXLOG_INFO("[mode-select] MARKETPLACE tile not added");
    }
    return;
  }
  __imp__sub_82675768(ctx, base);
}
