// My Profile > OPTIONS > GAMEPLAY: rule changes to the game, FM4ever's own options built on ideas from
// Project Forza Plus 4. Nothing of that mod is read or shipped: each rule is
// a statement over a whole table (so FM4ever's ports follow it like the disc's cars), with the mod's levels as
// numbers only.
//
// Every row's first value is FM4 as it is. A row's other value adds its statements to one built-in content package
// (fm4_app.cpp InstallBuiltinContent: kPackage, its media\db\patch\kPatch), written at every start from the
// fm4_rule_* settings and removed when every row is at its first value - so then the game's data is byte for byte
// what it is without this page. The game builds its database in memory at every start (the disc's gamedb.slt and
// every package's patches in ascending number), so a multiplying statement runs once on fresh rows, and a row put
// back takes effect at the next start with FM4's own values. kPatch is above every other package's number (the
// built-in ones are 900000000-900000100), so the rules apply last.
//
// TIRE GRIP MORE is not in the package either: its extra grip goes to a race car's tyres as the car is set
// up, so PI, class and the stat bars stay Turn 10's (MoreGrip below). It also raises the AI's tire grip cap
// (GameTunableSettings.ini AIAutoUpgrades\MaxFront / MaxRearTireFrictionScale), which is not in the database:
// AiTireCap below, written into the game's settings object after the ini is read (game\loop_rate.cpp,
// gameplay_rules.cpp).





//
// WORLD TOUR LENGTH is not in the package either: World Tour's laps live in its calendar, not the database, and two
// mid-asm hooks scale them as the game reads them, live (LongerLaps below, gameplay_rules.cpp).
//
// The rules of this file need no game; reads the statements' literals from
// here and checks them on the database the game builds; game\gameplay_rules_test.cpp is the unit test.
#pragma once

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>

struct PPCContext;

namespace fm4::gameplay_rules {

// The package (its folder name, offer and patch file). Offer 4005 / patch 900001000 are used by no other package.
constexpr char kPackage[] = "4d530910480f0005";
constexpr int kOffer = 4005;
constexpr char kPatch[] = "900001000_execute.sql";
constexpr char kDisplayName[] = "FM4ever: gameplay rules";

// The rows' values, as the fm4_rule_* settings hold them. Rules{} is every row at its first value (ORIGINAL).
struct Rules {
  bool fuel_tanks = false;         // fm4_rule_fuel_tanks: FUEL TANKS REALISTIC
  bool tire_wear = false;          // fm4_rule_tire_wear: TIRE WEAR REALISTIC
  bool tire_grip = false;          // fm4_rule_tire_grip: TIRE GRIP MORE
  bool countersteer = false;       // fm4_rule_countersteer: COUNTERSTEER QUICK
  int prize_money = 100;           // fm4_rule_prize_money, percent: 50 HALF, 200 DOUBLE, anything else ORIGINAL
  int event_length = 100;          // fm4_rule_event_length, percent: 110 / 125 / 150 / 175 / 200 / 250, else ORIGINAL
  bool level_reward_cars = true;   // fm4_rule_level_reward_cars: OFF = no car gifted at a level-up



};





// One statement per line, as the game's SQLite runs an execute patch (fm4_app.cpp kPortedTrackRacesOffSql).

// FUEL TANKS: the disc's tank sizes are litres that the game reads as US gallons (Data_Engine.GasTankSize: 25-999 on
// the 502 disc engines, 60 for a typical car; every port's are litre-style too). Litres to gallons, every engine.
// The mod's numbers: GasTankSize x 0.2642 on all 502 engines.
constexpr char kFuelTanksSql[] = "UPDATE Data_Engine SET GasTankSize = GasTankSize * 0.264172;\r\n";

// TIRE WEAR: List_TireCompound.FrictionWear of the road and race compounds 1-8 (the disc's 1.8e-5 - 2e-5) at the
// mod's rates, about 8 times; the drag tire (9, 2.5e-4) as it is.
constexpr char kTireWearSql[] =
    "UPDATE List_TireCompound SET FrictionWear = CASE TireCompoundID WHEN 6 THEN 0.000155 WHEN 7 THEN 0.00016 WHEN 8 "
    "THEN 0.00017 ELSE 0.00015 END WHERE TireCompoundID BETWEEN 1 AND 8;\r\n";

// TIRE GRIP: the friction scales of compounds 1-8 (lateral, braking, the two acceleration ones and TireFricScale0 /
// 1) +10 %, as the mod (e.g. 1.35 -> 1.485 on compound 1); the drag tire's two acceleration scales 1.2 -> 2.0.
// (route A) this is no statement of the package: 0.7.3 ran it on the database, and the game rates a car
// (PI, class, the five stat bars) from the same List_TireCompound rows its physics loads, so an owned car's garage PI
// rose ~50-90 while the dealer's stored one did not. Now the database keeps Turn 10's rows and only a race car's tyres
// get the extra grip, when the car is set up (MoreGrip below, gameplay_rules.cpp).
// This statement stays as the reference MoreGrip reproduces exactly (compares
// them on the merged database).
constexpr char kTireGripReferenceSql[] =
    "UPDATE List_TireCompound SET TorqueFreeLatFrictionScale = ROUND(TorqueFreeLatFrictionScale * 1.1, 6), "
    "TorqueFreeLongFrictionScaleBrake = ROUND(TorqueFreeLongFrictionScaleBrake * 1.1, 6), "
    "TorqueFreeLongFrictionScaleAccel0 = ROUND(TorqueFreeLongFrictionScaleAccel0 * 1.1, 6), "
    "TorqueFreeLongFrictionScaleAccel1 = ROUND(TorqueFreeLongFrictionScaleAccel1 * 1.1, 6), "
    "TireFricScale0 = ROUND(TireFricScale0 * 1.1, 6), TireFricScale1 = ROUND(TireFricScale1 * 1.1, 6) "
    "WHERE TireCompoundID BETWEEN 1 AND 8;\r\n"
    "UPDATE List_TireCompound SET TorqueFreeLongFrictionScaleAccel0 = 2.0, TorqueFreeLongFrictionScaleAccel1 = 2.0 "
    "WHERE TireCompoundID = 9;\r\n";

// COUNTERSTEER: Data_Car's steering rates in degrees a second - turning in (SteerMaxAngVelTurning), centring
// (SteerMaxAngVelStraighten) and countersteering (SteerAngVelCountersteer) - are 105 / 105 / 105 on every disc car
// and every port; the mod's 100 / 105 / 140. A car with rates of its own is left alone.
constexpr char kCountersteerSql[] =
    "UPDATE Data_Car SET SteerMaxAngVelTurning = 100, SteerAngVelCountersteer = 140 WHERE SteerMaxAngVelTurning = 105 "
    "AND SteerMaxAngVelStraighten = 105 AND SteerAngVelCountersteer = 105;\r\n";

// PRIZE MONEY: a race pays CreditsPerMile x the track's length x Tracks.WinningsScalar;
// every track's scalar, the ported tracks' too, halved or doubled.
constexpr char kPrizeHalfSql[] = "UPDATE Tracks SET WinningsScalar = WinningsScalar * 0.5;\r\n";
constexpr char kPrizeDoubleSql[] = "UPDATE Tracks SET WinningsScalar = WinningsScalar * 2;\r\n";

// EVENT LENGTH: the Event List's races (Races.NumLaps, the ported tracks' added races too) 10 %, 25 %, 50 %, 75 %, 100 %
// or 150 % longer (then):
// 1 lap stays 1, n >= 2 laps become ceil(n x factor) - (n x percent + 99) / 100 in integers - at most 75. +50 % is the
// mod's Hard mode rule, ceil(1.5 n) = (3n + 1) / 2 (2 -> 3, 3 -> 5, 4 -> 6). The longest race, 16 laps, becomes 40 at
// +150 %; 75 is the top of the game's own Split Screen LAPS spinner (sub_8265D928(1, 0x4B, 1)) and of FM4ever's
// Quick Race LAPS (game\quick_race_laps_choices.h), so the cap never binds with these values. World Tour is not
// changed: each of its 151 calendar stops sets its own laps (Calendar.cal, all 1-15), and the game reads
// Races.NumLaps there only for a stop without one (-1; sub_82484F08). Such a stop
// (none in the calendar) would follow this row, not WORLD TOUR LENGTH, which leaves -1 alone: one row per race.
// Point-to-point and drag races stay one run (the race builder forces 1 lap).
constexpr char kEventLength110Sql[] =
    "UPDATE Races SET NumLaps = MIN((NumLaps * 110 + 99) / 100, 75) WHERE NumLaps > 1;\r\n";
constexpr char kEventLength125Sql[] =
    "UPDATE Races SET NumLaps = MIN((NumLaps * 125 + 99) / 100, 75) WHERE NumLaps > 1;\r\n";
constexpr char kEventLength150Sql[] =
    "UPDATE Races SET NumLaps = MIN((NumLaps * 150 + 99) / 100, 75) WHERE NumLaps > 1;\r\n";
constexpr char kEventLength175Sql[] =
    "UPDATE Races SET NumLaps = MIN((NumLaps * 175 + 99) / 100, 75) WHERE NumLaps > 1;\r\n";
constexpr char kEventLength200Sql[] =
    "UPDATE Races SET NumLaps = MIN((NumLaps * 200 + 99) / 100, 75) WHERE NumLaps > 1;\r\n";
constexpr char kEventLength250Sql[] =
    "UPDATE Races SET NumLaps = MIN((NumLaps * 250 + 99) / 100, 75) WHERE NumLaps > 1;\r\n";

// LEVEL REWARD CARS OFF: no car offered at a driver level-up - the reward list emptied (the disc's 203 rows and the
// packs' own) and every level's gift count 0. Cars already gifted stay in the garage.
constexpr char kNoRewardCarsSql[] =
    "DELETE FROM Rewards_DriverLevelv3;\r\n"
    "UPDATE PlayerLevelDef SET MaxGiftCars = 0;\r\n";














































// WORLD TOUR LENGTH (fm4_rule_world_tour_length, the same percents as EVENT LENGTH): World
// Tour's laps are not in the database but in each calendar stop (Calendar.cal, stop +0xC,
// a signed byte: 1-15 on all 151 used stops). Nothing is stored or patched: two mid-asm
// hooks (fm4\config\hooks.toml) scale the byte where the game reads it, so the calendar,
// the save and the database stay as they are and ORIGINAL changes nothing. The readers:
//   sub_82484F08 (stop -> race parameters, called by the World Tour pre-race screen sub_825D9E40 and the race builder
//   sub_82492210): `lbz r11, 0xc(r29)`, `extsb r11, r11` at 0x82485154, `cmpwi cr6, r11, -1`, `stw r11, 4(r31)`
//   (the race's laps; -1 keeps Races.NumLaps). The race builder takes it only for a World Tour race (flag r30,
//   0x824923A8); an Event List race goes through sub_82485228 (`SELECT TrackId,NumLaps,TimeOfDayIndex FROM Races
//   WHERE Id=%u`), which no hook touches.
//   sub_8263A920 (the World Tour map's stop panel): `lbz r11, 0xc(r30)` at 0x8263AC84, `extsb r4, r11` at
//   0x8263AC98, then sub_829B4B00 prints r4 (the panel's laps, text element +0x220).
// Each read starts from the stop's own byte, so the pre-race screen and the race builder reading the same stop give the
// same number, never one scaled twice. The hooks read the setting at every read: a change applies at once.
// The lap rule both rows share: n >= 2 laps -> ceil(n x percent / 100), at most kMaxLaps; 1 lap, 0 and -1 unchanged.
constexpr int kMaxLaps = 75;
constexpr bool IsLengthPercent(int percent) {
  return percent == 110 || percent == 125 || percent == 150 || percent == 175 || percent == 200 || percent == 250;
}
constexpr int LongerLaps(int laps, int percent) {
  if (laps < 2 || !IsLengthPercent(percent)) return laps;
  const int longer = (laps * percent + 99) / 100;
  return longer < kMaxLaps ? longer : kMaxLaps;
}

// The package's statements for `rules`; empty when every row is at its first value (no package).
inline std::string Sql(const Rules& rules) {
  std::string sql;
  if (rules.fuel_tanks) sql += kFuelTanksSql;
  if (rules.tire_wear) sql += kTireWearSql;
  // TIRE GRIP: no statement; the race car's tyres get it (MoreGrip).
  if (rules.countersteer) sql += kCountersteerSql;
  if (rules.prize_money == 50) sql += kPrizeHalfSql;
  if (rules.prize_money == 200) sql += kPrizeDoubleSql;
  if (rules.event_length == 110) sql += kEventLength110Sql;
  if (rules.event_length == 125) sql += kEventLength125Sql;
  if (rules.event_length == 150) sql += kEventLength150Sql;
  if (rules.event_length == 175) sql += kEventLength175Sql;
  if (rules.event_length == 200) sql += kEventLength200Sql;
  if (rules.event_length == 250) sql += kEventLength250Sql;
  if (!rules.level_reward_cars) sql += kNoRewardCarsSql;




  return sql;
}

// TIRE GRIP MORE on a race car's tyres. How the game loads a car's physics (default.xex 0.0.4.8, FM4ever's
// own analysis):
//   - sub_828B1560 fills a car physics struct from the database for a part configuration. Its tyres: sub_828AE7E8 reads
//     the tyre upgrade's TireCompoundID (`bctrl`, `mr r23, r3` at 0x828AE850), runs `SELECT * FROM List_TireCompound
//     WHERE TireCompoundID=` (the image's only reader of that table) and sub_828AD838 stores the row into the front
//     tyre at struct +0x13F0 and the rear at +0x1FF4: TorqueFreeLatFrictionScale +0x18, ...LongFrictionScaleBrake +0x1C,
//     ...Accel0 +0x20, ...Accel1 +0x24, TireFricScale0 +0xB78, TireFricScale1 +0xB7C (stfs: floats).
//   - The race car: CCar's set-up sub_823CB8E8 calls it for car+0x40 (`bl` at 0x823CBB04, so the return address
//     0x823CBB08). Every other caller builds a struct only to rate it: the garage's figures sub_82412B38, the event
//     optimiser sub_82470340 / sub_82472328, the upgrade screens' sub_824D7608 / sub_82509048 / sub_826363C8, all
//     followed by sub_828B37A8 (PI, class, the five ratings), and the UI's sub_8246CA18.
//   - The race car's struct is rated too, on copies: the AI's upgrade search sub_823C4BE8 (from sub_823CB7B0, the end of
//     the set-up) and the race's PI check sub_823C4FB0 ("Mismatched PI": the car's computed PI against its expected
//     one, the garage's or Data_Car's; a mismatch flags the car, car+0x3943) both call the lap simulation sub_828B2D68
//     on a copy of car+0x40.
// So the extra grip goes into the race car's struct right after it is loaded (physics reads it from there), and the
// lap simulation gets Turn 10's values back for the length of a call whenever it rates a struct holding them; the
// rating structs read Turn 10's rows from the database anyway. ORIGINAL: nothing is changed or swapped.
struct TireGrip {
  float lat = 0, brake = 0, accel0 = 0, accel1 = 0, fric0 = 0, fric1 = 0;
  bool operator==(const TireGrip&) const = default;
};
constexpr int kDragTireCompound = 9;
// x 1.1 rounded to 6 decimals, as the reference statement's ROUND(x * 1.1, 6) and its float store.
inline float GripTimes11(float v) {
  const double x = double(v) * 1.1;
  return float(std::floor(x * 1e6 + 0.5) / 1e6);
}
// A tyre's six scales of compound `compound` as loaded -> as TIRE GRIP MORE drives on them.
inline TireGrip MoreGrip(int compound, TireGrip t) {
  if (compound >= 1 && compound <= 8) {
    t.lat = GripTimes11(t.lat);
    t.brake = GripTimes11(t.brake);
    t.accel0 = GripTimes11(t.accel0);
    t.accel1 = GripTimes11(t.accel1);
    t.fric0 = GripTimes11(t.fric0);
    t.fric1 = GripTimes11(t.fric1);
  } else if (compound == kDragTireCompound) {
    t.accel0 = t.accel1 = 2.0f;
  }
  return t;
}

// The loader reads the compound id as text (the tyre upgrade row's column, a std::string; gameplay_rules.cpp
// FM4TireCompound): its value, 0 unless it is 1-9 decimal digits.
constexpr int CompoundId(const char* text, unsigned length) {
  if (length == 0 || length > 9) return 0;
  int id = 0;
  for (unsigned i = 0; i < length; ++i) {
    if (text[i] < '0' || text[i] > '9') return 0;
    id = id * 10 + (text[i] - '0');
  }
  return id;
}

// TIRE GRIP MORE's AI cap. The game's settings object (GameTunableSettings.ini, read once at start-up by
// sub_826D6F58: the object at [0x82DC386C], its tunables registered by sub_823EE230) keeps
// AIAutoUpgrades\MaxFrontTireFrictionScale at +0x650 and MaxRearTireFrictionScale at +0x654 (`addi r5, r31, 0x650`
// / `0x654` before each name's registration at 0x823F231C / 0x823F2360). The AI's auto-upgrade (sub_823C4BE8, from
// sub_823CB7B0) reads both live through the getter sub_82365B38 whenever it upgrades an opponent's car, so a value
// written there after the ini is read is the one it uses. The shipped ini: 1.1 / 1.1; the mod's: 1.15 / 1.15.
constexpr uint32_t kGameSettings = 0x82DC386C;
constexpr uint32_t kAiMaxFrontTireFriction = 0x650;
constexpr uint32_t kAiMaxRearTireFriction = 0x654;
constexpr float kAiTireCapMore = 1.15f;








// The AI cap the rules want, 0 for the game's own.
constexpr float AiTireCap(const Rules& rules) {





  return rules.tire_grip ? kAiTireCapMore : 0.0f;
}

























// The per-race payout caps. A
// race's base B = round(laps x track length x CreditsPerMile x WinningsScalar) is both its credits base and its XP,
// and the payout sub_8249F158 takes min(B, RaceWinnings\MaxBaseCreditsPerRace) and min(B, MaxExperiencePerRace),
// integers in the same settings object as the AI cap (`lwz r11, 0x388(r3)` at 0x8249F3F4 and `lwz r11, 0x38c(r3)` at
// 0x8249F394, r3 from the getter sub_82365B38 = [0x82DC386C]), read at every payout; the shipped ini: 50,000 / 50,000.
// B grows with the laps and with PRIZE MONEY's scalar, so the caps are scaled by the same factor F = the length
// factor x PRIZE MONEY's: a race under the cap with every row ORIGINAL (all 1,299 races and 151 stops are: at most
// 36,000) stays under it, and min(F B, F cap) = F min(B, cap) keeps every race's place against the cap as it was -
// HALF too (0.5: 25,000, which no race reaches at HALF, as 50,000 none at ORIGINAL). The cap is one value for every
// race, so the length factor is the larger of EVENT LENGTH's and WORLD TOUR LENGTH's: a race of the other mode gets a
// higher cap than its own factor asks, which changes nothing in the career (none of its races is near even its own
// scaled cap) [checked]. Every row ORIGINAL: F = 1, the game's own caps.
constexpr uint32_t kMaxBaseCreditsPerRace = 0x388;
constexpr uint32_t kMaxExperiencePerRace = 0x38C;
constexpr double LengthFactor(int percent) { return IsLengthPercent(percent) ? percent / 100.0 : 1.0; }
constexpr double PrizeFactor(int percent) { return percent == 50 ? 0.5 : percent == 200 ? 2.0 : 1.0; }
constexpr double PayoutCapFactor(int event_length, int world_tour_length, int prize_money) {
  const double el = LengthFactor(event_length), wt = LengthFactor(world_tour_length);
  return (el > wt ? el : wt) * PrizeFactor(prize_money);
}
// A cap of the game's `original` scaled by `factor`, to the nearest whole credit.
constexpr int32_t ScaledCap(int32_t original, double factor) {
  return factor == 1.0 ? original : int32_t(original * factor + 0.5);
}

// The game side (gameplay_rules.cpp; not in the unit test).
// The fm4_rule_* settings as they are now.
Rules FromSettings();
// The package's statements this start: Sql(rules), plus 0.7.3's TIRE GRIP statement with the development build's
// fm4_debug_tire_grip_in_database (a before / after comparison; never in the end-user build).
std::string PackageSql(const Rules& rules);
// The rules this start runs with, set as the package is written (fm4_app.cpp InstallBuiltinContent): a row changed
// on the page later applies from the next start, as the package does.
void SetActive(const Rules& rules);
// Every game loop iteration (game\loop_rate.cpp FM4LoopDt): once the settings object exists and holds another value,
// the AI's upgrade limits of this start's rules are written into it (nothing when the rules leave them as the game's
// own), and the payout caps scaled by PayoutCapFactor - EVENT LENGTH and PRIZE MONEY as this start has them, WORLD TOUR LENGTH as it is now (it applies
// at once, so its cap does too); back to the game's own when the factor is 1 again (nothing written if it always was).
void OnGameLoop(uint8_t* base);
// WORLD TOUR LENGTH's laps for a calendar stop's laps byte, with the setting as it is now (the hooks FM4WorldTourLaps /
// FM4WorldTourPanelLaps in gameplay_rules.cpp).
int WorldTourLaps(int laps);
// TIRE GRIP MORE (MoreGrip above): around every car physics load (the hook on sub_828B1560 in optimize_log.cpp; r3 the
// struct, r5 the configuration, its +0 the car id, `from` the return address; ctx the context after the load). After
// a race car's load, with TIRE GRIP MORE this start, its tyres get the extra grip.
// The signed-in profile's folder (fm4_app.cpp, before the game reads the profile): where FM4ever-ratings.txt marks the
// one-off re-rate of every owned car done (the hook on sub_824236F0 in gameplay_rules.cpp).
void SetProfileFolder(const std::filesystem::path& folder);
void BeforeCarPhysicsLoad();
void AfterCarPhysicsLoad(PPCContext& ctx, uint8_t* base, uint32_t physics, uint32_t config, uint32_t from);

}  // namespace fm4::gameplay_rules
