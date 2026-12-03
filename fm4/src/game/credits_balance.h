// INFINITE MONEY's balance rule: the "virtual balance". The profile keeps its real
// balance; while the row is on, the game is shown max(real, floor), a purchase below
// the shown balance is dropped and a write above it (race winnings, a sale) adds its
// difference to the real balance. The save holds the real balance, so turning the
// row off shows it again. A custom floor below the cap only tops the balance up:
// with the real balance at or above it, money is spent and earned as in the base
// game (research change 4). Pure functions, unit-tested by credits_balance_test.cpp.
#pragma once

#include <cstdint>

namespace fm4::credits {

// SetCredits' own clamp (sub_82405FC0: cmplw against 0x3B9AC9FF).
inline constexpr uint32_t kCap = 999999999u;

// The fm4_credits_floor setting as a floor: 0 = off, at most the cap.
constexpr uint32_t Floor(int32_t setting) {
  if (setting <= 0) return 0;
  return uint32_t(setting) > kCap ? kCap : uint32_t(setting);
}

// The balance the game is shown: every getter and the change notification.
constexpr uint32_t Shown(uint32_t real, uint32_t floor) { return real < floor ? floor : real; }

// What a SetCredits(value) call does: `write` false = dropped (the original is not called), else
// the original runs with `value` (it clamps to the cap itself).
struct Write {
  bool write;
  uint32_t value;
};

constexpr Write Filter(uint32_t real, uint32_t floor, uint32_t value) {
  if (floor == 0) return {true, value};                    // off: the base game
  if (floor < kCap && real >= floor) return {true, value};  // a custom floor already met
  // The game computed `value` from the shown balance (a getter plus or minus an amount), so the
  // difference is the price or the payout.
  const uint32_t shown = Shown(real, floor);
  if (value <= shown) return {false, real};  // a purchase (or no change): free
  const uint64_t sum = uint64_t(real) + (value - shown);
  return {true, sum > kCap ? kCap : uint32_t(sum)};
}

}  // namespace fm4::credits
