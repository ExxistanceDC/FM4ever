// HUD > POWER UNITS. See power_units.h.
//
// FM4's unit table (default.xex 0.0.4.8, all from FM4ever's own analysis):
//   0x82E03130   the CUnitSystemManager pointer: sub_829B35C8 news 0xB44 bytes (vtable 0x8215C88C), runs the
//                constructor sub_829AEE68 and stores the result here, the global's only store (addrrefs: one stw,
//                ten lwz). Made once in static init, so the pointer, once set, stays.
//   records      6 unit systems x 30 measure types; for system s and type t, p = table + (s * 30 + t) * 16 holds
//                +4 the type, +8 the unit, +0xC the unit's string id, +0x10 the decimals. The formatter
//                sub_822D0488 (CNumUnitString, unit -1 = from the table) reads +8 / +0xC at
//                ((system * 0x1E + type) << 4) + table; the constructors sub_829B4098 / sub_829B4260 read the
//                decimals as the word at (system * 0x1E + type + 1) << 4. The system is the UNITS override at
//                [0x82DC3854]+8 (0 ENGLISH, 1 METRIC), or with -1 (DEFAULT) the player's region system.
//   power        type 14. The constructor stores system 0's at +0xE4..+0xF0 (unit 23, hp), system 1's at
//                +0x2C4..+0x2D0 (unit 25, kW). Conversions (sub_82379DC0 over 0x82E02A70, filled by sub_829AE5D0;
//                base unit 100 W): unit 23 x 0.1341022086 ([0x8215C840], mechanical hp, 745.7 W), unit 25
//                x 0.100000007 ([0x8215C838]), so hp = kW x 1.341. System 3's power record is unit 26, metric hp
//                (PS, 735.5 W): x 0.1359621675 ([0x8215C818]), PS = kW x 1.360 (300 kW -> 408 PS). All three
//                seen live (both boot runs): 0: 23 / 0xEEA3, 1: 25 / 0x6963, 3: 26 / 0x358A.
//   labels       the string ids are IDS_Units_Horsepower / IDS_Units_Kilowatts / IDS_Units_Ps in UnitStrings,
//                per language: Horsepower "{0} HP", DE "{0} PS", FR "{0} ch", ...; Ps "{0} ps" in most tables, DE
//                "{0} PS", RU "{0} л. с.", KO "{0}ps". The copied id keeps each language's text as the game has it.
//
// HP copies system 0's power record (unit, id, decimals) into all six systems, KW system 1's, PS system 3's: the
// readout is then exactly what that unit system shows. DEFAULT puts the records read at first sight back; never touched
// while DEFAULT was the only choice. A CNumUnitString resolves its unit at its first format and keeps it
// (sub_822D0488 stores it at +0x18), so a change shows on readouts made after it: the telemetry makes a new one each
// time the value changes (sub_825F9B60), every frame while driving.
#include "game/power_units.h"

#include <cstring>
#include <string>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/logging.h>

REXCVAR_DEFINE_INT32(fm4_power_units, 0, "FM4",
                     "HUD > POWER UNITS: the unit of power readouts under every UNITS choice; 0 = the game's "
                     "own (kW in METRIC, hp in ENGLISH), 1 = hp, 2 = kW, 3 = PS (metric hp). Applies at once")
    .range(0, 3);

namespace fm4::power_units {

namespace {

constexpr uint32_t kManagerPointer = 0x82E03130;
constexpr uint32_t kSystems = 6, kTypes = 30, kPower = 14;
constexpr uint32_t kUnitHp = 23, kUnitKw = 25, kUnitPs = 26;
constexpr uint32_t kType = 0x4, kUnit = 0x8, kString = 0xC, kDecimals = 0x10;

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

void Store32(uint8_t* base, uint32_t address, uint32_t value) {
  value = __builtin_bswap32(value);
  std::memcpy(base + address, &value, 4);
}

uint32_t Record(uint32_t table, uint32_t system) { return table + (system * kTypes + kPower) * 16; }

struct PowerRecord {
  uint32_t unit = 0, string = 0, decimals = 0;
};

// Game thread only (OnGameLoop).
uint32_t g_table = 0;         // the manager the originals were read from
bool g_refused = false;       // the records were not as expected: nothing is ever written
PowerRecord g_original[kSystems];
int g_applied = 0;            // the choice the records hold (0 = the game's)

constexpr const char* kNames[] = {"DEFAULT", "HP", "KW", "PS"};  // by fm4_power_units value

}  // namespace

void OnGameLoop(uint8_t* base) {
  if (g_refused) return;
  const uint32_t table = Load32(base, kManagerPointer);
  if (table < 0x00010000u || table >= 0xA0000000u) return;  // not made yet
  if (table != g_table) {
    // First sight: the six power records as the game made them, checked against the layout above.
    bool ok = true;
    std::string line;
    for (uint32_t s = 0; s < kSystems; ++s) {
      const uint32_t p = Record(table, s);
      g_original[s] = {Load32(base, p + kUnit), Load32(base, p + kString), Load32(base, p + kDecimals)};
      ok &= Load32(base, p + kType) == kPower;
      line += fmt::format("{}{}: unit {} string {:08X} decimals {}", s ? "; " : "", s, g_original[s].unit,
                          g_original[s].string, g_original[s].decimals);
    }
    ok &= g_original[0].unit == kUnitHp && g_original[1].unit == kUnitKw && g_original[3].unit == kUnitPs;
    REXLOG_INFO("[power units] unit table {:08X}, power records {}", table, line);
    if (!ok) {
      g_refused = true;
      REXLOG_ERROR("[power units] the unit table is not as expected: POWER UNITS stays off");
      return;
    }
    g_table = table;
    g_applied = 0;
  }
  const int want = REXCVAR_GET(fm4_power_units);
  const int choice = want >= 0 && want <= 3 ? want : 0;
  if (choice == g_applied) return;
  for (uint32_t s = 0; s < kSystems; ++s) {
    const PowerRecord& from = choice == 1   ? g_original[0]
                              : choice == 2 ? g_original[1]
                              : choice == 3 ? g_original[3]
                                            : g_original[s];
    const uint32_t p = Record(table, s);
    Store32(base, p + kUnit, from.unit);
    Store32(base, p + kString, from.string);
    Store32(base, p + kDecimals, from.decimals);
  }
  constexpr const char* kWhat[] = {"back to the game's", "as ENGLISH's (hp)", "as METRIC's (kW)",
                                   "as unit system 3's (PS)"};
  REXLOG_INFO("[power units] {} -> {}: power records of the 6 unit systems {}", kNames[g_applied], kNames[choice],
              kWhat[choice]);
  g_applied = choice;
}

}  // namespace fm4::power_units
