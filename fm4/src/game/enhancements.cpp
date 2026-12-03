// Gameplay enhancements the player opts into (roadmap: an ENHANCEMENTS page next to the PC settings pages).
//
// INFINITE MONEY. The balance is one u32,
// the node "Main/Credits" (path literal 0x8200F314, one copy in the image) of the CForzaProfile
// property tree at profile+0x10, with no copy or checksum; the save holds the whole tree. The hooks
// keep that real balance and show the game a virtual one (game\credits_balance.h):
//   - every read reaches the node through GetCredits (sub_823E5700, r3 = profile -> r3) or the
//     generic profile getter (sub_82385178, r3 = out variant, r4 = profile, r5 = path; the career's
//     getter sub_823E6300 and seven inline readers call it with the path), and both return
//     max(real, floor);
//   - SetCredits (sub_82405FC0, r3 = profile, r4 = value; clamps to 999,999,999, writes the node,
//     marks it for the online sync and notifies) is the only writer through the path. Every caller
//     computes its value from a getter plus or minus an amount, so a value below the shown balance
//     is a purchase (dropped) and one above it winnings or a sale (its difference goes to the real
//     balance);
//   - its change notification (sub_823F4DA8, r3 = profile, r4 = value; only caller SetCredits, only
//     subscriber the career bar) is shown the virtual balance too, so the bar stays at the floor
//     after winnings.
// Nothing changes while the profile's tree is not loaded (profile+0x18 == 0: the generic getter
// returns an empty variant).
#include "game/enhancements.h"

#include <atomic>
#include <cstdint>
#include <cstring>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "game/credits_balance.h"
#include "game/guest_call.h"

REXCVAR_DEFINE_INT32(fm4_credits_floor, 0, "FM4",
                     "Enhancement: the credits the game shows are at least this; purchases below it "
                     "are free and winnings add to the real balance, which the save keeps and shows "
                     "again at 0; 999999999 = infinite money. 0 = off")
    .range(0, 999999999);

REX_EXTERN(sub_8251BCD0);  // the active user's CForzaProfile, or 0
REX_EXTERN(__imp__sub_82385178);
REX_EXTERN(__imp__sub_823E5700);
REX_EXTERN(__imp__sub_82405FC0);
REX_EXTERN(__imp__sub_823F4DA8);

namespace {

using fm4::guest::Load32;
using fm4::guest::Store32;

constexpr uint32_t kCreditsPath = 0x8200F314;  // "Main/Credits"

uint32_t Floor() { return fm4::credits::Floor(REXCVAR_GET(fm4_credits_floor)); }

// The profile's tree is loaded (the generic getter's own test).
bool Loaded(const uint8_t* base, uint32_t profile) { return profile && base[profile + 0x18] != 0; }

// The real balance, read past the GetCredits hook. The original reads the node directly
// (sub_822D4D90), not through the generic getter. Called like a call the hook's caller made itself:
// the generated code keeps lr and the non-volatile registers, and the volatile ones are free at a
// call boundary.
uint32_t RealBalance(PPCContext& ctx, uint8_t* base, uint32_t profile) {
  ctx.r3.u64 = profile;
  __imp__sub_823E5700(ctx, base);
  return ctx.r3.u32;
}

// One log line per new (real, shown) pair seen by a getter, so a log shows what the game read.
void LogRead(const char* getter, uint32_t real, uint32_t shown) {
  static std::atomic<uint64_t> last{~0ull};
  const uint64_t pair = (uint64_t(real) << 32) | shown;
  if (last.exchange(pair) != pair) {
    REXLOG_INFO("[enhancements] credits read ({}): real {} shown {}", getter, real, shown);
  }
}

}  // namespace

// CForzaProfile::GetValue(out, profile, path) -> out: the credits path's value is the shown balance.
// The value sits at out+8; out+0x10 is the variant's type, and types 11-16 own a pointer at +8
// (sub_822EA6A8 frees them), so only other types are written (the credits node is a u32, type 3; a
// missing node is empty, type -1).
REX_HOOK_RAW(sub_82385178) {
  const uint32_t out = ctx.r3.u32, profile = ctx.r4.u32, path = ctx.r5.u32;
  __imp__sub_82385178(ctx, base);
  if (path != kCreditsPath) return;
  const uint32_t floor = Floor();
  if (!floor || !out || !Loaded(base, profile)) return;
  const int32_t type = int32_t(Load32(base, out + 0x10));
  if (type >= 11 && type <= 16) return;
  const uint32_t real = Load32(base, out + 8);
  const uint32_t shown = fm4::credits::Shown(real, floor);
  LogRead("GetValue", real, shown);
  if (shown != real) Store32(base, out + 8, shown);
}

// GetCredits(profile) -> u32.
REX_HOOK_RAW(sub_823E5700) {
  const uint32_t profile = ctx.r3.u32;
  __imp__sub_823E5700(ctx, base);
  const uint32_t floor = Floor();
  if (!floor || !Loaded(base, profile)) return;
  const uint32_t real = ctx.r3.u32;
  const uint32_t shown = fm4::credits::Shown(real, floor);
  LogRead("GetCredits", real, shown);
  ctx.r3.u64 = shown;
}

// SetCredits(profile, value): filtered by the balance rule while the floor is set.
REX_HOOK_RAW(sub_82405FC0) {
  const uint32_t profile = ctx.r3.u32, value = ctx.r4.u32;
  const uint32_t floor = Floor();
  if (!floor || !Loaded(base, profile)) {
    __imp__sub_82405FC0(ctx, base);
    return;
  }
  const uint32_t real = RealBalance(ctx, base, profile);
  const fm4::credits::Write w = fm4::credits::Filter(real, floor, value);
  if (!w.write) {
    REXLOG_INFO("[enhancements] SetCredits({}): real {} shown {} - dropped (floor {})", value, real,
                fm4::credits::Shown(real, floor), floor);
    return;
  }
  REXLOG_INFO("[enhancements] SetCredits({}): real {} shown {} -> real {} (floor {})", value, real,
              fm4::credits::Shown(real, floor), w.value, floor);
  ctx.r3.u64 = profile;
  ctx.r4.u64 = w.value;
  __imp__sub_82405FC0(ctx, base);
}

// The credits change notification (profile, new real balance): the subscribers get the shown one.
REX_HOOK_RAW(sub_823F4DA8) {
  const uint32_t floor = Floor();
  if (floor) ctx.r4.u64 = fm4::credits::Shown(ctx.r4.u32, floor);
  __imp__sub_823F4DA8(ctx, base);
}

namespace fm4::enhancements {

void RefreshCredits(PPCContext& ctx, uint8_t* base) {
  fm4::guest::Guest g(ctx, base);
  const uint32_t profile = g.Call(sub_8251BCD0, {});
  if (!Loaded(base, profile)) return;
  const uint32_t floor = Floor();
  const uint32_t real = g.Call(__imp__sub_823E5700, {profile});
  const uint32_t shown = fm4::credits::Shown(real, floor);
  REXLOG_INFO("[enhancements] credits shown {} (real {}, floor {})", shown, real, floor);
  g.Call(__imp__sub_823F4DA8, {profile, shown});
}

}  // namespace fm4::enhancements
