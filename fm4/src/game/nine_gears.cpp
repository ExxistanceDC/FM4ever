// Nine forward gears (section 12 the site list). The game's
// gearbox holds reverse + eight forward gears and uses gear index 9 as neutral. A car whose gearbox row says
// NumGears 10 gets a tenth table slot in its dynamics' gearbox (forward gears 1..9) and neutral at index 10;
// the rules are game\nine_gears_rules.h. Every hook here returns without writing anything when the gearbox
// count is 9 or less, so every other car runs exactly the game's code and data.
//
// Guest pieces (default.xex 0.0.4.8, FM4ever's own analysis). Views of the car's dynamics: A (the update
// code; gearbox T = A+0x121C) and B = A+0x960 (CCarDynamics' getters). T+0x00 / +0x01 the current / target
// gear, T+0x1C the count (A+0x1238, B+0x8D8), T+0x20 + 12 i {ratio, shift-down rpm, shift-up rpm} of gear i;
// slots 9 and 10 (T+0x8C..0xA3) are spare in the game (zeroed at init, read by nothing but gear-indexed
// reads, which see zeros at neutral: the same for a neutral at 10).
//   Ninth ratio: the gearbox row loader sub_828A8E38 (r30 = car data +0xC48, r4 = the row) reads NumGears
//     (stored raw at 0x828A8F4C, `stw r3, 0xc(r30)`, clamped to 9 later) and CVTShiftTime (`stfs f1, 0x34(r30)`
//     at 0x828A8F90). For a raw NumGears of 10 the second hook stores the CVT column's value, the ninth ratio,
//     as a marker (EncodeNinth) in that slot (car data +0xC7C). It is read by the gearbox init and by the car data
//     builder sub_828B1560 right after the loader, which calls any value but -1.0 a CVT (car data +0x2CB0: gear 1
//     held, the ratio sliding); a third hook there (0x828B2098) answers -1.0 for a marker.
//   Gearbox init sub_82824B68 (r3 = T, r4 = car data; from sub_82824C50 and the reconfigure path
//     sub_82827AB8): fills count and ratios 0..8 from car data; the hook adds slot 9 and count 10 for a
//     marked car and puts back -1.0 (a non-CVT gearbox's) in T+0xA8. The shift rpm (sub_8281FD88, run after
//     both init paths) then fill slot 9 too: it loops to the count. The automatic shifts up on rpm alone, so for a
//     nine-speed car in the automatic a hook after that fill moves eighth's shift-up to the redline and ninth's
//     shift-down to eighth's old shift point in ninth (an overdrive ninth no longer costs top speed).
//   Car stats run (CAutomatedCarStats, sub_8282A038 copies the count to stats+0x1B0; sub_82822F28 records
//     {speed, rpm} per gear in nine 8-byte entries at +0x168, which end at the count): the count is capped
//     at 9 there.
//   Neutral tests (mid-asm hooks, fm4\config\hooks.toml): each recomputes cr6 against NeutralFor(count)
//     after the game's compare with 9 - the shift machines sub_822F6100 / sub_82823CD8, the automatic
//     sub_82302BD8, torque and engine-speed code sub_82303820 / sub_82342038 / sub_82304998, the
//     is-neutral getter sub_82306C48, the digital dash sub_82368800 (and its branch-free test at
//     0x823689AC), the HUD sub_82372EE8, the telemetry pages sub_825F9B60. The direct request (manual
//     modes) stores a neutral request (9) as neutral 10 for a nine-speed car (0x822F6350, 0x82823F24).
//
// Development build only: fm4_debug_nine_gears logs each car's gearbox at init (count, slots 9 / 10), the
// automatic's shift table once per car, any non-zero spare slot of a car with 9 or fewer slots, and the
// direct requests.
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_set>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

#include "app/dev_tools.h"
#include "game/guest_call.h"
#include "game/nine_gears_rules.h"

FM4_DEV_CVAR_BOOL(fm4_debug_nine_gears, false, "FM4",
                  "Debug: log each car's gearbox at init (count, slots 9 / 10), the automatic's shift "
                  "table once per car, a non-zero spare gear slot of any car with eight or fewer forward "
                  "gears, and the direct gear requests");

REX_EXTERN(__imp__sub_82824B68);  // gearbox init (T, car data)
REX_EXTERN(__imp__sub_8282A038);  // car stats: copy the dynamics' gear count
REX_EXTERN(__imp__sub_8281FD88);  // the gearbox's shift rpm fill (the dynamics)

namespace {

using namespace fm4::nine_gears;
using fm4::guest::Load32;
using fm4::guest::Store32;

constexpr uint32_t kCountA = 0x1238;   // A view
constexpr uint32_t kCountB = 0x8D8;    // B view
constexpr uint32_t kCountT = 0x1C;     // gearbox object T
constexpr uint32_t kTableT = 0x20;     // T: {ratio, down, up} x 12 bytes from here
constexpr uint32_t kCvtTimeT = 0xA8;   // T: CVT shift time (from car data +0xC7C)
constexpr uint32_t kCarCount = 0xC54;  // car data: count (reverse included, at most 9)
constexpr uint32_t kCarRatios = 0xC58; // car data: ratios 0..8
constexpr uint32_t kCarCvt = 0xC7C;    // car data: CVT shift time / the ninth ratio's marker
constexpr uint32_t kStatsCount = 0x1B0;

uint8_t* Base() {
  static uint8_t* const base = rex::system::kernel_state()->memory()->virtual_membase();
  return base;
}

float LoadF(const uint8_t* base, uint32_t address) {
  const uint32_t v = Load32(base, address);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}

void StoreF(uint8_t* base, uint32_t address, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  Store32(base, address, v);
}

bool Debug() { return REXCVAR_GET(fm4_debug_nine_gears); }

// A neutral test's cr6 for a nine-speed car (lt / gt / eq; the summary-overflow bit stays the compare's).
void SetNeutralBits(PPCCRRegister& cr, uint32_t gear) {
  const Bits b = NeutralCompare(gear, kNineSpeedCount);
  cr.lt = b.lt;
  cr.gt = b.gt;
  cr.eq = b.eq;
}

// The cr6 fix of a neutral test: `object + count_offset` holds the gearbox count.
inline void NeutralTest(uint32_t gear, uint32_t object, uint32_t count_offset, PPCCRRegister& cr6) {
  if (!IsNineSpeed(Load32(Base(), object + count_offset))) return;
  SetNeutralBits(cr6, gear & 0xFF);
}

// The raw NumGears of the row the loader is reading, for the CVT hook that follows in the same call.
thread_local uint32_t t_loader_dest = 0;
thread_local bool t_loader_nine = false;

// Development log: once per gearbox object / per dynamics.
std::mutex g_log_mutex;
std::unordered_set<uint32_t> g_logged_tables;
std::unordered_set<uint32_t> g_checked_slots;

bool FirstTime(std::unordered_set<uint32_t>& set, uint32_t key) {
  std::lock_guard<std::mutex> lock(g_log_mutex);
  return set.insert(key).second;
}

bool SpareSlotsZero(uint32_t table) {
  const uint8_t* base = Base();
  uint32_t nonzero = 0;
  for (uint32_t off = 0x8C; off < 0xA4; off += 4) nonzero |= Load32(base, table + off);
  return nonzero == 0;
}

void LogSpareSlots(const char* when, uint32_t table) {
  REXLOG_INFO("[nine gears] {} T={:08X} count {} slots 9 / 10 {}", when, table, Load32(Base(), table + kCountT),
              SpareSlotsZero(table) ? "zero" : "NOT ZERO");
}

// Development check while driving (A view): a car with 9 or fewer slots whose spare slots are not zero is
// logged once; every 65,536th check says how many have passed.
std::unordered_set<uint32_t> g_nonzero_reported;
std::atomic<uint32_t> g_slot_checks{0};
void CheckSpareSlots(uint32_t a) {
  const uint32_t table = a + 0x121C;
  if (Load32(Base(), table + kCountT) > kNeutral) return;
  const uint32_t n = g_slot_checks.fetch_add(1) + 1;
  if (!SpareSlotsZero(table)) {
    if (FirstTime(g_nonzero_reported, table)) LogSpareSlots("driving", table);
  } else if ((n & 0xFFFF) == 0) {
    REXLOG_INFO("[nine gears] {} spare-slot checks while driving, every slot 9 / 10 zero so far", n);
  }
}

}  // namespace

// ---- The ninth ratio's way in ----

// After `stw r3, 0xc(r30)` at 0x828A8F4C: r3 = the row's NumGears as read (raw), r30 = car data +0xC48.
void FM4NineGearsLoaderCount(PPCRegister& r3, PPCRegister& r30) {
  t_loader_dest = r30.u32;
  t_loader_nine = r3.u32 == kNineSpeedCount;
}

// Before `stfs f1, 0x34(r30)` at 0x828A8F90: f1 = the row's CVTShiftTime. A NumGears 10 row's is its ninth
// ratio: stored as the marker.
void FM4NineGearsLoaderCvt(PPCRegister& f1, PPCRegister& r30) {
  if (!t_loader_nine || t_loader_dest != r30.u32) return;
  t_loader_nine = false;
  const float ratio = float(f1.f64);
  if (!(ratio >= kMinRatio && ratio <= kMaxRatio)) {
    REXLOG_WARN("[nine gears] a NumGears 10 gearbox row without a usable ninth ratio ({}): eight forward gears",
                ratio);
    return;
  }
  f1.f64 = double(EncodeNinth(ratio));
}

// The car data builder's CVT test, after `fcmpu cr6, f13, f0` at 0x828B2098 (f13 = car data +0xC7C, f0 = -1.0;
// equal -> car data +0x2CB0 = 0, else 1 = a CVT): a marker answers as -1.0, so the nine-speed car is no CVT.
void FM4NineGearsCvtFlag(PPCRegister& f13, PPCCRRegister& cr6) {
  if (!CvtTestAsMinusOne(float(f13.f64))) return;
  cr6.lt = 0;
  cr6.gt = 0;
  cr6.eq = 1;
  cr6.un = 0;
}

// Gearbox init (r3 = T, r4 = car data). A car with the marker: count 10, slot 9's ratio, a non-CVT shift time.
REX_HOOK_RAW(sub_82824B68) {
  const uint32_t table = ctx.r3.u32;
  const uint32_t car = ctx.r4.u32;
  __imp__sub_82824B68(ctx, base);
  const float marker = LoadF(base, car + kCarCvt);
  if (Load32(base, car + kCarCount) != kNineSpeedCount - 1 || !IsNinthMarker(marker)) {
    if (Debug() && FirstTime(g_logged_tables, table)) LogSpareSlots("init", table);
    return;
  }
  const float stock_eighth = LoadF(base, car + kCarRatios + 4 * 8);
  const float tuned_eighth = LoadF(base, table + kTableT + 12 * 8);
  const float ninth = NinthRatio(tuned_eighth, stock_eighth, DecodeNinth(marker));
  StoreF(base, table + kTableT + 12 * 9, ninth);
  Store32(base, table + kCountT, kNineSpeedCount);
  StoreF(base, table + kCvtTimeT, -1.0f);
  static std::atomic<int> logged{0};
  if (logged.fetch_add(1) < 4 || Debug()) {
    REXLOG_INFO("[nine gears] gearbox T={:08X}: nine forward gears, ninth {:.4f} (stock {:.4f}, eighth {:.4f})",
                table, ninth, DecodeNinth(marker), tuned_eighth);
  }
}

// The shift points (sub_8281FD88, r3 = the dynamics; run after the gearbox init on both init paths): for a
// nine-speed car in the automatic (A+0x1230 = 0), eighth's shift-up at the redline (A+0xB24, the rpm the fill uses)
// and ninth's shift-down at eighth's old shift-up taken into ninth (NineSpeedShiftPoints).
REX_HOOK_RAW(sub_8281FD88) {
  const uint32_t a = ctx.r3.u32;
  __imp__sub_8281FD88(ctx, base);
  const uint32_t count = Load32(base, a + kCountA);
  if (!IsNineSpeed(count)) return;
  const uint32_t e8 = a + 0x121C + kTableT + 12 * 8, e9 = e8 + 12;  // {ratio, down, up}
  const ShiftPoints p = NineSpeedShiftPoints(count, Load32(base, a + 0x1230), LoadF(base, a + 0xB24),
                                             LoadF(base, e8 + 8), LoadF(base, e8), LoadF(base, e9),
                                             LoadF(base, e9 + 4));
  if (!p.change) return;
  StoreF(base, e8 + 8, p.up8);
  StoreF(base, e9 + 4, p.down9);
  if (Debug()) {
    REXLOG_INFO("[nine gears] automatic shift points: eighth up {:.0f} rpm, ninth down {:.0f} rpm", p.up8 * 9.549296f,
                p.down9 * 9.549296f);
  }
}

// Car stats run: the per-gear table holds nine entries, so the count it loops to stays at most 9.
REX_HOOK_RAW(sub_8282A038) {
  const uint32_t stats = ctx.r3.u32;
  __imp__sub_8282A038(ctx, base);
  const uint32_t count = Load32(base, stats + kStatsCount);
  if (count > kStatsSlots) Store32(base, stats + kStatsCount, StatsCount(count));
}

// ---- Neutral tests (each after the game's compare with 9) ----

// sub_822F6100, the shift machine (automatic and manual): r31 = A.
void FM4NineGearsShiftUpAllowed(PPCRegister& r11, PPCRegister& r31, PPCCRRegister& cr6) {  // 0x822F6200
  NeutralTest(r11.u32, r31.u32, kCountA, cr6);
}
void FM4NineGearsShiftUpFromNeutral(PPCRegister& r11, PPCRegister& r31, PPCCRRegister& cr6) {  // 0x822F6208
  NeutralTest(r11.u32, r31.u32, kCountA, cr6);
}
void FM4NineGearsShiftDownFromNeutral(PPCRegister& r11, PPCRegister& r31, PPCCRRegister& cr6) {  // 0x822F629C
  NeutralTest(r11.u32, r31.u32, kCountA, cr6);
}
void FM4NineGearsNeutralAtOnce(PPCRegister& r11, PPCRegister& r31, PPCCRRegister& cr6) {  // 0x822F6654
  NeutralTest(r11.u32, r31.u32, kCountA, cr6);
}

// sub_82823CD8, the same machine for manual with clutch: r31 = A.
void FM4NineGearsClutchShiftUpAllowed(PPCRegister& r11, PPCRegister& r31, PPCCRRegister& cr6) {  // 0x82823DC4
  NeutralTest(r11.u32, r31.u32, kCountA, cr6);
}
void FM4NineGearsClutchShiftUpFromNeutral(PPCRegister& r11, PPCRegister& r31, PPCCRRegister& cr6) {  // 0x82823DD0
  NeutralTest(r11.u32, r31.u32, kCountA, cr6);
}
void FM4NineGearsClutchShiftDownFromNeutral(PPCRegister& r11, PPCRegister& r31,
                                            PPCCRRegister& cr6) {  // 0x82823E68
  NeutralTest(r11.u32, r31.u32, kCountA, cr6);
}
void FM4NineGearsClutchNeutralAtOnce(PPCRegister& r11, PPCRegister& r31, PPCCRRegister& cr6) {  // 0x82824174
  NeutralTest(r11.u32, r31.u32, kCountA, cr6);
}

// sub_82302BD8, the automatic: a neutral current (r11) or target (r9) gear is pulled to gear 1. r31 = A.
void FM4NineGearsAutoCurrent(PPCRegister& r11, PPCRegister& r31, PPCCRRegister& cr6) {  // 0x82302C90
  if (Debug() && FirstTime(g_checked_slots, r31.u32)) {
    const uint8_t* base = Base();
    const uint32_t a = r31.u32;
    const uint32_t count = Load32(base, a + kCountA);
    const uint32_t settings = 0x82DFD440;  // physics settings: +0x144 auto shift-up scale, +0xA8 shift-down
    REXLOG_INFO("[nine gears] automatic A={:08X} count {} base rpm {:.0f} up scale {:.4f} down scale {:.4f}", a,
                count, LoadF(base, a + 0xB24) * 9.549296f, LoadF(base, settings + 0x144),
                LoadF(base, settings + 0xA8));
    for (uint32_t i = 0; i < count && i < kNineSpeedCount; ++i) {
      const uint32_t e = a + 0x121C + kTableT + 12 * i;
      REXLOG_INFO("[nine gears]   gear {} ratio {:.4f} down {:.0f} up {:.0f}", i, LoadF(base, e),
                  LoadF(base, e + 4) * 9.549296f, LoadF(base, e + 8) * 9.549296f);
    }
  }
  NeutralTest(r11.u32, r31.u32, kCountA, cr6);
}
void FM4NineGearsAutoTarget(PPCRegister& r9, PPCRegister& r31, PPCCRRegister& cr6) {  // 0x82302CA4
  NeutralTest(r9.u32, r31.u32, kCountA, cr6);
}

// Torque and engine-speed code: r3 = A (sub_82303820, sub_82342038), r30 = T (sub_82304998).
void FM4NineGearsTorqueAtNeutral(PPCRegister& r11, PPCRegister& r3, PPCCRRegister& cr6) {  // 0x82303834
  if (Debug()) CheckSpareSlots(r3.u32);
  NeutralTest(r11.u32, r3.u32, kCountA, cr6);
}
void FM4NineGearsTorqueAtNeutral2(PPCRegister& r10, PPCRegister& r3, PPCCRRegister& cr6) {  // 0x82342054
  NeutralTest(r10.u32, r3.u32, kCountA, cr6);
}
void FM4NineGearsEngineMatch(PPCRegister& r11, PPCRegister& r30, PPCCRRegister& cr6) {  // 0x82304A00
  NeutralTest(r11.u32, r30.u32, kCountT, cr6);
}

// The is-neutral getter sub_82306C48 (CCarDynamics slot 243): r3 = B.
void FM4NineGearsIsNeutral(PPCRegister& r11, PPCRegister& r3, PPCCRRegister& cr6) {  // 0x82306C58
  NeutralTest(r11.u32, r3.u32, kCountB, cr6);
}

// The digital dash sub_82368800: r28 = the car's dynamics (B). The gear's text (0x82368A4C) and the geared
// indicator's branch-free neutral test (after `addi r10, r11, -9` at 0x823689AC).
void FM4NineGearsDashText(PPCRegister& r11, PPCRegister& r28, PPCCRRegister& cr6) {  // 0x82368A4C
  NeutralTest(r11.u32, r28.u32, kCountB, cr6);
}
void FM4NineGearsDashIndicator(PPCRegister& r10, PPCRegister& r11, PPCRegister& r28) {  // 0x823689AC
  if (!IsNineSpeed(Load32(Base(), r28.u32 + kCountB))) return;
  r10.s64 = r11.s64 - int64_t(NeutralFor(kNineSpeedCount));  // as the `addi` with -10
}

// The HUD's gear (sub_82372EE8, r30 = B) and the telemetry pages' (sub_825F9B60, r31 = B).
void FM4NineGearsHudText(PPCRegister& r11, PPCRegister& r30, PPCCRRegister& cr6) {  // 0x82372F64
  NeutralTest(r11.u32, r30.u32, kCountB, cr6);
}
void FM4NineGearsTelemetryText(PPCRegister& r4, PPCRegister& r31, PPCCRRegister& cr6) {  // 0x825FA274
  NeutralTest(r4.u32, r31.u32, kCountB, cr6);
}

// ---- The direct request (manual modes), before `stb r11, 0x121d(r31)`: r11 = the target to store ----

namespace {
void Request(PPCRegister& r11, uint32_t a, const char* machine) {
  const uint32_t count = Load32(Base(), a + kCountA);
  if (Debug()) REXLOG_INFO("[nine gears] {} request {} (count {})", machine, r11.u32 & 0xFF, count);
  if (!IsNineSpeed(count)) return;
  const uint32_t target = RequestTarget(r11.u32 & 0xFF, count);
  if (target != (r11.u32 & 0xFF)) r11.u64 = target;
}
}  // namespace

void FM4NineGearsRequest(PPCRegister& r11, PPCRegister& r31) {  // 0x822F6350
  Request(r11, r31.u32, "shift");
}
void FM4NineGearsClutchRequest(PPCRegister& r11, PPCRegister& r31) {  // 0x82823F24
  Request(r11, r31.u32, "clutch");
}
