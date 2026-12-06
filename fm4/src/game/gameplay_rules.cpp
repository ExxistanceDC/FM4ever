// My Profile > OPTIONS > GAMEPLAY: the settings, the AI's upgrade limits (TIRE GRIP MORE's tire cap), the
// payout caps and WORLD TOUR LENGTH's hooks.
// See gameplay_rules.h; the package itself is written by fm4_app.cpp InstallBuiltinContent, the page's rows are
// app\user_settings.cpp's.
#include "game/gameplay_rules.h"

#include <atomic>
#include <cstring>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>

REXCVAR_DEFINE_BOOL(fm4_rule_fuel_tanks, false, "FM4",
                    "GAMEPLAY > FUEL TANKS: true = every engine's tank converted from litres to gallons (the "
                    "disc's sizes are litres read as gallons). Read at the start");
REXCVAR_DEFINE_BOOL(fm4_rule_tire_wear, false, "FM4",
                    "GAMEPLAY > TIRE WEAR: true = compounds 1-8 wear at about 8 times the disc's rate. "
                    "Read at the start");
REXCVAR_DEFINE_BOOL(fm4_rule_tire_grip, false, "FM4",
                    "GAMEPLAY > TIRE GRIP: true = compounds 1-8 +10 % friction, the drag tire's launch grip "
                    "1.2 -> 2.0, the AI's tire upgrade cap 1.1 -> 1.15. Read at the start");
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

void SetActive(const Rules& rules) {
  g_ai_cap.store(AiTireCap(rules), std::memory_order_relaxed);







  g_event_length.store(rules.event_length, std::memory_order_relaxed);
  g_prize_money.store(rules.prize_money, std::memory_order_relaxed);
}

void OnGameLoop(uint8_t* base) {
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
