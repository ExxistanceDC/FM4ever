// fm4_debug_optimize_log: the career event car check and the "optimize for this event" parts search
// in the log. Diagnostics only: every hook calls the game's own function
// and changes nothing; with the switch off (the default) the hooks only pass through.
//
// What the game does (default.xex 0.0.4.8, FM4ever's own analysis; the doc has the evidence):
//   sub_824F3958  CCalendarCarCheck "competitive?": the current car's PI (car+0x290, getter
//                 sub_823E5F88) >= the event TargetClass's MaxPerformanceIndex (this+0x1B4, set in
//                 sub_824FBA88) - Calendar\CompetitivePIRange (GameSettings+0x3CC, 0.05). No ->
//                 IDS_Not_Competitive ("To ensure your {0} is competitive ... upgrade it?").
//   sub_82472C08  the search worker (async): sub_82470340 first (parts removal when the car is over
//                 the class, the PI cap or a power cap; returns 1 when it handled the car), else
//                 sub_82472328: UpgradeWizardParts in SortBalanced order, each (PartEnum, PartLevel)
//                 the car has is put into the configuration (sub_828B1560) and its PI computed
//                 (sub_828B37A8: PI at +0x5C, class at +0x74); kept if PI <= the class maximum,
//                 else undone and counted as a failure; more than
//                 UpgradeWizard\NumFailedUpgradesToSkipBeforeGivingUp (3) failures end the search.
//                 Results at 0x82DDB1B0: +0 credit-limited byte, +4 credits spent, +8 class,
//                 +0xC PI; the parts to buy and install in the vector at 0x82DDB1E4.
//   sub_825157F0  CCalendarCarCheck, search finished: competitive = results PI >= class max - 0.05
//                 (and, with a class restriction, results class == it). Competitive: install the
//                 parts found, or "ALREADY OPTIMIZED". Not: "UNABLE TO OPTIMIZE" with
//                 IDS_Not_Enough_Credits_Found_Parts / IDS_Not_Optimized_Credits_Msg (credit-limited,
//                 parts found / none) or IDS_Not_Optimized_Found_Parts / IDS_Not_Optimized_Msg.
//                 sub_82470340 writes no results PI: when it handles the car (returns 1) the
//                 message reads a PI the worker never set (0 in a fresh session).
//
// fm4_debug_pi_log: the PI the game computes for an owned car, whenever it computes the car's
// figures (sub_82412B38: r3 = the car, car+0x38 = Data_Car.Id; PI to car+0x290, class to
// car+0x2FC). Lines logged while a car is being added to the garage (sub_82431BD8, every add-car
// path; stock parts) are marked "stock": with fm4_debug_render_thumbnails on a test profile they
// give every port's owned stock PI, which `hzbatch.py owned-pi` writes to the registry
// (`pi_display`), so the dealership shows what the game computes.
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <string>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include "app/dev_tools.h"
#include "game/gameplay_rules.h"
#include "game/rerate.h"

FM4_DEV_CVAR_BOOL(fm4_debug_optimize_log, false, "FM4",
                  "Debug: log the career event car check and the optimize-for-this-event parts "
                  "search (the PI the game computes for the car and for each part it tries, and "
                  "the result). Changes nothing")
    .debug_only();
FM4_DEV_CVAR_BOOL(fm4_debug_pi_log, false, "FM4",
                  "Debug: log the PI the game computes for each owned car (stock when the car is "
                  "added to the garage). With fm4_debug_render_thumbnails on a test profile: every "
                  "port's owned PI for hzbatch.py owned-pi. Changes nothing")
    .debug_only();

REX_EXTERN(__imp__sub_82412B38);  // owned car: compute its figures (PI, class, ratings)
REX_EXTERN(__imp__sub_82431BD8);  // career: add a car to the garage (core of every add path)
REX_EXTERN(__imp__sub_824F3958);  // CCalendarCarCheck: is the current car competitive?
REX_EXTERN(__imp__sub_823E5F88);  // car: PI (lfs f1, 0x290(r3))
REX_EXTERN(__imp__sub_82470340);  // optimize: parts removal phase -> 1 = handled
REX_EXTERN(__imp__sub_82472328);  // optimize: greedy parts search
REX_EXTERN(__imp__sub_828B1560);  // put a part configuration into the sim car
REX_EXTERN(__imp__sub_828B37A8);  // performance figures (PI, class) of the sim car
REX_EXTERN(__imp__sub_825157F0);  // CCalendarCarCheck: search finished -> install or message

namespace {

constexpr uint32_t kResults = 0x82DDB1B0;     // search results (see above)
constexpr uint32_t kPartsVector = 0x82DDB1E4; // parts found: begin, end
constexpr uint32_t kClassTable = 0x82DFE820;  // -> 11 x {double MaxPerformanceIndex, int MaxDisplay..}
constexpr int kPartCount = 43;                // part enums 0..42 (table 0x82D8A2B8)
constexpr float kCompetitiveRange = 0.05f;    // GameTunableSettings.ini Calendar\CompetitivePIRange

thread_local int t_adding = 0;
thread_local bool t_in_figures = false;  // inside sub_82412B38
thread_local float t_figures[15];     // figures +0x38..+0x70 of its last sub_828B37A8 call  // inside sub_82431BD8 (adding a car to the garage)
thread_local bool t_in_check = false;
thread_local float t_check_pi = -1.0f;
thread_local bool t_in_search = false;
thread_local int t_calls = 0;
thread_local bool t_have_config = false;
thread_local uint32_t t_config[kPartCount];
thread_local std::string t_change;

bool On() { return REXCVAR_GET(fm4_debug_optimize_log); }

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

float LoadF32(const uint8_t* base, uint32_t address) {
  return std::bit_cast<float>(Load32(base, address));
}

double LoadF64(const uint8_t* base, uint32_t address) {
  uint64_t v;
  std::memcpy(&v, base + address, 8);
  return std::bit_cast<double>(__builtin_bswap64(v));
}

// Displayed PI of a stored one, by the game's class table (linear within each class, 100 at 0).
int DisplayPI(const uint8_t* base, double pi) {
  const uint32_t table = Load32(base, kClassTable);
  if (!table) return -1;
  double prev_x = 0.0, prev_y = 100.0;
  for (int i = 0; i < 11; ++i) {
    const double x = LoadF64(base, table + 16 * i);
    const double y = double(int32_t(Load32(base, table + 16 * i + 8)));
    if (pi <= x) return int(x == prev_x ? y : prev_y + (y - prev_y) * (pi - prev_x) / (x - prev_x) + 0.5);
    prev_x = x;
    prev_y = y;
  }
  return int(prev_y);
}

}  // namespace

REX_HOOK_RAW(sub_824F3958) {
  const uint32_t check = ctx.r3.u32;
  if (!On()) return __imp__sub_824F3958(ctx, base);
  t_in_check = true;
  t_check_pi = -1.0f;
  __imp__sub_824F3958(ctx, base);
  t_in_check = false;
  const float max_pi = LoadF32(base, check + 0x1B4);
  REXLOG_INFO("[optimize] event car check: car PI {:.4f} (~{}), event class max {:.4f}, competitive "
              "from {:.4f} (~{}): {}",
              t_check_pi, DisplayPI(base, t_check_pi), max_pi, max_pi - kCompetitiveRange,
              DisplayPI(base, max_pi - kCompetitiveRange),
              (ctx.r3.u32 & 0xFF) ? "competitive" : "NOT competitive (offers to optimize)");
}

REX_HOOK_RAW(sub_823E5F88) {
  __imp__sub_823E5F88(ctx, base);
  if (t_in_check) t_check_pi = float(ctx.f1.f64);
}

REX_HOOK_RAW(sub_82431BD8) {
  ++t_adding;
  __imp__sub_82431BD8(ctx, base);
  --t_adding;
}

REX_HOOK_RAW(sub_82412B38) {
  const uint32_t car = ctx.r3.u32;
  // The one-off re-rate (game\rerate.h): the car load's own rating of a car the pass rates again.
  if (fm4::rerate::BeforeRating(ctx, base)) return;
  const uint32_t from = uint32_t(ctx.lr);
  t_in_figures = true;
  {
    fm4::rerate::Scope timed(fm4::rerate::RatingStage(from));
    __imp__sub_82412B38(ctx, base);
  }
  t_in_figures = false;
  fm4::rerate::AfterRating(from);
  if (!REXCVAR_GET(fm4_debug_pi_log) && !On()) return;
  const float pi = LoadF32(base, car + 0x290);
  REXLOG_INFO("[pi] car {}: the game computes PI {:.6f} (~{}), class {} ({})", Load32(base, car + 0x38),
              pi, DisplayPI(base, pi), Load32(base, car + 0x2FC),
              t_adding ? "stock: being added to the garage" : "installed parts");
  // The dealership card figures the game computed. The five ratings are copied to the
  // car at car+0x294..0x2A4 in the order Speed, Acceleration, Launch, Braking, Handling (verified
  // against FM4's Data_Car); the figures object of sub_828B37A8 (r30 of this function) holds them
  // at +0x60..+0x70 and what may be the Sim figures at +0x38..+0x58, which the car does not copy;
  // both logged raw (m, m/s, s). `hzbatch.py owned-pi` maps them to Data_Car columns.
  // Installed parts too (the stat bars of an owned car under the GAMEPLAY rows), as "installed ratings" so
  // hzbatch.py owned-pi (stock "ratings" lines only) is not misled.
  {
    std::string line = fmt::format("[pi] car {}: {}ratings", Load32(base, car + 0x38), t_adding ? "" : "installed ");
    for (uint32_t off = 0x294; off <= 0x2A4; off += 4) line += fmt::format(" {:.6f}", LoadF32(base, car + off));
    line += " figures";
    for (int i = 0; i < 15; ++i) line += fmt::format(" {:.6f}", t_figures[i]);
    REXLOG_INFO("{} ({})", line, t_adding ? "stock: being added to the garage" : "installed parts");
  }
}
// Same parameters as sub_82472328 in r3..r10 (+0x14 class byte = the event's TargetClass, +0x18 the
// u16 PI cap m_PIMax, +0x20 the power cap); the rest on the caller's stack (the worker
// sub_82472C08): r1+0x9C -> the PI maximum (written here), r1+0xCC -> the car's garage ClassId,
// r1+0xDC = Data_Car.ClassID. Over the class (garage ClassId > TargetClass) or over the power cap,
// it puts the parts of UpgradeWizardPartsRemoval / UpgradeWizardPowerRemoval back to stock, then
// the stock engine and drivetrain, recomputing the PI each time; returns 1 when the car is still
// over (result code 2/3), 0 when it is under or was never over.
REX_HOOK_RAW(sub_82470340) {
  if (!On()) return __imp__sub_82470340(ctx, base);
  const uint32_t sp = ctx.r1.u32;
  const uint32_t target_ptr = Load32(base, sp + 0x9C);
  const uint32_t garage_class = Load32(base, Load32(base, sp + 0xCC));
  const uint32_t car_class = Load32(base, sp + 0xDC);
  const uint32_t target_class = uint32_t(ctx.r5.u64) >> 24;
  const uint32_t pi_cap = uint32_t(ctx.r6.u64 >> 48);
  const float power_cap = std::bit_cast<float>(uint32_t(ctx.r7.u64 >> 32));
  __imp__sub_82470340(ctx, base);
  const float target = LoadF32(base, target_ptr);
  REXLOG_INFO("[optimize] removal phase: event class {}, car's garage class {} (Data_Car class {}), "
              "PI cap {}, power cap {}, PI maximum {:.4f} (~{}): {}",
              target_class, garage_class, car_class, pi_cap, power_cap, target, DisplayPI(base, target),
              (ctx.r3.u32 & 0xFF) ? "still over after putting every part back to stock: handled, "
                                    "no parts search (\"unable\")"
                                  : "not over, or under after removing parts: parts search follows");
}

// r3..r10 carry the 0x58-byte search parameters by value: +8 credits, +0x14 the class byte,
// +0x20 the power cap (0 = none); f1 = the PI maximum, f2 = Data_Car.CarClassModifier,
// f3 = the stock brakes' GameFrictionScaleBraking.
REX_HOOK_RAW(sub_82472328) {
  if (!On()) return __imp__sub_82472328(ctx, base);
  const uint32_t credits = uint32_t(ctx.r4.u64 >> 32);
  const uint32_t cls = uint32_t(ctx.r5.u64) >> 24;
  const float power_cap = std::bit_cast<float>(uint32_t(ctx.r7.u64 >> 32));
  REXLOG_INFO("[optimize] parts search: PI maximum {:.4f} (~{}), class byte {}, power cap {}, credits "
              "{}, CarClassModifier {}, stock brake friction {}",
              ctx.f1.f64, DisplayPI(base, ctx.f1.f64), cls, power_cap, credits, ctx.f2.f64,
              ctx.f3.f64);
  t_in_search = true;
  t_calls = 0;
  t_have_config = false;
  t_change.clear();
  __imp__sub_82472328(ctx, base);
  t_in_search = false;
  const uint32_t begin = Load32(base, kPartsVector), end = Load32(base, kPartsVector + 4);
  const float pi = LoadF32(base, kResults + 0xC);
  REXLOG_INFO("[optimize] parts search done after {} PI computations: PI {:.4f} (~{}), class {}, "
              "credit-limited {}, spent {}, parts list {} bytes",
              t_calls, pi, DisplayPI(base, pi), Load32(base, kResults + 8), base[kResults],
              Load32(base, kResults + 4), end - begin);
}

// r3 = the car physics struct being filled, r5 = the configuration: the car id at +0, part ids at +0xC + 4 * part
// enum. Every load passes through GAMEPLAY's TIRE GRIP (gameplay_rules.h AfterCarPhysicsLoad: a race car's tyres get
// TIRE GRIP MORE's grip).
REX_HOOK_RAW(sub_828B1560) {
  const uint32_t physics = ctx.r3.u32, configuration = ctx.r5.u32, from = uint32_t(ctx.lr);
  fm4::gameplay_rules::BeforeCarPhysicsLoad();
  if (t_in_search) {
    const uint32_t config = ctx.r5.u32;
    std::string change;
    for (int part = 0; part < kPartCount; ++part) {
      const uint32_t id = Load32(base, config + 0xC + 4 * part);
      if (t_have_config && id != t_config[part]) {
        change += fmt::format(" part {} {}->{}", part, int32_t(t_config[part]), int32_t(id));
      }
      t_config[part] = id;
    }
    t_change = t_have_config ? (change.empty() ? " (no change)" : change) : " (configuration as installed)";
    t_have_config = true;
  }
  {
    fm4::rerate::Scope timed(fm4::rerate::Stage::kPhysics);
    __imp__sub_828B1560(ctx, base);
  }
  fm4::gameplay_rules::AfterCarPhysicsLoad(ctx, base, physics, configuration, from);
}

REX_HOOK_RAW(sub_828B37A8) {
  const uint32_t figures = ctx.r3.u32;
  {
    fm4::rerate::Scope timed(fm4::rerate::Stage::kFigures);
    __imp__sub_828B37A8(ctx, base);
  }
  if (t_in_figures) {
    for (int i = 0; i < 15; ++i) t_figures[i] = LoadF32(base, figures + 0x38 + 4 * i);
  }
  if (t_in_search) {
    ++t_calls;
    const float pi = LoadF32(base, figures + 0x5C);
    REXLOG_INFO("[optimize]   #{}{}: PI {:.4f} (~{}), class {}", t_calls, t_change, pi,
                DisplayPI(base, pi), Load32(base, figures + 0x74));
  }
}

REX_HOOK_RAW(sub_825157F0) {
  if (On()) {
    const uint32_t check = ctx.r3.u32;
    const float max_pi = LoadF32(base, check + 0x1B4);
    const float pi = LoadF32(base, kResults + 0xC);
    const bool parts = Load32(base, kPartsVector) != Load32(base, kPartsVector + 4);
    const bool credit_limited = base[kResults] != 0;
    const bool competitive = pi >= max_pi - kCompetitiveRange;
    const char* outcome = competitive ? (parts ? "install the parts found" : "ALREADY OPTIMIZED")
                          : credit_limited ? (parts ? "IDS_Not_Enough_Credits_Found_Parts" : "IDS_Not_Optimized_Credits_Msg")
                                           : (parts ? "IDS_Not_Optimized_Found_Parts" : "IDS_Not_Optimized_Msg");
    REXLOG_INFO("[optimize] result: PI {:.4f} (~{}) vs competitive from {:.4f}: {} (a class "
                "restriction, if the event has one, also has to match)",
                pi, DisplayPI(base, pi), max_pi - kCompetitiveRange, outcome);
  }
  __imp__sub_825157F0(ctx, base);
}
