// A car card's ratings read "10", never "10.0". A bug fix built into the base port: no
// setting.
//
// How the card prints a rating (default.xex 0.0.4.8, FM4ever's own analysis): each of the
// five rows (SPEED, HANDLING, ACCELERATION, LAUNCH, BRAKING) is a ForzaUI::CProgressNameValue
// (vtable 0x82053C3C). Its update, slot 25 (+0x64, sub_82653A10), sets the bar from the value
// at +0xA8 and the number's text from a CNumUnitString made by sub_829B4A90 (out, f1 value,
// r5 unit, r6 decimals, r7): 0 decimals when the value is >= 10.0 (fcmpu against [0x82000EA4]
// = 10 at 0x82653BBC; call at 0x82653BCC), else 1 decimal (call at 0x82653BEC). The number
// formatter (sub_822CF958, from CNumUnitString's text slot via sub_822D0488) rounds to the
// decimals asked for. So a value just under 10 (9.95 <= v < 10) takes the 1-decimal branch
// and is rounded up to "10.0", while the clamped 10.0 reads "10": e.g. the Sesto Elemento's
// Launch 9.990908 (Data_Car) and an owned LaFerrari's computed Speed 9.997896. MY CARS
// (CCareerCarStats, computed) shows its ratings through this control (seen in game: a logged
// run of every number the UI formatted, the rating texts' call chain at 0x82653C30); the
// dealership's identical card (CStockCarStats, from Data_Car) very probably does too. At the
// bottom the game is consistent: 3.0 reads "3.0", like 3.04.
//
// The fix: when the 1-decimal text would read "10.0" (the formatter's own rounding: value + 0.05 >= 10
// with 1 decimal, sub_822CF958), ask for 0 decimals, as for 10.0 itself. Only the text changes; the
// bar and every stored or computed rating stay as they are.
#include <atomic>
#include <cstdint>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

REX_EXTERN(__imp__sub_829B4A90);  // CNumUnitString create (out, f1 value, r5 unit, r6 decimals, r7)

namespace {

// Return address of CProgressNameValue's 1-decimal call (bl sub_829B4A90 at 0x82653BEC).
constexpr uint32_t kOneDecimalReturn = 0x82653BF0;

}  // namespace

REX_HOOK_RAW(sub_829B4A90) {
  if (uint32_t(ctx.lr) == kOneDecimalReturn && ctx.r6.u32 == 1 && ctx.f1.f64 + 0.5 * 0.1 >= 10.0) {
    ctx.r6.u64 = 0;  // "10", as the 0-decimal branch prints 10.0
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 20) {
      REXLOG_INFO("[card] rating {:.6f} shown as \"10\" (was \"10.0\")", ctx.f1.f64);
    }
  }
  __imp__sub_829B4A90(ctx, base);
}
