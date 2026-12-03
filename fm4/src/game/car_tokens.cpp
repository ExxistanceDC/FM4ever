// Car Tokens removed from the UI.
//
// Car Tokens were FM4's paid currency (bought with Microsoft Points on the Xbox 360 Marketplace).
// The port has no marketplace, so every token price, balance and "buy tokens" offer is a dead end:
// credits are the only currency (unicorns are bought with credits). A fix built into the
// base port; fm4_hide_car_tokens = false gives the Xbox 360 behaviour back (a test aid: every hook
// below then passes through).
//
// Where tokens appeared (the 19 carflow.str strings with "Car Token" in them):
//
//  - The dealership's car view, CCarColorSelect (vtable 0x82027E34). Its set-up (slot 5,
//    sub_8250BA70), when the screen is the dealership (state 0xB):
//      - the price's second line "or {0} CAR TOKENS" (IDS_TokenCost, +0x8B4): the string is empty;
//      - the help bar's Y "BUY MORE CAR TOKENS" (IDS_BuyMoreCarTokens, sub_8263F978(bar, 3, text)
//        at +0xB00): not added; and its input (slot 9, sub_82512EA8) asks the matcher sub_82519408
//        for its five actions {0x56, 0x59, 0x42, 0x7E, 0x81}, where 0x81 opens the token purchase
//        screen (sub_824F3EB8, scene 0x10): asked for the first four only;
//      - the first-time CAR TOKENS help popup (sub_824F3FE0, IDS_CarToken_Title / _Desc, +0xB40):
//        not shown.
//    Its update (slot 2, sub_824FFFD8): once the token balance has come in (+0x1EC), the event
//    SHOW_TOKEN_INFO (name hash at 0x82DDDC4C) shows "/ {0} CAR TOKENS" (IDS_NumTokenAvailable):
//    the event is not sent and the string is empty.
//  - The buy popup, sub_82515B18 (from the car view's A, sub_82517F38+0x74). It builds a
//    SPopup desc (sub_82514F70(desc, kind, title, text, buttons begin, end), at +0x9C0) of
//    0x2C-byte buttons (sub_825B1478: +0 pad button 0 A / 1 B / 2 X / 3 Y, +4 the result, +8 the
//    label TRef, +0xC the action); the popup's result goes to the screen's slot 30
//    (sub_82518098), switched on the kind:
//      - kind 1, enough credits: "Do you want to buy this car for {0} or {1} Car Tokens and then
//        get in the car?" (IDS_Buy_Confirm_Msg) with A BUY WITH CR (result 0), B BACK (1) and
//        X BUY WITH CAR TOKEN (6 -> the token confirmation sub_82516588): the X button is dropped
//        and the text is "Do you want to buy this car for {0} and then get in the car?";
//      - kind 2, not enough credits (+0x168): "INSUFFICIENT CR!" and "You
//        currently do not have enough CR to buy this car. Would you like to buy it with {1} Car
//        Tokens instead? / Car Tokens available: {0}" (IDS_Buy_Car_NotEnoughCredits) with X BUY
//        WITH CAR TOKEN (0 -> sub_82516588), B BACK (1) and Y BUY MORE CAR TOKENS (6 -> the
//        purchase screen): the text keeps its first sentence, the X button becomes A OK, the Y
//        button is dropped, and the popup is kind 3 (the garage-full popup's, whose result does
//        nothing) - A and B just close it;
//      - kind 3, garage full, and the first-car flow (state 9): no tokens, unchanged.
//    The token confirmation and purchase popups (sub_82516588: IDS_SpendCarToken,
//    IDS_Buy_Confirm_CarToken_*, IDS_Buy_Car_NotEnoughCarTokens, IDS_Buy_Insufficient_CarTokens_
//    Title; the errors IDS_Buy_Error_*_CarToken in slot 30; the purchase screen sub_825ABCB8 with
//    IDS_BuyCarToken_*) are reached only from the buttons and the input above, so no longer at all.
//
// Strings: every lookup is sub_822B1A18(out TRef*, table name, string id);
// the ids of the carflow entries are held in globals the game fills at
// start (the name's hash; the static initialiser stores it). The hook that
// serves lookups is in pc_settings_menu.cpp (one function, one hook) and
// asks OverrideString first. These texts are English, like the PC pages'.
#include <cstdint>
#include <cstring>
#include <string_view>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "game/guest_call.h"

REXCVAR_DEFINE_BOOL(fm4_hide_car_tokens, true, "FM4",
                    "Car Tokens (the Xbox 360 Marketplace currency) are taken out of the UI: no "
                    "token prices, balance or buy-token offers; credits are the only currency. "
                    "false = as on the Xbox 360 (a test aid)");

REX_EXTERN(__imp__sub_824F3FE0);
REX_EXTERN(__imp__sub_8263F978);
REX_EXTERN(__imp__sub_82519408);
REX_EXTERN(__imp__sub_82514F70);
REX_EXTERN(__imp__sub_822B1C88);
REX_EXTERN(__imp__sub_822B1A18);

namespace fm4::car_tokens {
namespace {

using guest::Load32;
using guest::Store32;

// Return addresses (ctx.lr) of the calls the hooks change; each is the instruction after the bl /
// bctrl in the function named.
constexpr uint32_t kBuyMoreLabelCall = 0x8250C574;  // sub_8250BA70+0xB00: help bar Y label
constexpr uint32_t kCarViewInputCall = 0x825130D4;  // sub_82512EA8+0x228: action matcher
constexpr uint32_t kBuyPopupDescCall = 0x825164DC;  // sub_82515B18+0x9C0: popup desc

constexpr uint32_t kShowTokenInfoEvent = 0x82DDDC4C;  // "SHOW_TOKEN_INFO" (sub_82D0D3E0)
constexpr uint32_t kHelpButtonsTable = 0x8200A344;    // "HelpButtons"
constexpr uint32_t kIdsOk = 0x82DE0B64;               // HelpButtons IDS_OK
constexpr uint32_t kBuyTokensAction = 0x81;           // the car view's input action for Y

constexpr uint32_t kButtonSize = 0x2C;
constexpr uint32_t kResultBuyWithTokens = 6;  // kind 1's X button

struct Entry {
  uint32_t global;   // the guest global holding the string id
  const char* text;  // what the lookup returns instead ("" = nothing shown)
};

// carflow.str entries (English text of the original in the comment).
constexpr Entry kEntries[] = {
    // "or {0} CAR TOKENS": the price's second line in the dealership's car view.
    {0x82DE1630, ""},  // IDS_TokenCost
    // "/ {0} CAR TOKENS": the token balance on the car view.
    {0x82DE15C4, ""},  // IDS_NumTokenAvailable
    // "BUY MORE CAR TOKENS": the car view's Y (no longer added) and the Y of kind 2 (dropped).
    {0x82DE1568, ""},  // IDS_BuyMoreCarTokens
    // "Do you want to buy this car for {0} or {1} Car Tokens and then get in the car?"
    {0x82DE1558, "Do you want to buy this car for {0} and then get in the car?"},
    // "You currently do not have enough CR to buy this car.  Would you like to buy it with {1}
    // Car Tokens instead?\n\nCar Tokens available: {0}"
    {0x82DE151C, "You currently do not have enough CR to buy this car."},
};

bool IsCarFlow(const uint8_t* base, uint32_t table) {
  if (!table) return false;
  const char* name = reinterpret_cast<const char*>(base + table);
  constexpr std::string_view kCarFlow = "carflow";
  for (size_t i = 0; i <= kCarFlow.size(); ++i) {
    const char c = name[i];
    const char lower = (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c;
    if (i == kCarFlow.size()) return c == '\0';
    if (lower != kCarFlow[i]) return false;
  }
  return false;
}

}  // namespace

// Returns true when the lookup was answered (out already holds the string, r3 = out).
bool OverrideString(PPCContext& ctx, uint8_t* base) {
  if (!REXCVAR_GET(fm4_hide_car_tokens)) return false;
  const uint32_t id = ctx.r5.u32;
  if (!id || !IsCarFlow(base, ctx.r4.u32)) return false;  // ids are 16-bit hashes: check the table
  for (const Entry& e : kEntries) {
    if (Load32(base, e.global) != id) continue;
    const uint32_t out = ctx.r3.u32;
    guest::Guest g(ctx, base);
    Store32(base, out, g.String(e.text));
    ctx.r3.u64 = out;
    return true;
  }
  return false;
}

}  // namespace fm4::car_tokens

using namespace fm4::car_tokens;

// The first-time CAR TOKENS help popup (this = the car view screen).
REX_HOOK_RAW(sub_824F3FE0) {
  if (REXCVAR_GET(fm4_hide_car_tokens)) {
    REXLOG_INFO("[car-tokens] first-time CAR TOKENS help not shown");
    return;
  }
  __imp__sub_824F3FE0(ctx, base);
}

// Help bar: set slot r4's label (r3 = the bar, r5 = the label TRef*).
REX_HOOK_RAW(sub_8263F978) {
  if (uint32_t(ctx.lr) == kBuyMoreLabelCall && REXCVAR_GET(fm4_hide_car_tokens)) {
    REXLOG_INFO("[car-tokens] car view: Y BUY MORE CAR TOKENS not added");
    return;
  }
  __imp__sub_8263F978(ctx, base);
}

// Input action matcher (r3 = screen, r4 = input, r5 = action list, r6 = count) -> the matched
// entry or 0. The car view's list ends with 0x81, the Y that opens the token purchase screen.
REX_HOOK_RAW(sub_82519408) {
  if (uint32_t(ctx.lr) == kCarViewInputCall && REXCVAR_GET(fm4_hide_car_tokens)) {
    const uint32_t count = ctx.r6.u32;
    if (count && Load32(base, ctx.r5.u32 + 4 * (count - 1)) == kBuyTokensAction) {
      ctx.r6.u64 = count - 1;
    }
  }
  __imp__sub_82519408(ctx, base);
}

// A UI scene event (r3 = scene, r4 = event name hash): the car view's SHOW_TOKEN_INFO is not sent.
REX_HOOK_RAW(sub_822B1C88) {
  if (ctx.r4.u32 && REXCVAR_GET(fm4_hide_car_tokens) &&
      ctx.r4.u32 == Load32(base, kShowTokenInfoEvent)) {
    REXLOG_INFO("[car-tokens] car view: SHOW_TOKEN_INFO not sent");
    return;
  }
  __imp__sub_822B1C88(ctx, base);
}

// The dealership buy popup's desc (r3 = desc, r4 = kind, r5 / r6 = title / text TRef*, r7 / r8 =
// the buttons [begin, end), copied by the desc).
REX_HOOK_RAW(sub_82514F70) {
  if (uint32_t(ctx.lr) == kBuyPopupDescCall && REXCVAR_GET(fm4_hide_car_tokens)) {
    const uint32_t kind = ctx.r4.u32;
    const uint32_t begin = ctx.r7.u32, end = ctx.r8.u32;
    const uint32_t count = (end - begin) / kButtonSize;
    if (kind == 1 && count == 3 &&
        Load32(base, begin + 2 * kButtonSize + 4) == kResultBuyWithTokens) {
      // Enough credits: A BUY WITH CR, B BACK; X BUY WITH CAR TOKEN dropped.
      ctx.r8.u64 = end - kButtonSize;
      REXLOG_INFO("[car-tokens] buy popup: X BUY WITH CAR TOKEN dropped");
    } else if (kind == 2 && count == 3) {
      // Not enough credits: X BUY WITH CAR TOKEN becomes A OK, B BACK stays, Y BUY MORE CAR
      // TOKENS is dropped, and the popup is the garage-full kind, whose result does nothing: A and
      // B both just close it.
      const uint32_t button = begin;
      fm4::guest::Guest g(ctx, base);
      const uint32_t slot = g.Alloc(4);
      Store32(base, slot, 0);
      g.Call(__imp__sub_822B1A18, {slot, kHelpButtonsTable, Load32(base, kIdsOk)});
      const uint32_t ok = Load32(base, slot);
      if (ok) {
        const uint32_t old = Load32(base, button + 8);
        Store32(base, button + 8, ok);  // the lookup's reference moves to the button
        if (old) g.CallVirtual(old, 8, {old});  // Release
        Store32(base, button + 0, 0);           // pad button A
        Store32(base, button + 4, 1);           // result 1, as B BACK
        ctx.r8.u64 = end - kButtonSize;         // A OK, B BACK
      } else {
        ctx.r7.u64 = begin + kButtonSize;       // B BACK alone
        ctx.r8.u64 = end - kButtonSize;
      }
      ctx.r4.u64 = 3;
      REXLOG_INFO("[car-tokens] insufficient credits popup: {}, token buttons dropped",
                  ok ? "A OK + B BACK" : "B BACK");
    }
  }
  __imp__sub_82514F70(ctx, base);
}
