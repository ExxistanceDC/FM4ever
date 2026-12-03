// Unit test of INFINITE MONEY's balance rule (game\credits_balance.h): built only when
// asked for, then run:
//   cmake --build out\fm4 --target fm4_credits_balance_test
//   out\fm4\fm4_credits_balance_test.exe        (exit code 0 = every case passed)
//
// A small model of the game's transactions on one profile: every reader goes through the shown
// balance, and every write is a getter plus or minus an amount into SetCredits (TrySpend
// sub_82414640, the race payout sub_8249CE20, AddCredits sub_824145F8, the car / part sales), with
// SetCredits' own clamp after the filter.
#include <cstdint>
#include <cstdio>

#include "game/credits_balance.h"

using namespace fm4::credits;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what, uint32_t got, uint32_t want) {
  if (ok) return;
  ++g_failed;
  std::printf("FAIL %s: got %u, want %u\n", what, got, want);
}
void Expect(const char* what, uint32_t got, uint32_t want) { Check(got == want, what, got, want); }

struct Profile {
  uint32_t real = 0;    // the tree's node, what the save holds
  uint32_t floor = 0;   // fm4_credits_floor as a floor
  uint32_t bar = 0;     // the career bar: the last value the change notification pushed
  int writes = 0;       // SetCredits calls that reached the original

  uint32_t Read() const { return Shown(real, floor); }  // either getter
  void SetCredits(uint32_t value) {
    const Write w = Filter(real, floor, value);
    if (!w.write) return;
    ++writes;
    const uint32_t v = w.value > kCap ? kCap : w.value;  // the original's clamp
    if (v == real) return;                                // the original's "no change" test
    real = v;
    bar = Shown(v, floor);                                // the notification hook
  }
  // TrySpend: 1 = paid.
  bool Buy(uint32_t price) {
    const uint32_t have = Read();
    if (have < price) return false;
    SetCredits(have - price);
    return true;
  }
  void Earn(uint32_t amount) { SetCredits(Read() + amount); }
};

void Off() {
  Profile p;
  p.real = 50000;
  Expect("off: shown", p.Read(), 50000);
  Check(!p.Buy(60000), "off: cannot afford", 1, 0);
  Check(p.Buy(20000), "off: buy", 0, 1);
  Expect("off: buy spends", p.real, 30000);
  p.Earn(12345);
  Expect("off: earn", p.real, 42345);
  p.SetCredits(0);
  Expect("off: an absolute set", p.real, 0);
  p.real = kCap - 10;
  p.Earn(100);
  Expect("off: the cap", p.real, kCap);
}

void Infinite() {
  Profile p;
  p.real = 50000;
  p.floor = Floor(999999999);
  Expect("on: shown", p.Read(), kCap);
  Check(p.Buy(150000000), "on: an expensive car", 0, 1);
  Expect("on: the purchase is free", p.real, 50000);
  Check(p.Buy(0), "on: a price of 0", 0, 1);
  Expect("on: a price of 0 changes nothing", p.real, 50000);
  Expect("on: no write for a purchase", uint32_t(p.writes), 0);
  p.Earn(25000);  // race payout
  Expect("on: winnings go to the real balance", p.real, 75000);
  Expect("on: the bar after winnings", p.bar, kCap);
  p.Earn(5000);  // a level-up bonus right after (a fresh read each time)
  Expect("on: a second earning", p.real, 80000);
  p.SetCredits(0);  // the pre-game "set to 0", the migration clamp, a server set
  Expect("on: an absolute set is dropped", p.real, 80000);
  p.floor = 0;  // OFF
  Expect("off again: the real balance shows", p.Read(), 80000);
  // A balance the old behaviour already raised stays at the cap and cannot grow past it.
  Profile q;
  q.real = kCap;
  q.floor = kCap;
  q.Earn(1000000);
  Expect("on: a real balance at the cap", q.real, kCap);
  Check(q.Buy(1000), "on: buy at the cap", 0, 1);
  Expect("on: buying at the cap is free", q.real, kCap);
  // A payout the u32 sum would only wrap above 3.29e9: none in the game, but the clamp holds.
  Profile r;
  r.real = 900000000;
  r.floor = kCap;
  r.SetCredits(0xFFFFFFFFu);
  Expect("on: a huge write clamps", r.real, kCap);
}

void CustomBelowReal() {
  // Floor 2,000,000, real 5,000,000: money is real.
  Profile p;
  p.real = 5000000;
  p.floor = Floor(2000000);
  Expect("custom, met: shown", p.Read(), 5000000);
  Check(p.Buy(1000000), "custom, met: buy", 0, 1);
  Expect("custom, met: the purchase costs", p.real, 4000000);
  p.Earn(30000);
  Expect("custom, met: earn", p.real, 4030000);
  // A purchase that takes the balance below the floor is paid in full; after it the floor shows.
  Check(p.Buy(3500000), "custom, met: buy below the floor", 0, 1);
  Expect("custom, met: paid in full", p.real, 530000);
  Expect("custom, met: then the floor shows", p.Read(), 2000000);
  Expect("custom, met: the bar shows the floor", p.bar, 2000000);
  // Now below the floor: free, and winnings add their difference.
  Check(p.Buy(1500000), "custom, below: buy", 0, 1);
  Expect("custom, below: free", p.real, 530000);
  p.Earn(100000);
  Expect("custom, below: winnings", p.real, 630000);
  p.floor = 0;
  Expect("custom, off: the real balance", p.Read(), 630000);
}

void CustomAboveReal() {
  // Floor 2,000,000, real 300,000: purchases are free until the real balance reaches the floor.
  Profile p;
  p.real = 300000;
  p.floor = Floor(2000000);
  Expect("custom above: shown", p.Read(), 2000000);
  Check(!p.Buy(2500000), "custom above: dearer than the floor", 1, 0);
  Check(p.Buy(1999999), "custom above: buy", 0, 1);
  Expect("custom above: free", p.real, 300000);
  p.Earn(1800000);  // reaches the floor
  Expect("custom above: winnings", p.real, 2100000);
  Expect("custom above: shown after", p.Read(), 2100000);
  Check(p.Buy(100000), "custom above, now met: buy", 0, 1);
  Expect("custom above, now met: it costs", p.real, 2000000);
  Check(p.Buy(1), "custom above, at the floor: buy", 0, 1);
  Expect("custom above, at the floor: it costs", p.real, 1999999);
}

void Floors() {
  Expect("Floor(0)", Floor(0), 0);
  Expect("Floor(-5)", Floor(-5), 0);
  Expect("Floor(2000000)", Floor(2000000), 2000000);
  Expect("Floor(above the cap)", Floor(2000000000), kCap);
  Expect("Shown(real above)", Shown(7, 5), 7);
  Expect("Shown(real below)", Shown(3, 5), 5);
  Expect("Shown(off)", Shown(3, 0), 3);
}

}  // namespace

int main() {
  Floors();
  Off();
  Infinite();
  CustomBelowReal();
  CustomAboveReal();
  if (g_failed) {
    std::printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  std::printf("credits balance: every case passed\n");
  return 0;
}
