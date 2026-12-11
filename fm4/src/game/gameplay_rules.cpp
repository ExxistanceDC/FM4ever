// My Profile > OPTIONS > GAMEPLAY: the settings, the AI's upgrade limits (TIRE GRIP MORE's tire cap), the
// payout caps, WORLD TOUR LENGTH's hooks and TIRE GRIP MORE on the race cars' tyres.
// See gameplay_rules.h; the package itself is written by fm4_app.cpp InstallBuiltinContent, the page's rows are
// app\user_settings.cpp's.
#include "game/gameplay_rules.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <ctime>
#include <vector>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <mutex>
#include <sstream>
#include <string_view>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>

#include <fmt/format.h>

#include "app/dev_tools.h"

REXCVAR_DEFINE_BOOL(fm4_rule_fuel_tanks, false, "FM4",
                    "GAMEPLAY > FUEL TANKS: true = every engine's tank converted from litres to gallons (the "
                    "disc's sizes are litres read as gallons). Read at the start");
REXCVAR_DEFINE_BOOL(fm4_rule_tire_wear, false, "FM4",
                    "GAMEPLAY > TIRE WEAR: true = compounds 1-8 wear at about 8 times the disc's rate. "
                    "Read at the start");
REXCVAR_DEFINE_BOOL(fm4_rule_tire_grip, false, "FM4",
                    "GAMEPLAY > TIRE GRIP: true = compounds 1-8 +10 % friction, the drag tire's launch "
                    "grip 1.2 -> 2.0 on the race cars' tyres (PI, class and stats stay Turn 10's), the "
                    "AI's tire upgrade cap 1.1 -> 1.15. Read at the start");
REXCVAR_DEFINE_BOOL(fm4_rule_countersteer, false, "FM4",
                    "GAMEPLAY > COUNTERSTEER: true = steering rates 100 / 105 / 140 (turn-in / centring / "
                    "countersteer) on every car at 105 / 105 / 105. Read at the start");
REXCVAR_DEFINE_INT32(fm4_rule_prize_money, 100, "FM4",
                     "GAMEPLAY > PRIZE MONEY, percent: 50 or 200 scale every track's winnings; anything else "
                     "is the game's own. Read at the start");
REXCVAR_DEFINE_INT32(fm4_rule_event_length, 100, "FM4",
                     "GAMEPLAY > EVENT LENGTH, percent: 110, 125, 150, 175, 200 or 250 = the Event List's races of 2 laps or "
                     "more that much longer, rounded up, at most 75 (World Tour keeps its own laps); anything else is the "
                     "game's own. Read at the start");
REXCVAR_DEFINE_INT32(fm4_rule_world_tour_length, 100, "FM4",
                     "GAMEPLAY > WORLD TOUR LENGTH, percent: 110, 125, 150, 175, 200 or 250 = World Tour's races of "
                     "2 laps or more that much longer, rounded up, at most 75 (the calendar is read, never "
                     "changed); anything else is the game's own. Read at every World Tour lap read, so it applies at once");
REXCVAR_DEFINE_BOOL(fm4_rule_level_reward_cars, true, "FM4",
                    "GAMEPLAY > LEVEL REWARD CARS: false = no car gifted at a driver level-up (cars "
                    "already gifted stay). Read at the start");








FM4_DEV_CVAR_BOOL(fm4_debug_tire_grip_log, false, "FM4",
                  "Debug: log every race car's tyre set-up (TIRE GRIP MORE's grip) and every lap-simulation rating "
                  "of a car physics struct (the PI, and whether Turn 10's tyre grip was put back for it), and the "
                  "race cars' front lateral grip every ~10 s. Changes nothing")
    .debug_only();
FM4_DEV_CVAR_BOOL(fm4_debug_tire_grip_in_database, false, "FM4",
                  "Debug: TIRE GRIP MORE as 0.7.3 had it - the friction statement in the GAMEPLAY package "
                  "and nothing on the race cars' tyres - to compare the PI the garage computes before and "
                  "later. Read at the start")
    .debug_only();

FM4_DEV_CVAR_BOOL(fm4_debug_rerate_force, false, "FM4",
                  "Debug: re-rate every owned car at every profile load (the one-off re-rate) without "
                  "marking the profile done, and log each car whose rating changes")
    .debug_only();

REX_EXTERN(__imp__sub_828B2D68);  // the PI's lap simulation of a car physics struct (r5) -> f1 the PI
extern "C" REX_FUNC(sub_828B2D68);  // its hook below
FM4_DEV_CVAR_BOOL(fm4_debug_rerate_in_autorun, false, "FM4",
                  "Debug: let the one-off re-rate run in a benchmark autorun too (the autorun puts the save back "
                  "afterwards; with fm4_debug_benchmark_keep a test can keep it)")
    .debug_only();
REXCVAR_DECLARE(bool, fm4_benchmark_autorun);
REX_EXTERN(__imp__sub_824236F0);  // profile load: re-rate the garage's cars whose PI <> MirroredPerformanceIndex

namespace fm4::gameplay_rules {

namespace {

std::atomic<float> g_ai_cap{0.0f};  // this start's AI cap, 0 = the game's own
std::atomic<bool> g_ai_cap_logged{false};







uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

float LoadFloat(const uint8_t* base, uint32_t address) {
  const uint32_t bits = Load32(base, address);
  float f;
  std::memcpy(&f, &bits, 4);
  return f;
}

void StoreFloat(uint8_t* base, uint32_t address, float f) {
  uint32_t bits;
  std::memcpy(&bits, &f, 4);
  bits = __builtin_bswap32(bits);
  std::memcpy(base + address, &bits, 4);
}

void Store32(uint8_t* base, uint32_t address, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(base + address, &v, 4);
}

// This start's EVENT LENGTH and PRIZE MONEY for the payout caps (WORLD TOUR LENGTH is read live).
std::atomic<int> g_event_length{100}, g_prize_money{100};

// One payout cap (game thread only, from OnGameLoop): the game's own value and the one written last (-1 none). A value
// in the object other than the one written is the game's (the first look, or the ini read after a first write).
struct PayoutCap {
  uint32_t offset;
  int32_t original = -1, written = -1;
};
PayoutCap g_caps[2] = {{kMaxBaseCreditsPerRace}, {kMaxExperiencePerRace}};

// TIRE GRIP MORE on the race cars' tyres (gameplay_rules.h MoreGrip). The car physics struct's tyres and their six
// scales; the race car set-up's call of the loader (sub_823CB8E8, `bl sub_828B1560` at 0x823CBB04).
constexpr uint32_t kRaceCarLoadReturn = 0x823CBB08;
constexpr uint32_t kTires[2] = {0x13F0, 0x1FF4};  // front, rear
constexpr uint32_t kTireScales[6] = {0x18, 0x1C, 0x20, 0x24, 0xB78, 0xB7C};
std::atomic<bool> g_tire_grip{false};  // TIRE GRIP MORE this start
// The TireCompoundID the loader read last on this thread (the mid-asm hook FM4TireCompound), 0 = none.
thread_local int t_compound = 0;
// Each tyre as loaded and as driven (as many as differ: one per compound and axle at most), for the ratings.
struct GripPair {
  int compound;
  TireGrip turn10, more;
};
std::mutex g_grip_mutex;
GripPair g_grip_pairs[2 * 9];
int g_grip_count = 0;
bool g_grip_logged[10] = {};
// fm4_debug_tire_grip_log: the race cars' structs (game memory), to read their grip back during the race.
struct WatchedCar {
  uint32_t physics, car;
};
WatchedCar g_watched[16];
int g_watched_count = 0;
uint32_t g_watch_iterations = 0;
// fm4_debug_tire_grip_log: the arguments of the figures' own lap-simulation call (sub_828B37A8 at 0x828B3CF8: r3 the
// PI calculator, r4 its track, r7 the car's CarPIOverrides flag, r8-r10 0, f1 CarClassModifier), so a race car can be
// rated the way the AI's search and the PI check rate it.
std::atomic<bool> g_rate_args_ready{false};
uint32_t g_rate_r3 = 0, g_rate_r4 = 0;
double g_rate_f1 = 0.0;

TireGrip LoadTire(const uint8_t* base, uint32_t tire) {
  float v[6];
  for (int i = 0; i < 6; ++i) v[i] = LoadFloat(base, tire + kTireScales[i]);
  return {v[0], v[1], v[2], v[3], v[4], v[5]};
}

void StoreTire(uint8_t* base, uint32_t tire, const TireGrip& t) {
  const float v[6] = {t.lat, t.brake, t.accel0, t.accel1, t.fric0, t.fric1};
  for (int i = 0; i < 6; ++i) StoreFloat(base, tire + kTireScales[i], v[i]);
}

// The pair whose driven values a tyre holds, or nullptr (game thread or the optimiser's worker; under the mutex).
const GripPair* PairDrivenAs(const TireGrip& t) {
  for (int i = 0; i < g_grip_count; ++i) {
    if (g_grip_pairs[i].more == t) return &g_grip_pairs[i];
  }
  return nullptr;
}

// The cap scaled by `factor` (the game's own at 1); true when it was written.
bool ScaleCap(uint8_t* base, uint32_t settings, PayoutCap& cap, double factor) {
  const int32_t now = int32_t(Load32(base, settings + cap.offset));
  if (cap.written < 0 || now != cap.written) cap.original = now;
  const int32_t want = ScaledCap(cap.original, factor);
  if (now == want) return false;
  Store32(base, settings + cap.offset, uint32_t(want));
  cap.written = want;
  return true;
}

}  // namespace

Rules FromSettings() {
  Rules r;
  r.fuel_tanks = REXCVAR_GET(fm4_rule_fuel_tanks);
  r.tire_wear = REXCVAR_GET(fm4_rule_tire_wear);
  r.tire_grip = REXCVAR_GET(fm4_rule_tire_grip);
  r.countersteer = REXCVAR_GET(fm4_rule_countersteer);
  r.prize_money = REXCVAR_GET(fm4_rule_prize_money);
  r.event_length = REXCVAR_GET(fm4_rule_event_length);
  r.level_reward_cars = REXCVAR_GET(fm4_rule_level_reward_cars);



  return r;
}

std::string PackageSql(const Rules& rules) {
  std::string sql = Sql(rules);
  if (rules.tire_grip && REXCVAR_GET(fm4_debug_tire_grip_in_database)) sql += kTireGripReferenceSql;
  return sql;
}

void SetActive(const Rules& rules) {
  g_tire_grip.store(rules.tire_grip && !REXCVAR_GET(fm4_debug_tire_grip_in_database), std::memory_order_relaxed);
  g_ai_cap.store(AiTireCap(rules), std::memory_order_relaxed);







  g_event_length.store(rules.event_length, std::memory_order_relaxed);
  g_prize_money.store(rules.prize_money, std::memory_order_relaxed);
}

void BeforeCarPhysicsLoad() { t_compound = 0; }

void AfterCarPhysicsLoad(PPCContext& ctx, uint8_t* base, uint32_t physics, uint32_t config, uint32_t from) {
  if (from != kRaceCarLoadReturn) return;
  const bool grip = g_tire_grip.load(std::memory_order_relaxed);
  const bool debug = REXCVAR_GET(fm4_debug_tire_grip_log);
  if (!grip && !debug) return;
  const int compound = t_compound;
  const uint32_t car = config ? Load32(base, config) : 0;
  for (int axle = 0; axle < 2; ++axle) {
    const uint32_t tire = physics + kTires[axle];
    const TireGrip turn10 = LoadTire(base, tire);
    const TireGrip more = grip ? MoreGrip(compound, turn10) : turn10;
    if (debug) {
      REXLOG_INFO("[grip] race car {} {} tyre, compound {}: lateral {:.6f} -> {:.6f}, braking {:.6f} -> {:.6f}, "
                  "accel {:.6f} / {:.6f} -> {:.6f} / {:.6f}, scale {:.6f} / {:.6f} -> {:.6f} / {:.6f} (struct {:08X})",
                  car, axle ? "rear" : "front", compound, turn10.lat, more.lat, turn10.brake, more.brake,
                  turn10.accel0, turn10.accel1, more.accel0, more.accel1, turn10.fric0, turn10.fric1, more.fric0,
                  more.fric1, physics);
    }
    if (more == turn10) continue;
    StoreTire(base, tire, more);
    std::lock_guard<std::mutex> lock(g_grip_mutex);
    bool known = false;
    for (int i = 0; i < g_grip_count; ++i) known |= g_grip_pairs[i].turn10 == turn10 && g_grip_pairs[i].more == more;
    if (!known && g_grip_count < int(std::size(g_grip_pairs))) g_grip_pairs[g_grip_count++] = {compound, turn10, more};
    if (axle == 0 && compound >= 0 && compound < 10 && !g_grip_logged[compound]) {
      g_grip_logged[compound] = true;
      REXLOG_INFO("[gameplay] TIRE GRIP MORE: race cars on tyre compound {}: lateral {:.4f} -> {:.4f}, braking {:.4f} "
                  "-> {:.4f}, acceleration {:.4f} / {:.4f} -> {:.4f} / {:.4f} (PI and stats rated on Turn 10's)",
                  compound, turn10.lat, more.lat, turn10.brake, more.brake, turn10.accel0, turn10.accel1,
                  more.accel0, more.accel1);
    }
  }
  if (debug && g_rate_args_ready.load(std::memory_order_acquire)) {
    // The race car rated as the AI's search and the PI check rate it (through the hook: Turn 10's tyres put back),
    // and once more on the tyres it drives on (the original, no swap). The calculator's own arguments, the car's
    // flag taken as 0 (no CarPIOverrides entry); the struct is copied by the simulation, so nothing of the car changes.
    PPCContext rated = ctx;
    rated.r3.u64 = g_rate_r3;
    rated.r4.u64 = g_rate_r4;
    rated.r5.u64 = physics;
    rated.r7.u64 = rated.r8.u64 = rated.r9.u64 = rated.r10.u64 = 0;
    rated.f1.f64 = g_rate_f1;
    PPCContext driven = rated;
    sub_828B2D68(rated, base);
    __imp__sub_828B2D68(driven, base);
    REXLOG_INFO("[grip] race car {} (compound {}) rated: PI {:.6f} as the game rates it now, {:.6f} on the tyres it "
                "drives on", car, compound, rated.f1.f64, driven.f1.f64);
  }
  if (debug) {
    std::lock_guard<std::mutex> lock(g_grip_mutex);
    bool known = false;
    for (int i = 0; i < g_watched_count; ++i) known |= g_watched[i].physics == physics;
    if (!known && g_watched_count < int(std::size(g_watched))) g_watched[g_watched_count++] = {physics, car};
  }
}

void OnGameLoop(uint8_t* base) {
  // fm4_debug_tire_grip_log: what the race cars' physics holds now, every ~10 s of loop iterations at 60.
  if (REXCVAR_GET(fm4_debug_tire_grip_log) && ++g_watch_iterations % 600 == 0) {
    std::lock_guard<std::mutex> lock(g_grip_mutex);
    for (int i = 0; i < g_watched_count; ++i) {
      const TireGrip front = LoadTire(base, g_watched[i].physics + kTires[0]);
      const TireGrip rear = LoadTire(base, g_watched[i].physics + kTires[1]);
      REXLOG_INFO("[grip] race car {} (struct {:08X}) now: front lateral {:.6f}, rear lateral {:.6f}, front accel "
                  "{:.6f}", g_watched[i].car, g_watched[i].physics, front.lat, rear.lat, front.accel1);
    }
  }
  const uint32_t settings = Load32(base, kGameSettings);
  if (settings < 0x00010000u || settings >= 0xA0000000u) return;  // not made yet
  // The payout caps (gameplay_rules.h PayoutCapFactor): nothing read or written while the factor is 1 and nothing
  // was ever written.
  const double factor = PayoutCapFactor(g_event_length.load(std::memory_order_relaxed),
                                        REXCVAR_GET(fm4_rule_world_tour_length),
                                        g_prize_money.load(std::memory_order_relaxed));
  if (factor != 1.0 || g_caps[0].written >= 0 || g_caps[1].written >= 0) {
    const bool credits = ScaleCap(base, settings, g_caps[0], factor);
    const bool xp = ScaleCap(base, settings, g_caps[1], factor);
    if (credits || xp) {
      REXLOG_INFO("[gameplay] payout caps x{:.2f} (lengths, prize money): credits {} -> {}, XP {} -> {} a race",
                  factor, g_caps[0].original, int32_t(Load32(base, settings + kMaxBaseCreditsPerRace)),
                  g_caps[1].original, int32_t(Load32(base, settings + kMaxExperiencePerRace)));
    }
  }
  // The AI's upgrade limits (0 = the game's own, never written). Written again if the ini's values land after a first
  // write (it is read just after the object is made).
  const float cap = g_ai_cap.load(std::memory_order_relaxed);

  if (cap == 0.0f) return;
  const float front = LoadFloat(base, settings + kAiMaxFrontTireFriction);
  const float rear = LoadFloat(base, settings + kAiMaxRearTireFriction);
  if (front == cap && rear == cap) return;
  StoreFloat(base, settings + kAiMaxFrontTireFriction, cap);
  StoreFloat(base, settings + kAiMaxRearTireFriction, cap);
  if (!g_ai_cap_logged.exchange(true)) {
    REXLOG_INFO("[gameplay] TIRE GRIP MORE: the AI's tire upgrade cap {:.3f} / {:.3f} -> {:.3f} (settings {:08X})",
                front, rear, cap, settings);
  }















































}

int WorldTourLaps(int laps) { return LongerLaps(laps, REXCVAR_GET(fm4_rule_world_tour_length)); }

}  // namespace fm4::gameplay_rules

namespace {

// The last (laps, laps used, percent) each World Tour hook logged: a line when it changes, so a stop browsed on the map
// again logs nothing new. Bits 0-7 the stop's byte, 8-15 the laps used, 16-31 the percent; ~0 = nothing logged yet.
std::atomic<uint32_t> g_world_tour_logged[2] = {~0u, ~0u};

void LogWorldTourLaps(int site, const char* what, int laps, int used) {
  const int percent = REXCVAR_GET(fm4_rule_world_tour_length);
  const uint32_t key = (uint32_t(laps) & 0xFF) | (uint32_t(used) & 0xFF) << 8 | (uint32_t(percent) & 0xFFFF) << 16;
  if (g_world_tour_logged[site].exchange(key, std::memory_order_relaxed) == key) return;
  REXLOG_INFO("[gameplay] WORLD TOUR LENGTH {}: {} laps -> {} ({}%)", what, laps, used,
              fm4::gameplay_rules::IsLengthPercent(percent) ? percent : 100);
}

}  // namespace

// sub_82484F08 after `extsb r11, r11` at 0x82485154: r11 = the stop's laps (-1 = Races.NumLaps), stored as the World
// Tour race's laps by the `stw r11, 4(r31)` that follows (gameplay_rules.h, WORLD TOUR LENGTH).
void FM4WorldTourLaps(PPCRegister& r11) {
  const int laps = int32_t(r11.u32);
  const int used = fm4::gameplay_rules::WorldTourLaps(laps);
  LogWorldTourLaps(0, "race", laps, used);
  if (used != laps) r11.u64 = uint64_t(int64_t(used));
}

// sub_8263A920 after `extsb r4, r11` at 0x8263AC98: r4 = the stop's laps as the World Tour map's stop panel prints them
// (sub_829B4B00 next).
void FM4WorldTourPanelLaps(PPCRegister& r4) {
  const int laps = int32_t(r4.u32);
  const int used = fm4::gameplay_rules::WorldTourLaps(laps);
  LogWorldTourLaps(1, "map panel", laps, used);
  if (used != laps) r4.u64 = uint64_t(int64_t(used));
}

// sub_828AE7E8 (the car physics loader's tyres) after `mr r23, r3` at 0x828AE850: r23 = the tyre upgrade's
// TireCompoundID as text, a std::string (MSVC's layout, big-endian: the characters inline at +0 while the capacity
// +0x14 is under 16, else a pointer at +0; the length at +0x10), which sub_82334510 appends to `SELECT * FROM
// List_TireCompound WHERE TireCompoundID=`. Noted for AfterCarPhysicsLoad; changes nothing.
void FM4TireCompound(PPCRegister& r23) {
  namespace gr = fm4::gameplay_rules;
  const uint8_t* base = rex::system::kernel_state()->memory()->virtual_membase();
  const uint32_t text = r23.u32;
  gr::t_compound = 0;
  if (text < 0x10000u || text >= 0xA0000000u) return;
  const uint32_t length = gr::Load32(base, text + 0x10);
  const uint32_t data = gr::Load32(base, text + 0x14) >= 0x10 ? gr::Load32(base, text) : text;
  if (length == 0 || length > 9 || data < 0x10000u || data >= 0xA0000000u) return;
  gr::t_compound = gr::CompoundId(reinterpret_cast<const char*>(base + data), length);
}

// The PI's lap simulation (sub_828B2D68: r5 = a car physics struct, f1 = the PI). Its callers: sub_828B37A8 (the
// figures of a struct built only to be rated, from the database: Turn 10's tyres already), the AI's upgrade search
// sub_823C4BE8 and the race's PI check sub_823C4FB0 (copies of a race car's struct). With TIRE GRIP MORE a race car's
// tyres hold MoreGrip's values; for the call they get Turn 10's back, so the race car is rated as the garage and the
// dealer rate it. ORIGINAL: a plain call.
REX_HOOK_RAW(sub_828B2D68) {
  namespace gr = fm4::gameplay_rules;
  const bool debug = REXCVAR_GET(fm4_debug_tire_grip_log);
  if (!gr::g_tire_grip.load(std::memory_order_relaxed) && !debug) return __imp__sub_828B2D68(ctx, base);
  const uint32_t physics = ctx.r5.u32;
  const uint32_t from = uint32_t(ctx.lr);
  if (debug && from == 0x828B3CFC && !gr::g_rate_args_ready.load(std::memory_order_relaxed)) {
    gr::g_rate_r3 = ctx.r3.u32;
    gr::g_rate_r4 = ctx.r4.u32;
    gr::g_rate_f1 = ctx.f1.f64;
    gr::g_rate_args_ready.store(true, std::memory_order_release);
  }
  gr::TireGrip driven[2];
  bool swapped[2] = {false, false};
  int compound = 0;
  float rated_lat = 0.0f;
  {
    std::lock_guard<std::mutex> lock(gr::g_grip_mutex);
    for (int axle = 0; axle < 2; ++axle) {
      const uint32_t tire = physics + gr::kTires[axle];
      driven[axle] = gr::LoadTire(base, tire);
      if (const gr::GripPair* pair = gr::PairDrivenAs(driven[axle])) {
        gr::StoreTire(base, tire, pair->turn10);
        swapped[axle] = true;
        compound = pair->compound;
        if (axle == 0) rated_lat = pair->turn10.lat;
      }
    }
  }
  __imp__sub_828B2D68(ctx, base);
  for (int axle = 0; axle < 2; ++axle) {
    if (swapped[axle]) gr::StoreTire(base, physics + gr::kTires[axle], driven[axle]);
  }
  if (debug && from != 0x828B3CFC) {  // the figures' own call is logged by fm4_debug_pi_log's lines
    REXLOG_INFO("[grip] lap-simulation rating from {:08X} (struct {:08X}): PI {:.6f}, {}", from, physics, ctx.f1.f64,
                swapped[0] || swapped[1]
                    ? fmt::format("rated on Turn 10's tyre grip (compound {}: the race car drives on lateral {:.4f}, "
                                  "rated on {:.4f})",
                                  compound, driven[0].lat, rated_lat)
                    : std::string("tyres as loaded"));
  }
}

// ---- The one-off re-rate of every owned car at profile load ----
//
// FM4's own load-time re-rate (default.xex 0.0.4.8): the profile load (sub_82616918, 0x82616E94) calls sub_824236F0
// with the garage (r3; +0 the profile, +4 the std::string "<prefix>Career_Garage"). It selects `SELECT ID FROM %s WHERE
// PerformanceIndex <> MirroredPerformanceIndex AND IsCarInstalled(%s.CarId)` (sub_823F2C60), loads each car
// (sub_82423088) and rates it with sub_82412B38, the function an upgrade, a tune and Upgrade Car use, whose `UPDATE
// ... SET ClassID, PerformanceIndex, the five ratings, ..., MirroredPerformanceIndex = ... WHERE Id` writes the row; it
// returns 1 when the query had rows, and the caller then saves the profile (sub_8242CDB8, only while the profile's
// saving byte +0x1A is set). Turn 10 used it for the title update's CarPIOverrides (sub_8240FA88 adds the column and
// copies PerformanceIndex into it for the other cars).
// Once per profile FM4ever makes that pass take every installed car: MirroredPerformanceIndex = -1 on them just before
// it, so the game rates them all again on Turn 10's tyres and writes each row as it always does (Mirrored included).
// Done is a line in FM4ever-ratings.txt in the profile's folder (beside FM4ever-achievements.txt), never in the save.
// The pass waits until the profile can be saved (+0x1A), so a re-rate that would not be kept is not marked done.
namespace {

namespace fs = std::filesystem;

constexpr uint32_t kProfileDatabase = 0x82DC44B4;  // the profile database connection (as garage.cpp)
constexpr char kRatingsFile[] = "FM4ever-ratings.txt";
constexpr char kRerateDone[] = "rerated-after-tire-grip-fix";

std::mutex g_rerate_mutex;
fs::path g_rerate_profile;  // the signed-in profile's folder (SetProfileFolder), under g_rerate_mutex

// Guest calls from the hook with registers of their own, on the stack below the hooked call's (garage.cpp's Guest).
class RerateGuest {
 public:
  RerateGuest(PPCContext& parent, uint8_t* base) : base_(base) {
    ctx_.r13 = parent.r13;
    ctx_.fpscr = parent.fpscr;
    slot_ = ((parent.r1.u32 - 0x200) & ~0xFu) - 0x10;
    ctx_.r1.u32 = slot_ - 0x400;
  }
  ~RerateGuest() {
    for (uint32_t block : heap_) rex::system::kernel_state()->memory()->SystemHeapFree(block);
  }
  uint32_t Call(PPCFunc* fn, std::initializer_list<uint32_t> args) {
    PPCRegister* regs[] = {&ctx_.r3, &ctx_.r4, &ctx_.r5, &ctx_.r6};
    size_t i = 0;
    for (uint32_t a : args) regs[i++]->u64 = a;
    const uint32_t r1 = ctx_.r1.u32;
    fn(ctx_, base_);
    ctx_.r1.u32 = r1;
    return ctx_.r3.u32;
  }
  uint32_t CallVirtual(uint32_t object, uint32_t offset, std::initializer_list<uint32_t> args) {
    const uint32_t fn = fm4::gameplay_rules::Load32(base_, fm4::gameplay_rules::Load32(base_, object) + offset);
    return Call(rex::runtime::ResolveIndirectFunction(fn), args);
  }
  // Prepares and runs a statement on the profile database (vtable +0x18; an UPDATE runs on prepare); 0 = failed.
  uint32_t Prepare(std::string_view sql) {
    const uint32_t db = fm4::gameplay_rules::Load32(base_, kProfileDatabase);
    const uint32_t block = rex::system::kernel_state()->memory()->SystemHeapAlloc(uint32_t(sql.size() + 1));
    if (!db || !block) return 0;
    heap_.push_back(block);
    std::memcpy(base_ + block, sql.data(), sql.size());
    base_[block + sql.size()] = 0;
    fm4::gameplay_rules::Store32(base_, slot_, 0);
    CallVirtual(db, 0x18, {slot_, db, block});
    return fm4::gameplay_rules::Load32(base_, slot_);
  }
  bool Exec(std::string_view sql) {
    const uint32_t statement = Prepare(sql);
    if (!statement) {
      REXLOG_WARN("[ratings] SQL failed: {}", sql.substr(0, 160));
      return false;
    }
    CallVirtual(statement, 0x8, {statement});
    return true;
  }
  // The first column of the first row as an integer (+0x48), -1 when the statement fails.
  int64_t Int(std::string_view sql) {
    const uint32_t statement = Prepare(sql);
    if (!statement) {
      REXLOG_WARN("[ratings] SQL failed: {}", sql.substr(0, 160));
      return -1;
    }
    const int32_t value = int32_t(CallVirtual(statement, 0x48, {statement, 0, 0, 0}));
    CallVirtual(statement, 0x8, {statement});
    return value;
  }

 private:
  PPCContext ctx_{};
  uint8_t* base_;
  uint32_t slot_ = 0;
  std::vector<uint32_t> heap_;
};

bool RerateDone(const fs::path& folder) {
  std::ifstream in(folder / kRatingsFile, std::ios::binary);
  std::string line;
  while (std::getline(in, line)) {
    if (line.rfind(kRerateDone, 0) == 0) return true;
  }
  return false;
}

bool MarkRerateDone(const fs::path& folder, int64_t cars, int64_t changed) {
  std::error_code ec;
  fs::create_directories(folder, ec);
  std::ofstream out(folder / kRatingsFile, std::ios::binary | std::ios::app);
  const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm local{};
#if defined(_WIN32)
  localtime_s(&local, &now);
#else
  localtime_r(&now, &local);
#endif
  out << fmt::format("{} {:04}-{:02}-{:02} {} cars, {} changed\n", kRerateDone, local.tm_year + 1900,
                     local.tm_mon + 1, local.tm_mday, cars, changed);
  return bool(out);
}

// A std::string of the guest (MSVC's layout: inline at +0 while the capacity is under 16, else a pointer; the length
// at +0x10, the capacity at +0x14).
std::string GuestString(const uint8_t* base, uint32_t s) {
  const uint32_t size = fm4::gameplay_rules::Load32(base, s + 0x10);
  const uint32_t data = fm4::gameplay_rules::Load32(base, s + 0x14) >= 16 ? fm4::gameplay_rules::Load32(base, s) : s;
  if (size > 256 || data < 0x10000u || data >= 0xA0000000u) return {};
  return std::string(reinterpret_cast<const char*>(base + data), size);
}

}  // namespace

void fm4::gameplay_rules::SetProfileFolder(const std::filesystem::path& folder) {
  std::lock_guard lock(g_rerate_mutex);
  g_rerate_profile = folder;
}

// FM4's load-time re-rate (above): r3 = the garage -> r3 = 1 when it re-rated (the caller then saves).
REX_HOOK_RAW(sub_824236F0) {
  const uint32_t garage = ctx.r3.u32;
  const std::string table = garage ? GuestString(base, garage + 4) : std::string();
  const uint32_t profile = garage ? fm4::gameplay_rules::Load32(base, garage) : 0;
  const bool saving = profile && base[profile + 0x1A] != 0;
  const bool force = REXCVAR_GET(fm4_debug_rerate_force);
  fs::path folder;
  {
    std::lock_guard lock(g_rerate_mutex);
    folder = g_rerate_profile;
  }
  const bool done = !folder.empty() && RerateDone(folder);
  const bool table_ok = table.ends_with("Career_Garage") &&
                        table.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") ==
                            std::string::npos;
  // A benchmark autorun puts the profile's files back when it ends: a re-rate saved there would
  // be lost while marked done.
  const bool autorun = REXCVAR_GET(fm4_benchmark_autorun) && !REXCVAR_GET(fm4_debug_rerate_in_autorun);
  const bool pass = table_ok && (force || (!done && saving && !folder.empty() && !autorun));
  if (!pass) {
    __imp__sub_824236F0(ctx, base);
    if (table_ok) {
      REXLOG_INFO("[ratings] profile load: {}",
                  done ? "every owned car was re-rated once before (FM4ever-ratings.txt); the game's own pass only"
                  : folder.empty() ? "the one-off re-rate waits (no profile folder)"
                  : !saving        ? "the one-off re-rate waits (the profile cannot be saved yet: its byte +0x1A is 0)"
                                   : "the one-off re-rate waits (a benchmark autorun puts the save back)");
    }
    return;
  }
  RerateGuest g(ctx, base);
  const std::string installed = fmt::format("IsCarInstalled({}.CarId)", table);
  const int64_t cars = g.Int(fmt::format("SELECT COUNT() FROM {} WHERE {}", table, installed));
  const int64_t game_due =
      g.Int(fmt::format("SELECT COUNT() FROM {} WHERE PerformanceIndex <> MirroredPerformanceIndex AND {}", table,
                        installed));
  const int64_t changes_before = g.Int(fmt::format("SELECT COUNT() FROM {}", std::string(table, 0,
                                                   table.size() - std::strlen("Career_Garage")) + "ChangeTracking"));
  g.Exec("DROP TABLE IF EXISTS temp.fm4ever_rerate");
  const bool snapshot = g.Exec(fmt::format("CREATE TEMP TABLE fm4ever_rerate AS SELECT * FROM {}", table));
  const bool marked = snapshot && g.Exec(fmt::format("UPDATE {} SET MirroredPerformanceIndex = -1 WHERE {}", table,
                                                     installed));
  const auto start = std::chrono::steady_clock::now();
  __imp__sub_824236F0(ctx, base);
  const uint32_t result = ctx.r3.u32;
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  RerateGuest after(ctx, base);
  const std::string columns[] = {"ClassID", "PerformanceIndex", "SpeedRating", "AccelerationRating", "LaunchRating",
                                 "BrakingRating", "HandlingRating"};
  std::string differs;
  for (const std::string& c : columns) differs += fmt::format("{}g.{} IS NOT s.{}", differs.empty() ? "" : " OR ", c, c);
  const int64_t changed = snapshot ? after.Int(fmt::format(
      "SELECT COUNT() FROM {} AS g JOIN temp.fm4ever_rerate AS s ON g.Id = s.Id WHERE {}", table, differs)) : -1;
  const int64_t rows_differ = snapshot ? after.Int(fmt::format(
      "SELECT COUNT() FROM (SELECT * FROM {} EXCEPT SELECT * FROM temp.fm4ever_rerate)", table)) : -1;
  const int64_t left = after.Int(fmt::format("SELECT COUNT() FROM {} WHERE MirroredPerformanceIndex = -1", table));
  const int64_t changes_after = after.Int(fmt::format("SELECT COUNT() FROM {}", std::string(table, 0,
                                          table.size() - std::strlen("Career_Garage")) + "ChangeTracking"));
  if (snapshot && changed > 0) {
    // Each car whose rating moved (the first 40): old -> new PI (millionths), class and handling (thousandths).
    for (int64_t i = 0; i < changed && i < 40; ++i) {
      const std::string row = fmt::format(
          "FROM {} AS g JOIN temp.fm4ever_rerate AS s ON g.Id = s.Id WHERE {} ORDER BY g.Id LIMIT 1 OFFSET {}", table,
          differs, i);
      REXLOG_INFO("[ratings]   garage car {} (car {}): PI {} -> {} (millionths), class {} -> {}, handling {} -> {}",
                  after.Int("SELECT g.Id " + row), after.Int("SELECT g.CarId " + row),
                  after.Int("SELECT CAST(ROUND(s.PerformanceIndex * 1000000) AS INT) " + row),
                  after.Int("SELECT CAST(ROUND(g.PerformanceIndex * 1000000) AS INT) " + row),
                  after.Int("SELECT s.ClassID " + row), after.Int("SELECT g.ClassID " + row),
                  after.Int("SELECT CAST(ROUND(s.HandlingRating * 1000) AS INT) " + row),
                  after.Int("SELECT CAST(ROUND(g.HandlingRating * 1000) AS INT) " + row));
    }
  }
  after.Exec("DROP TABLE IF EXISTS temp.fm4ever_rerate");
  const bool complete = marked && left == 0;
  REXLOG_INFO("[ratings] profile load: {} cars checked, {} re-rated (rating changed; {} rows differ in any column, "
              "{} the game had due anyway), {:.2f} s, change log {} -> {} rows, profile saving {}{}",
              cars, changed, rows_differ, game_due, seconds, changes_before, changes_after, saving ? "on" : "off",
              force ? " [fm4_debug_rerate_force: not marked done]"
                    : complete ? (MarkRerateDone(folder, cars, changed) ? "; marked done in FM4ever-ratings.txt"
                                                                       : "; could not write FM4ever-ratings.txt")
                               : "; NOT complete, tried again at the next load");
  ctx.r3.u64 = result;
}