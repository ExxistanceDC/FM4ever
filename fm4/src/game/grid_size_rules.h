// ENHANCEMENTS > GRID SIZE: the rules of game\grid_size.cpp that need no game, shared with its
// unit test (game\grid_size_test.cpp). See grid_size.h.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fm4::grid_size {

// The field fm4_grid_size asks for, in cars: 0 = the Xbox 360's fields (its default 12, and anything under 13);
// 13-16 that many; more is 16 (the game's race code holds 16 cars).
constexpr int FieldCars(int setting) { return setting < 13 ? 0 : setting > 16 ? 16 : setting; }

// Quick Race: the game mode ([0x82DC3828] + 0x10) whose AI count comes from NumQuickRaceAICars (the
// command-line object + 0x6B4, 11) - the other modes that reach the quick-race builder get 7 (sub_824D7D08).
constexpr uint32_t kModeQuickRace = 5;

// The AI count the quick-race builder gets (sub_8248DF10's r5) in game mode `mode`, with a field of `cars`:
// Quick Race's raised to the field (never lowered), every other mode's as the game has it.
constexpr uint32_t QuickRaceAi(uint32_t mode, uint32_t ai, int cars) {
  if (cars == 0 || mode != kModeQuickRace) return ai;
  const uint32_t want = uint32_t(cars - 1);
  return ai < want ? want : ai;
}

// The AI count with Quick Race's own GRID choice (the RACE SETTINGS dialog): `chosen` 12-16 cars sets
// that field exactly (12 the game's own 11 AI, also under a bigger setting; more than 16 is 16), 0 (no choice) leaves
// it to the setting's field `cars` as QuickRaceAi. Other modes as the game has them.
constexpr uint32_t QuickRaceAiChosen(uint32_t mode, uint32_t ai, int cars, int chosen) {
  if (mode != kModeQuickRace) return ai;
  if (chosen < 12) return QuickRaceAi(mode, ai, cars);
  return uint32_t((chosen > 16 ? 16 : chosen) - 1);
}

// The car count the render scenario is chosen by (sub_826DE348: <= 8 "8-Car", <= 12 "12-Car", more "16-Car",
// which drops the crowds, car damage and the live reflection cube). With `normal_look` a field over 12 cars
// is drawn as the 12-car one; split screen keeps its own scenarios.
constexpr uint32_t ScenarioCount(uint32_t count, bool splitscreen, bool normal_look) {
  return normal_look && !splitscreen && count > 12 ? 12 : count;
}

// The career's two readers of Events.NumberOfDrivers (the AI count; the player is one more car), format
// strings of the game's own: the race setup (sub_82492210, through sub_8235E110: a 0x100-byte buffer; its
// columns are read by name) and the event's opponents (sub_82479698 through sub_823AA6C0: 0x80 bytes; its
// one column read by index).
constexpr uint32_t kSetupQuery = 0x820217F0;
constexpr uint32_t kDriversQuery = 0x8201EB40;
constexpr std::string_view kSetupText =
    "SELECT TargetClass,PittingProfileId,NumberOfDrivers,CareerTypeId FROM Events WHERE Id=%u";
constexpr std::string_view kDriversText = "SELECT NumberOfDrivers FROM Events WHERE Id=%u";
constexpr size_t kSetupBuffer = 0x100, kDriversBuffer = 0x80;

// The career's Laps Race events: CareerEventTypes.RaceModeId 1 "Laps Race" (types 1-4, 19, 34-38: 174
// events of 8 cars on the disc), 110 "10-Car Laps Race" (5, 39: 20 events) and 112 "12-Car Laps Race"
// (31-33: 30 events; GameTunableSettings\CareerRaceModes.xml). the rule: each gets as many cars more as
// Quick Race does over its 12. Every other event keeps its own field: the modes whose own rules shape
// the field - multi-class (9, 13: two buckets of at most 6, so a bigger field could never be filled),
// 1-on-1 (8: a bucket of 2), track day (7: a field window); the 12-race Championship (10: its series
// standings were not checked with more cars); the opening race (113) and Kinect (114); the no-AI modes.
constexpr std::string_view kLapsRaceTypes = "1,2,3,4,5,19,31,32,33,34,35,36,37,38,39";
// The opening race's type (event 500 alone, 8 cars), added by a test switch only.
constexpr std::string_view kOpeningRaceType = "40";

// A Laps Race event's AI count with a field of `cars` (0 = the Xbox 360's): its own `ai` plus cars - 12, so an
// 8-car event runs 8 + (cars - 12), a 12-car one `cars`.
constexpr int LapsRaceAi(int ai, int cars) { return cars == 0 ? ai : ai + (cars - 12); }

// The column read in place of NumberOfDrivers: `extra` more AI for the events of `types`, else the event's own
// (kept short: the opponents list's query has a 0x80-byte buffer).
inline std::string DriversColumn(int extra, std::string_view types) {
  return "NumberOfDrivers+" + std::to_string(extra) + "*(CareerTypeId IN(" + std::string(types) + "))";
}

// The query `original` (kSetupText or kDriversText) with its NumberOfDrivers read through DriversColumn,
// under its own name where the columns are read by name; empty for another text.
inline std::string RewrittenQuery(std::string_view original, int extra, std::string_view types) {
  constexpr std::string_view kColumn = "NumberOfDrivers";
  if (original != kSetupText && original != kDriversText) return {};
  std::string query(original);
  const size_t at = query.find(kColumn);
  std::string column = DriversColumn(extra, types);
  if (original == kSetupText) column += " AS NumberOfDrivers";
  query.replace(at, kColumn.size(), column);
  return query;
}

// The pause menu's standings (game\grid_size.cpp): a list showing `window` rows (12) of `rows` drivers. Above
// `window` it scrolls; these give its first visible row (`top`).
//
// The top when the pause menu opens: the leader first, or the player's row (from 0; -1 = not found) at the
// bottom of the view when it is below the first `window` rows.
constexpr int StandingsOpenTop(int rows, int window, int player) {
  if (window <= 0 || rows <= window || player < window) return 0;
  const int top = player - (window - 1), last = rows - window;
  return top < last ? top : last;
}

// The top after `steps` rows down (negative: up), kept within the list.
constexpr int StandingsScroll(int top, int steps, int rows, int window) {
  const int last = rows > window ? rows - window : 0;
  const int moved = top + steps;
  return moved < 0 ? 0 : moved > last ? last : moved;
}

// The list's focus for a top, which places the game's own scroll marker (its pointer sits at focus / (rows - 1)
// down its track): the top's share of the scroll range, so the marker runs from the track's top to its bottom
// as the list scrolls from the leader to the last driver. Always one of the visible rows.
constexpr int StandingsMarkerFocus(int top, int rows, int window) {
  if (rows <= window || window <= 0) return 0;
  const int range = rows - window;
  return (top * (rows - 1) + range / 2) / range;
}

// The right stick (or keyboard I / K, the menus' right stick) as scroll steps: a step as the stick is pushed past
// half way, then, while held, one every kRepeatMs after kDelayMs; the stick's Y is up-positive (XInput), a push
// up scrolls up (towards the leader).
struct StickRepeat {
  static constexpr int kThreshold = 16384, kDelayMs = 350, kRepeatMs = 110;
  int held = 0;           // -1 up, 1 down, 0 none
  long long next_ms = 0;  // the next repeat
  int Update(int stick_y, long long now_ms) {
    const int dir = stick_y > kThreshold ? -1 : stick_y < -kThreshold ? 1 : 0;
    if (dir != held) {
      held = dir;
      next_ms = now_ms + kDelayMs;
      return dir;
    }
    if (dir != 0 && now_ms >= next_ms) {
      next_ms = now_ms + kRepeatMs;
      return dir;
    }
    return 0;
  }
};

// Whether `format` (one %u) formatted with `id` fits a buffer of `size` bytes with its terminating zero.
inline bool Fits(std::string_view format, uint32_t id, size_t size) {
  return format.size() - 2 + std::to_string(id).size() + 1 <= size;
}

}  // namespace fm4::grid_size
