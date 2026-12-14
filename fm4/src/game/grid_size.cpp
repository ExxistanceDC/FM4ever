// ENHANCEMENTS > GRID SIZE (see grid_size.h). fm4_grid_size 12 (the
// default; 0 and anything under 13 alike) leaves every hook here calling straight through: the Xbox 360's fields
// and look.
//
// Guest pieces (default.xex 0.0.4.8, FM4ever's own analysis):
//   The cap: every field is clamped to CForzaCommandLineParameters' maxcars - 1 AI (+0x51C, 16 by default:
//     sub_82492210, sub_8248DF10), so 16 cars need no change there. The race code holds 16 cars (more overrun
//     its arrays: research 8.1), hence the 16 at most.
//   Quick Race: sub_824D7D08 hands the quick-race builder sub_8248DF10 its AI count in r5 - the command-line
//     object's NumQuickRaceAICars (+0x6B4, 11) in game mode 5, 7 in the early modes (1-4), the Kinect modes'
//     own count. Raised per race in the builder's hook (game\quick_race_laps.cpp), so the command-line object
//     (read at its construction) stays as the game made it and a change applies at the next race.
//   Career: the AI count is Events.NumberOfDrivers, read by the race setup (sub_82492210: format 0x820217F0
//     through sub_8235E110, hooked in game\offline_achievements.cpp) and by the event's opponents list
//     (sub_82479698: format 0x8201EB40 through sub_823AA6C0, from sub_8261C448). Both formatters get the same
//     text with NumberOfDrivers read as
//     `NumberOfDrivers+<field - 12>*(CareerTypeId IN (<the Laps Race types>))`
//     (game\grid_size_rules.h), so both readers see the same field and every other event its own.
//   The look: sub_826DE348(name r3, count r4, splitscreen r5) names the race's render scenario by its car
//     count - <= 1 "1-Car", <= 8 "8-Car", <= 12 "12-Car", else "16-Car", whose files drop the crowd
//     (CrowdLoad 0), car damage and damage textures, the live reflection cube (EnvMapFrequencyScale 0) and use
//     the cheaper car shaders and half-rate bloom. Called by sub_826DEA68 (the race's scenario: the race's
//     cars at +0x68 without the +0x3102 flag) and sub_824D7C30. With the row above 12, fields over 12 cars are
//     named as 12-car ones: the look of the Xbox 360's 12-car races, at about 2-3.6 MB of the fixed GPU heap
//     a car (95 of 118 MB with 16 at Le Mans; research 8.2).
#include "game/grid_size.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <tuple>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

#include "app/dev_tools.h"
#include "game/ai_field_probe.h"
#include "game/guest_call.h"
#include "game/grid_size_rules.h"

REXCVAR_DEFINE_INT32(fm4_grid_size, 12, "FM4",
                     "ENHANCEMENTS > GRID SIZE: 13-16 (MAX) = Quick Race races that many cars and every "
                     "career Laps Race that many minus 12 more than its own, drawn with the game's "
                     "12-car look (crowds, damage, live reflections). 12 = every event's own field, as on "
                     "the Xbox 360. Read when a race is set up")
    .range(0, 16);
FM4_DEV_CVAR_BOOL(fm4_debug_grid_size_opening_race, false, "FM4",
                  "Test aid: GRID SIZE also raises the opening race's field (event 500), so a "
                  "-ToRace run on a fresh profile races the career's path with it");

REX_EXTERN(__imp__sub_823AA6C0);  // sprintf into a 0x80-byte buffer (out, format, ...)
REX_EXTERN(__imp__sub_826DE348);  // the render scenario's name (name, count, splitscreen)

namespace fm4::grid_size {
namespace {

constexpr uint32_t kFrontEnd = 0x82DC3828, kGameMode = 0x10;

int Cars() { return FieldCars(REXCVAR_GET(fm4_grid_size)); }

// The last Quick Race was built with a field over 12 chosen in the RACE SETTINGS dialog.
std::atomic<bool> g_chosen_over_12{false};

// That field is being drawn: still in Quick Race (a career race keeps the setting's look).
bool ChosenNormalLook(uint8_t* base) {
  if (!g_chosen_over_12) return false;
  const uint32_t front = guest::Load32(base, kFrontEnd);
  return front && guest::Load32(base, front + kGameMode) == kModeQuickRace;
}

// Guest copies of the rewritten queries, kept for the session: one per (game text, extra AI, test switch).
std::mutex g_mutex;
std::map<std::tuple<uint32_t, int, bool>, uint32_t> g_queries;
bool g_checked = false, g_texts_ok = false;  // under g_mutex

// The guest copy of query `format` rewritten for `extra` more AI; 0 when the game's text is not the expected one.
uint32_t Rewritten(uint8_t* base, uint32_t format, int extra) {
  const bool opening = REXCVAR_GET(fm4_debug_grid_size_opening_race);
  std::lock_guard lock(g_mutex);
  if (!g_checked) {
    g_checked = true;
    auto text = [base](uint32_t address) {
      const char* chars = reinterpret_cast<const char*>(base + address);
      return std::string(chars, strnlen(chars, 512));
    };
    g_texts_ok = text(kSetupQuery) == kSetupText && text(kDriversQuery) == kDriversText;
    if (!g_texts_ok) REXLOG_WARN("[grid size] the career's field queries are not as expected; left unchanged");
  }
  if (!g_texts_ok) return 0;
  const auto key = std::make_tuple(format, extra, opening);
  if (const auto it = g_queries.find(key); it != g_queries.end()) return it->second;
  std::string types(kLapsRaceTypes);
  if (opening) types += "," + std::string(kOpeningRaceType);
  const std::string query = RewrittenQuery(format == kSetupQuery ? kSetupText : kDriversText, extra, types);
  const uint32_t block = rex::system::kernel_state()->memory()->SystemHeapAlloc(uint32_t(query.size() + 1));
  if (block) std::memcpy(base + block, query.c_str(), query.size() + 1);
  g_queries[key] = block;
  return block;
}

// A formatter into `size` bytes is called (r4 the format, r5 the event id): the career's field queries get
// the rewritten text when GRID SIZE is on and it fits.
void OnFormat(PPCContext& ctx, uint8_t* base, uint32_t query, size_t size) {
  if (ctx.r4.u32 != query) return;
  const int cars = Cars();
  if (cars == 0) return;
  const uint32_t block = Rewritten(base, query, cars - 12);
  if (!block) return;
  const char* text = reinterpret_cast<const char*>(base + block);
  if (!Fits(std::string_view(text, strnlen(text, 512)), ctx.r5.u32, size)) {
    REXLOG_WARN("[grid size] event {}: the field query does not fit the game's buffer; left unchanged",
                ctx.r5.u32);
    return;
  }
  ctx.r4.u64 = block;
  if (query == kSetupQuery) {
    REXLOG_INFO("[grid size] career event {}: its field read with {} more cars if it is a Laps Race", ctx.r5.u32,
                cars - 12);
  }
}

}  // namespace

int SettingCars() {
  const int cars = Cars();
  return cars == 0 ? 12 : cars;
}

void OnQuickRaceBuild(PPCContext& ctx, uint8_t* base, int chosen) {
  const int cars = Cars();
  const uint32_t front = guest::Load32(base, kFrontEnd);
  const uint32_t mode = front ? guest::Load32(base, front + kGameMode) : 0;
  // The normal look for a field over 12 chosen in the dialog (with the setting over 12 it is on anyway).
  g_chosen_over_12 = mode == kModeQuickRace && chosen > 12;
  if (cars == 0 && chosen < kFewestChosenCars) return;
  if (!front) return;
  const uint32_t ai = ctx.r5.u32 & 0xFF;
  const uint32_t field = QuickRaceAiChosen(mode, ai, cars, chosen);
  if (field == ai) return;
  ctx.r5.u64 = field;
  REXLOG_INFO("[grid size] Quick Race on track {}: {} AI cars (the game's {}; {})", ctx.r3.u32, field, ai,
              chosen >= kFewestChosenCars ? "the race settings' NUMBER OF OPPONENTS" : "GRID SIZE");
}

// The race setup's query (sub_82492210 formats `kSetupQuery` through sub_8235E110, whose hook is
// game\offline_achievements.cpp's).
void OnSetupQueryFormat(PPCContext& ctx, uint8_t* base) { OnFormat(ctx, base, kSetupQuery, kSetupBuffer); }

}  // namespace fm4::grid_size

// The opponents list's query (sub_82479698 formats `kDriversQuery` here).
REX_HOOK_RAW(sub_823AA6C0) {
  fm4::grid_size::OnFormat(ctx, base, fm4::grid_size::kDriversQuery, fm4::grid_size::kDriversBuffer);
  __imp__sub_823AA6C0(ctx, base);
}

// sub_826DE348(name r3, count r4, splitscreen r5): the render scenario by car count (top of the file). With
// GRID SIZE on, a Quick Race whose field was set over 12 in the race settings, or the development
// probe's fm4_debug_ai_field_normal_look, fields over 12 cars keep the 12-car look.
REX_HOOK_RAW(sub_826DE348) {
  const uint32_t count = ctx.r4.u32;
  const bool normal_look = fm4::grid_size::Cars() > 0 || fm4::grid_size::ChosenNormalLook(base) ||
                           fm4::ai_field_probe::NormalLook();
  const uint32_t drawn = fm4::grid_size::ScenarioCount(count, (ctx.r5.u32 & 0xFF) != 0, normal_look);
  if (drawn != count) {
    ctx.r4.u64 = drawn;
    REXLOG_INFO("[grid size] {} cars: the 12-car render scenario (the normal look)", count);
  }
  __imp__sub_826DE348(ctx, base);
}

