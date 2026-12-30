// Unit test of GAMEPLAY's rules (game\gameplay_rules.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_gameplay_rules_test
//   out\fm4\fm4_gameplay_rules_test.exe        (exit code 0 = every case passed)
#include <cstdio>
#include <string>

#include "game/gameplay_rules.h"

using namespace fm4::gameplay_rules;

namespace {

int g_failed = 0;

void ExpectText(const char* what, const std::string& got, const std::string& want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s:\n  got  %s\n  want %s\n", what, got.c_str(), want.c_str());
}

void Expect(const char* what, bool ok) {
  if (ok) return;
  ++g_failed;
  std::printf("FAIL %s\n", what);
}

// Every statement on one line of its own, ending in ";\r\n" (the game's SQLite runs an execute patch line by line).
bool OneStatementPerLine(const std::string& sql) {
  size_t start = 0;
  while (start < sql.size()) {
    const size_t end = sql.find("\r\n", start);
    if (end == std::string::npos) return false;
    const std::string line = sql.substr(start, end - start);
    if (line.empty() || line.back() != ';' || line.find(';') != line.size() - 1 || line.find('\n') != std::string::npos) {
      return false;
    }
    start = end + 2;
  }
  return true;
}

}  // namespace

int main() {
  // Every row ORIGINAL: no statement, so no package.
  ExpectText("all original", Sql(Rules{}), "");
  Expect("AI cap original", AiTireCap(Rules{}) == 0.0f);

  // Values other than the page's own are the game's own.
  Rules odd;
  odd.prize_money = 75;
  odd.event_length = 120;
  ExpectText("unknown percents", Sql(odd), "");

  // Each row alone gives its own statements only.
  Rules r;
  r.fuel_tanks = true;
  ExpectText("fuel", Sql(r), kFuelTanksSql);
  r = {};
  r.tire_wear = true;
  ExpectText("wear", Sql(r), kTireWearSql);
  r = {};
  r.tire_grip = true;
  // TIRE GRIP MORE writes no statement: the database, from which every PI, class and stat bar is rated,
  // keeps Turn 10's tyres; only the race cars' tyres get MoreGrip's values. Alone it makes no package at all.
  ExpectText("grip: no statement", Sql(r), "");
  Expect("grip AI cap", AiTireCap(r) == 1.15f);
  {
    const TireGrip t{1.25f, 1.25f, 1.0f, 1.25f, 0.5f, 1.0f};
    // Compounds 1-8: each of the six x 1.1 to 6 decimals (the reference statement's ROUND(x * 1.1, 6)).
    for (int c = 1; c <= 8; ++c) {
      const TireGrip m = MoreGrip(c, t);
      Expect("grip 1-8 x 1.1", m.lat == 1.375f && m.brake == 1.375f && m.accel0 == 1.1f && m.accel1 == 1.375f &&
                                   m.fric0 == 0.55f && m.fric1 == 1.1f);
    }
    // The drag tire: its two acceleration scales 2.0, the rest as they are.
    const TireGrip drag = MoreGrip(kDragTireCompound, TireGrip{1.25f, 0.75f, 1.25f, 1.25f, 0.5f, 1.25f});
    Expect("grip drag", drag == (TireGrip{1.25f, 0.75f, 2.0f, 2.0f, 0.5f, 1.25f}));
    // Any other id (none in the game: List_TireCompound has 1-9) and 0 (no compound read) unchanged.
    for (int c : {0, -1, 10, 1009}) Expect("grip other compounds unchanged", MoreGrip(c, t) == t);
    // To 6 decimals: 1.234567 x 1.1 = 1.3580237 -> 1.358024; 1.2345 x 1.1 = 1.35795 (no rounding).
    Expect("grip rounds to 6 decimals", GripTimes11(1.234567f) == 1.358024f && GripTimes11(1.2345f) == 1.35795f);
    // The compound id as the loader reads it: the column's text.
    Expect("compound id", CompoundId("5", 1) == 5 && CompoundId("9", 1) == 9 && CompoundId("12", 2) == 12);
    Expect("compound id: not a number", CompoundId("", 0) == 0 && CompoundId("5x", 2) == 0 &&
                                            CompoundId("-1", 2) == 0 && CompoundId("1234567890", 10) == 0);
  }
  r = {};
  r.countersteer = true;
  ExpectText("countersteer", Sql(r), kCountersteerSql);
  r = {};
  r.prize_money = 50;
  ExpectText("prize half", Sql(r), kPrizeHalfSql);
  r.prize_money = 200;
  ExpectText("prize double", Sql(r), kPrizeDoubleSql);
  r = {};
  r.event_length = 110;
  ExpectText("event length 110", Sql(r), kEventLength110Sql);
  r.event_length = 125;
  ExpectText("event length 125", Sql(r), kEventLength125Sql);
  r.event_length = 150;
  ExpectText("event length 150", Sql(r), kEventLength150Sql);
  r.event_length = 175;
  ExpectText("event length 175", Sql(r), kEventLength175Sql);
  r.event_length = 200;
  ExpectText("event length 200", Sql(r), kEventLength200Sql);
  r.event_length = 250;
  ExpectText("event length 250", Sql(r), kEventLength250Sql);
  // (n x percent + 99) / 100 is ceil(n x factor); at 150 it is the mod's (3n + 1) / 2.
  for (int n = 2; n <= 40; ++n) {
    Expect("150 = (3n + 1) / 2", (n * 150 + 99) / 100 == (n * 3 + 1) / 2);
    Expect("110 = ceil(1.1 n)", (n * 110 + 99) / 100 == (n * 11 + 9) / 10);
    Expect("125 = ceil(1.25 n)", (n * 125 + 99) / 100 == (n * 5 + 3) / 4);
    Expect("175 = ceil(1.75 n)", (n * 175 + 99) / 100 == (n * 7 + 3) / 4);
    Expect("200 = 2 n", (n * 200 + 99) / 100 == 2 * n);
    Expect("250 = ceil(2.5 n)", (n * 250 + 99) / 100 == (n * 5 + 1) / 2);
  }
  // WORLD TOUR LENGTH's laps (the hooks) follow EVENT LENGTH's statement: n >= 2 -> MIN((n x p + 99) / 100, 75).
  for (int p : {110, 125, 150, 175, 200, 250}) {
    Expect("length percent", IsLengthPercent(p));
    for (int n = 2; n <= 127; ++n) {
      const int want = (n * p + 99) / 100 < 75 ? (n * p + 99) / 100 : 75;
      Expect("world tour laps = event length's rule", LongerLaps(n, p) == want);
      Expect("world tour laps longer", LongerLaps(n, p) > n || n >= 75);
    }
    // One lap, 0 and -1 (a stop without laps of its own: Races.NumLaps) and other negatives stay.
    for (int n : {1, 0, -1, -128}) Expect("world tour special laps unchanged", LongerLaps(n, p) == n);
  }
  // ORIGINAL (100) and unknown percents change nothing.
  for (int p : {100, 0, 120, 300, -1}) {
    Expect("not a length percent", !IsLengthPercent(p));
    for (int n = -1; n <= 15; ++n) Expect("original world tour laps", LongerLaps(n, p) == n);
  }
  // The payout caps' factor: the larger length factor x PRIZE MONEY's; 1 with every row ORIGINAL (the game's caps).
  Expect("caps original", PayoutCapFactor(100, 100, 100) == 1.0 && ScaledCap(50000, 1.0) == 50000);
  Expect("caps unknown values", PayoutCapFactor(120, 300, 75) == 1.0);
  Expect("caps event length", PayoutCapFactor(150, 100, 100) == 1.5 && ScaledCap(50000, 1.5) == 75000);
  Expect("caps world tour", PayoutCapFactor(100, 200, 100) == 2.0);
  Expect("caps the larger length", PayoutCapFactor(125, 175, 100) == 1.75 && PayoutCapFactor(250, 110, 100) == 2.5);
  Expect("caps double +100%", PayoutCapFactor(100, 200, 200) == 4.0 && ScaledCap(50000, 4.0) == 200000);
  Expect("caps double +150%", ScaledCap(50000, PayoutCapFactor(250, 100, 200)) == 250000);
  Expect("caps half", PayoutCapFactor(100, 100, 50) == 0.5 && ScaledCap(50000, 0.5) == 25000);
  Expect("caps +10%", ScaledCap(50000, PayoutCapFactor(110, 100, 100)) == 55000);
  // The calendar's stops (1-15 laps): the longest, 15, at +150 % is 38.
  Expect("15 laps at +150 %", LongerLaps(15, 250) == 38);
  Expect("2 laps at +10 %", LongerLaps(2, 110) == 3);
  r = {};
  r.level_reward_cars = false;
  ExpectText("no reward cars", Sql(r), kNoRewardCarsSql);

  // AI DRIVERS: TO THE END its statements only, no AI limits written; HARDER TO THE END's plus its own, and the
  // limits. Unknown values are ORIGINAL.
  r = {};
  r.ai_drivers = kAiToTheEnd;
  ExpectText("ai to the end", Sql(r), kAiToTheEndSql);
  Expect("ai to the end: no tire cap", AiTireCap(r) == 0.0f);
  Expect("ai to the end: no upgrade limits", AiUpgradeLimits(r).max_torque == 0.0f &&
                                                 AiUpgradeLimits(r).min_mass == 0.0f &&
                                                 AiUpgradeLimits(r).pi_addition == 0);
  r.ai_drivers = kAiHarder;
  ExpectText("ai harder", Sql(r), std::string(kAiToTheEndSql) + kAiHarderSql);
  Expect("harder: tire cap over TIRE GRIP ORIGINAL", AiTireCap(r) == 1.10f + 0.02f);
  Expect("harder: upgrade limits", AiUpgradeLimits(r).min_mass == 0.89f && AiUpgradeLimits(r).max_torque == 1.53f &&
                                       AiUpgradeLimits(r).pi_addition == 200);
  r.tire_grip = true;
  Expect("harder: tire cap over TIRE GRIP MORE", AiTireCap(r) == 1.15f + 0.02f);
  Expect("harder: 1.17 with MORE", AiTireCap(r) > 1.1699f && AiTireCap(r) < 1.1701f);
  Expect("harder: 1.12 without", AiTireCap(Rules{.ai_drivers = kAiHarder}) > 1.1199f &&
                                     AiTireCap(Rules{.ai_drivers = kAiHarder}) < 1.1201f);
  for (int v : {0, 4, -1, 99}) {
    Rules odd_ai;
    odd_ai.ai_drivers = v;
    ExpectText("ai unknown value", Sql(odd_ai), "");
    Expect("ai unknown value: no cap", AiTireCap(odd_ai) == 0.0f && AiUpgradeLimits(odd_ai).max_torque == 0.0f);
  }
  Expect("ai: one statement per line", OneStatementPerLine(std::string(kAiToTheEndSql) + kAiHarderSql));
  // UNBEATABLE: HARDER's statements first, then its own three; HARDER's limits and tire caps, nothing above them.
  Rules unbeatable;
  unbeatable.ai_drivers = kAiUnbeatable;
  ExpectText("ai unbeatable", Sql(unbeatable), std::string(kAiToTheEndSql) + kAiHarderSql + kAiUnbeatableSql);
  Expect("unbeatable: the setting's value", kAiToTheEnd == 1 && kAiHarder == 2 && kAiUnbeatable == 3);
  Expect("unbeatable: one statement per line", OneStatementPerLine(kAiUnbeatableSql));
  for (bool grip : {false, true}) {
    Rules harder;
    harder.ai_drivers = kAiHarder;
    harder.tire_grip = unbeatable.tire_grip = grip;
    const AiUpgrade h = AiUpgradeLimits(harder), u = AiUpgradeLimits(unbeatable);
    Expect("unbeatable: harder's tire cap", AiTireCap(unbeatable) == AiTireCap(harder));
    Expect("unbeatable: harder's upgrade limits",
           u.min_mass == h.min_mass && u.max_torque == h.max_torque && u.pi_addition == h.pi_addition);
  }
  Expect("unbeatable: no torque above the car's own",
         std::string(kAiUnbeatableSql).find("NominalTorqueScale") == std::string::npos);

  // Every row on: all of them, in the page's order, each statement on its own line.
  Rules all;
  all.fuel_tanks = all.tire_wear = all.tire_grip = all.countersteer = true;
  all.prize_money = 200;
  all.event_length = 150;
  all.level_reward_cars = false;
  std::string all_sql = std::string(kFuelTanksSql) + kTireWearSql + kCountersteerSql + kPrizeDoubleSql +
                        kEventLength150Sql + kNoRewardCarsSql;
  Expect("all on: AI cap", AiTireCap(all) == 1.15f);
  all.ai_drivers = kAiHarder;
  all_sql += std::string(kAiToTheEndSql) + kAiHarderSql;
  const std::string sql = Sql(all);
  ExpectText("all on", sql, all_sql);
  Expect("one statement per line", OneStatementPerLine(sql));
  Expect("half: one statement per line", OneStatementPerLine(kPrizeHalfSql));
  Expect("grip reference: one statement per line", OneStatementPerLine(kTireGripReferenceSql));

  // The package: a free id after the built-in 0001-0004, its patch after every other number.
  ExpectText("package", kPackage, "4d530910480f0005");
  ExpectText("patch", kPatch, "900001000_execute.sql");

  if (g_failed) {
    std::printf("%d failed\n", g_failed);
    return 1;
  }
  std::printf("gameplay rules: all passed\n");
  return 0;
}
