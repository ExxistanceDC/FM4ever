// fm4_car_detail: the cars' level of detail
// (LOD) in races (PC GRAPHICS > CAR DETAIL).
//
// How FM4 picks a car's model (default.xex 0.0.4.8, all from FM4ever's own analysis):
//   Every car has LOD0 (<car>_lod0.carbin) and LOD1-5 (<car>.carbin). The settings come from
//   media\RenderScenarios\<scenario>.xml (CDynamicRenderSettings, one CDynamicRender*Control per
//   element), read through the settings manager [0x82DC3890]: a getter per setting returns the
//   manager's Override set when its mask bit is set (manager+0x60), else the topmost settings on
//   the thread's stack that define it, else the defaults.
//   - LOD0 is streamed: the race load streams it in for every car (sub_826E0AF0 -> sub_826DD4B0,
//     CCarPresentation slot 78 LoadLOD0; the start-line showcase), and sub_826DDFD0 releases every
//     car's LOD0 at race start unless CarKeepLOD0 (ID 11, getter sub_823C2060) && !CarForceNoLOD0
//     (ID 12, sub_823C2120). Only the 1-car scenarios keep it (Global.xml: 0). While streamed in,
//     the model has its LOD0 resource at +0x16C.
//   - CarLODTransDist (ID 10, sub_822FEDA8; near 15 / far 25 / very far 50 m): sub_82302658 turns
//     a car's distance (minus its radius, over the camera's LOD scale; x 2/3 in mirrors) into LOD
//     0 / 1 / 2 / 3.
//   - CarLODThresholds (ID 7, sub_8291BC60; lod1 2 / lod2 4 / count 6): sub_82341188 ranks the
//     cars each frame - the first lod1 may reach LOD0, up to lod2 LOD1, the rest LOD2 at best;
//     with more than `count` cars both limits drop by one.
//   - CarMinWheelLOD (ID 13, sub_82953D40): 1 in races.
//   - The choice (sub_82334DB0) adds one LOD for every car the camera is not on (presentation+0x6F8
//     clear; CCarPresentationDeferred::SetCameraFocusedOnCar, sub_822E63A8); clamps to the focus /
//     non-focus min-max; turns LOD0 into LOD1 unless model+0x8E02 is set (only for the car the
//     camera is on: bit 0x08 of model+0x9448) and the model has its LOD0 mesh
//     (sub_828F99D8(model, 3) >= 0); and sub_82353800 clamps to the LODs the model has.
//   So on the Xbox 360 an opponent never reaches LOD0 in a race (LOD1 within 15 m at best), and
//   the player's car is at LOD1 in the chase cameras (measured).
//   The player's car: model+0x174 is set only for it (logged in the opening race: for no opponent)
//   - most likely its cockpit model, which only player cars load.
// Drawn at LOD0 without its LOD0 resource, a car shows only its chassis (seen with the player's car
// at a distance), so the hooks below only ever lift the game's gates for a model whose LOD0 is in
// memory (Lod0Resident). PLAYER MAX keeps LOD0 past race start and shows the player's car (cars, in
// split screen) at LOD0 at any distance, wherever the camera is; the opponents stay as on the Xbox
// 360. HIGH and MAXIMUM keep it too, lift the focus-only rules (the +1 and the +0x8E02 gate) for
// every car, and widen the distances and ranks. An opponent's LOD0 is in memory only if the race
// streamed it in - not in the opening race, which has no start-line showcase. The scenario files
// stay as they are, and DEFAULT passes everything through (the Xbox 360). Keeping LOD0 is decided
// at race start, so a changed setting fully applies from the next race; the rest applies at once.
//
// The damage sheets. LOD0 is made for DamageTexture _LOD0 (damage_lod0.xds, 2048, laid
// out as nodamage_lod0.xds), LOD1-5 for DamageTexture (damage.xds, 1024, laid out otherwise); the
// damage blend of LOD0 with the far sheet puts badges and grilles on the panels.
//   - A livery's textures: CLiverySetup slot 10 (sub_82416158: setup, car, colour index, set, mode,
//     sync) fills the set (livery+0x98+0x170; handles at +4 + 0x20 i, resource at +0x1C): +0x04
//     BaseTexture _LOD0, +0x24 BaseTexture, +0x44 DamageTexture _LOD0 (not in modes 0 and 1),
//     +0x64 DamageTexture, those whose flag byte +i is set. Slot 9 (sub_8240AA88: setup, set, mode)
//     sets the flags: mode 3 1 0 0 0; mode 4 0 1 0 1, or 1 1 1 1 for a car that keeps LOD0.
//   - In a race every livery loads in mode 4 (p 5) without LOD0 textures. The race load's LOD0
//     step (sub_826DDD30, a livery per car with p 4 = mode 3 through sub_82852258) adds the
//     close-up body sheet, which LoadLOD0 carries into the model's set (model+0x440): LOD0 gets
//     nodamage_lod0 with damage.xds. The Xbox 360 releases LOD0 at race start, so it never shows.
//   - The fix: the player's LOD0 livery also asks for DamageTexture _LOD0 (5.6 MB of guest memory
//     a car, memory tag 0x25 as every mode-3 load), so the player's car (each player's in split
//     screen) is right at LOD0. Any other car - every car without that slot (model+0x4A0) - stays
//     off LOD0 once it has damage (its damage lattice, presentation+0x13C0 +0xC, 32,000 bytes, not
//     all zeros): the choice's last step (sub_82353800) gets LOD1, the Xbox 360's race model, in
//     every view, also where the game's own focus rule or the in-car view would take LOD0.
//     The whole grid's close-up damage sheets would not fit in guest memory.
//   - A livery with vinyls (GitHub issue 32) gets no close-up damage sheet. Its set is
//     not filled by slot 10: the load step sub_828502E0 (job, installed) takes another path when
//     sub_828407F0 (its layer count, sub_8283DC08(livery, 6), over the six sections) says the
//     livery is drawn, and makes render targets for the livery renderer instead - for p 4 only
//     slot 0's ("LivPristine0-%s", 1024); "LivDamage0-%s" (slot 2) for p 5 and 6. The model's latch
//     (sub_829169D8: the LOD0 livery's slots 0 and 2 into the model's set at +0xD80) then copied
//     our flag with no resource behind it, and its readiness check read the null resource's +0x24
//     (the race load's crash, lr 0x82917104). So a flag whose sheet did not load is taken back as
//     soon as the load step returns (before the livery is queued for its render): such a car is one
//     "without the close-up damage sheet" above (LOD1 once damaged). Drawing the vinyls into a
//     close-up damage sheet would need the renderer's p 5 work for that livery. Hot Lap was not
//     affected, most likely as its 1-car scenario keeps LOD0 (CarKeepLOD0): the race load's state
//     machine then skips the LOD0 streaming step, and the car's livery loads in mode 4 as
//     1 1 1 1 (p 5, which makes "LivDamage0" too).
//
// Debug: fm4_debug_car_lod logs, every 10 s, how many car LOD choices chose each LOD.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "guest_call.h"
#include "app/dev_tools.h"

REXCVAR_DEFINE_INT32(fm4_car_detail, 0, "FM4",
                     "Cars' level of detail in races: 0 = as on the Xbox 360; 1 = player max (the "
                     "player's car at its top-detail model at any distance, the others as on the "
                     "Xbox 360); 2 = high (every car gets its top-detail model, at twice the "
                     "distance for twice as many cars); 3 = maximum (every car at its top-detail "
                     "model at any distance). High and maximum fully apply from the next race")
    .range(0, 3);
FM4_DEV_CVAR_BOOL(fm4_debug_car_lod, false, "FM4",
                  "Debug: every 10 s, log how many car LOD choices chose each level of detail")
    .debug_only();

REX_EXTERN(__imp__sub_823C2060);  // CarKeepLOD0 (manager, stack) -> bool
REX_EXTERN(__imp__sub_822FEDA8);  // CarLODTransDist (out[3] floats, manager, stack)
REX_EXTERN(__imp__sub_8291BC60);  // CarLODThresholds (out[3] ints, manager, stack)
REX_EXTERN(__imp__sub_82953D40);  // CarMinWheelLOD (manager, stack) -> int
REX_EXTERN(__imp__sub_82334DB0);  // a car's LOD choice (presentation, ?, view)
REX_EXTERN(__imp__sub_82302658);  // the distance LOD (presentation, view) -> LOD
REX_EXTERN(__imp__sub_82852258);  // a livery's texture load (livery reference, p, ?)
REX_EXTERN(__imp__sub_8240AA88);  // CLiverySetup slot 9: a texture set's flags (setup, set, mode)
REX_EXTERN(__imp__sub_82353800);  // the model's LOD (model, LOD)
REX_EXTERN(__imp__sub_828502E0);  // a livery's load step (job, installed)

namespace {

enum Level : int32_t { kDefault = 0, kPlayerMax = 1, kHigh = 2, kMaximum = 3 };

// The return address of the choice's call to the distance LOD (bl at 0x823351FC).
constexpr uint32_t kDistanceLodReturn = 0x82335200;
// The return address of the race-start release's CarKeepLOD0 call (bl at 0x826DDFF8).
constexpr uint32_t kRaceStartReleaseReturn = 0x826DDFFC;
// The return address of the race load's LOD0-livery load (bl sub_82852258 at 0x826DDDA4).
constexpr uint32_t kLod0LiveryReturn = 0x826DDDA8;
// TRefCountedObjectThreadSafe<CCarPresentationDeferred>'s vtable (the presentation it forwards to
// at +4) and TRefCountedObjectThreadSafe<Presentation_Unified::CCarPresentation>'s (the object the
// LOD choice gets).
constexpr uint32_t kDeferredPresentationVtable = 0x820074C4;
constexpr uint32_t kPresentationVtable = 0x82007B6C;

// The return address of the choice's call to the model's LOD (bl sub_82353800 at 0x8233539C).
constexpr uint32_t kChoiceSetLodReturn = 0x823353A0;

// The texture set whose flags get the close-up damage sheet (the player's LOD0 livery, being loaded
// on this thread), and whether slot 9 set its flag.
thread_local uint32_t t_close_damage_set = 0;
thread_local bool t_close_damage_flagged = false;
// The model the LOD choice running on this thread keeps off LOD0 (damaged, no close-up damage
// sheet).
thread_local uint32_t t_lod1_model = 0;

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

void Store32(uint8_t* base, uint32_t address, uint32_t value) {
  value = __builtin_bswap32(value);
  std::memcpy(base + address, &value, 4);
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
  Store32(base, address, bits);
}

Level CurrentLevel() {
  const auto level = Level(std::clamp(REXCVAR_GET(fm4_car_detail), 0, 3));
  static std::atomic<int32_t> logged{kDefault};
  if (logged.exchange(level) != level) {
    static constexpr const char* kNames[] = {"default (Xbox 360)", "player max", "high", "maximum"};
    REXLOG_INFO("[car-detail] {}", kNames[level]);
  }
  return level;
}

// The player's car: the only model with +0x174 (see the top).
bool IsPlayerCar(const uint8_t* base, uint32_t model) {
  return model && Load32(base, model + 0x174) != 0;
}

// Whether the model's LOD0 is in memory: the resource at +0x16C, present with a status (+0x1E0)
// >= 0. LOD0 is streamed in and out; drawn without it, a car shows only its chassis (seen with the
// player's car at a distance).
bool Lod0Resident(const uint8_t* base, uint32_t model) {
  const uint32_t resource = model ? Load32(base, model + 0x16C) : 0;
  return resource && int32_t(Load32(base, resource + 0x1E0)) >= 0;
}

// The presentation of a race-load entry's owner: sub_826DD4B0 gets the owner's (its interface at
// +4, slot 2) CCarPresentationDeferred, which forwards to the presentation; 0 for anything else.
uint32_t CarPresentationOf(PPCContext& ctx, uint8_t* base, uint32_t owner) {
  fm4::guest::Guest g(ctx, base);
  const uint32_t deferred = g.CallVirtual(owner + 4, 8, {owner + 4});
  if (!deferred || Load32(base, deferred) != kDeferredPresentationVtable) return 0;
  const uint32_t presentation = Load32(base, deferred + 4);
  return presentation && Load32(base, presentation) == kPresentationVtable ? presentation : 0;
}

// Whether a car may take LOD0 whatever the camera follows: every car at HIGH and MAXIMUM, the
// player's at PLAYER MAX.
bool LiftFocusRules(const uint8_t* base, uint32_t model, Level level) {
  return level >= kHigh || (level == kPlayerMax && IsPlayerCar(base, model));
}

// Whether the model's texture set (its copy at +0x440, four handles at +4 + 0x20 i, each with its
// resource at +0x1C) holds the close-up damage sheet, DamageTexture _LOD0 (slot 2).
bool HasCloseDamageSheet(const uint8_t* base, uint32_t model) {
  return Load32(base, model + 0x440 + 0x44 + 0x1C) != 0;
}

// Whether the car has any damage: its damage lattice (presentation+0x13C0, the 32,000-byte buffer
// at +0xC; 10 x 10 x 10 cells of two float4, the car vertex shader's vertex fetch 94) is not all
// zeros. CarPresentation ResetDamage (slot 14, sub_8294F038 -> sub_828F7738) fills it with 0 and
// ApplyDamage (slot 25, sub_822AA470 -> sub_822BF728) writes it.
bool Damaged(const uint8_t* base, uint32_t presentation) {
  constexpr uint32_t kLatticeBytes = 32000;
  const uint32_t lattice = Load32(base, presentation + 0x13C0 + 0xC);
  if (!lattice) return false;
  const uint8_t* p = base + lattice;
  for (uint32_t i = 0; i < kLatticeBytes; i += 8) {
    uint64_t v;
    std::memcpy(&v, p + i, 8);
    if (v) return true;
  }
  return false;
}

// Debug counts: car LOD choices per chosen LOD, for the player's car and for the others.
std::atomic<uint64_t> g_player_counts[6];
std::atomic<uint64_t> g_other_counts[6];
std::atomic<uint64_t> g_lod0_without_data{0};  // LOD0 chosen while it is not in memory
std::atomic<uint64_t> g_far_damage{0};  // choices kept off LOD0: damaged, no close-up damage sheet
std::atomic<int64_t> g_next_report{0};

std::string Shares(std::atomic<uint64_t> (&counts)[6]) {
  uint64_t c[6], total = 0;
  for (int i = 0; i < 6; ++i) total += c[i] = counts[i].exchange(0);
  if (!total) return "none";
  return fmt::format("{} choices, LOD0 {}%, LOD1 {}%, LOD2 {}%, LOD3 {}%, LOD4-5 {}%", total,
                     c[0] * 100 / total, c[1] * 100 / total, c[2] * 100 / total, c[3] * 100 / total,
                     (c[4] + c[5]) * 100 / total);
}

void CountLod(const uint8_t* base, uint32_t model) {
  const uint32_t lod = std::min<uint32_t>(Load32(base, model + 0xB50), 5);
  (IsPlayerCar(base, model) ? g_player_counts : g_other_counts)[lod].fetch_add(
      1, std::memory_order_relaxed);
  if (lod == 0 && !Lod0Resident(base, model)) g_lod0_without_data.fetch_add(1, std::memory_order_relaxed);
  const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                          std::chrono::steady_clock::now().time_since_epoch())
                          .count();
  int64_t next = g_next_report.load(std::memory_order_relaxed);
  if (now < next || !g_next_report.compare_exchange_strong(next, now + 10)) return;
  if (next == 0) return;  // the first call only starts the clock
  const std::string player = Shares(g_player_counts), others = Shares(g_other_counts);
  REXLOG_INFO("[car-detail] last 10 s (fm4_car_detail {}): player's car {}; other cars {}; LOD0 "
              "without its data in memory: {}; kept at LOD1 for damage without the close-up damage "
              "sheet: {}",
              REXCVAR_GET(fm4_car_detail), player, others, g_lod0_without_data.exchange(0),
              g_far_damage.exchange(0));
}
}  // namespace

// CarKeepLOD0, for the race-start release only (sub_826DDFD0, which releases every car's LOD0
// unless keep && !force; CarForceNoLOD0 still wins). PLAYER MAX, HIGH and MAXIMUM keep it, so the
// LOD0 the race load streamed in for the start-line showcase stays: without it the player's car
// is at LOD1 in the chase cameras (measured). The other readers - the race load's state machine
// sub_822ACEA8, which with keep skips a step that streams LOD0 for every car, the file choice
// sub_8240AA88 and car creation sub_823D4C40 - see the scenario's value.
REX_HOOK_RAW(sub_823C2060) {
  const bool race_start_release = ctx.lr == kRaceStartReleaseReturn;
  __imp__sub_823C2060(ctx, base);
  if (race_start_release && CurrentLevel() >= kPlayerMax) ctx.r3.u64 = 1;
}

// CarLODTransDist: near / far / very far, x 2 (HIGH) or out of reach (MAXIMUM).
REX_HOOK_RAW(sub_822FEDA8) {
  const uint32_t out = ctx.r3.u32;
  __imp__sub_822FEDA8(ctx, base);
  const Level level = CurrentLevel();
  if (level < kHigh) return;
  const float scale = level == kHigh ? 2.0f : 1000.0f;
  for (uint32_t i = 0; i < 3; ++i) {
    StoreFloat(base, out + 4 * i, LoadFloat(base, out + 4 * i) * scale);
  }
}

// CarLODThresholds: how many cars may reach LOD0 / LOD1, and the field size above which both drop
// by one; x 2 (HIGH) or every car (MAXIMUM).
REX_HOOK_RAW(sub_8291BC60) {
  const uint32_t out = ctx.r3.u32;
  __imp__sub_8291BC60(ctx, base);
  const Level level = CurrentLevel();
  if (level < kHigh) return;
  for (uint32_t i = 0; i < 3; ++i) {
    const uint32_t value = Load32(base, out + 4 * i);
    Store32(base, out + 4 * i, level == kHigh ? std::min<uint32_t>(value * 2, 64) : 64);
  }
}

// CarMinWheelLOD: MAXIMUM lets the wheels reach LOD0 too.
REX_HOOK_RAW(sub_82953D40) {
  __imp__sub_82953D40(ctx, base);
  if (CurrentLevel() == kMaximum) ctx.r3.u64 = 0;
}

// The LOD choice (presentation, ?, view): sets model+0x8E02 for the call (every car at HIGH and
// MAXIMUM, the player's at PLAYER MAX) when the model's LOD0 is in memory, so the car may take
// LOD0 whatever the camera follows. A damaged car without the close-up damage sheet is marked for
// the call instead, so the choice's last step gives it LOD1 (below; see the top).
REX_HOOK_RAW(sub_82334DB0) {
  const uint32_t presentation = ctx.r3.u32;
  const uint32_t model = Load32(base, presentation + 0x1588);
  const uint8_t lod0_flag = model ? base[model + 0x8E02] : 1;
  const Level level = CurrentLevel();
  const bool resident = level != kDefault && Lod0Resident(base, model);
  const bool far_damage =
      resident && !HasCloseDamageSheet(base, model) && Damaged(base, presentation);
  const bool lift = !far_damage && !lod0_flag && LiftFocusRules(base, model, level) && resident;
  if (lift) base[model + 0x8E02] = 1;
  t_lod1_model = far_damage ? model : 0;
  __imp__sub_82334DB0(ctx, base);
  t_lod1_model = 0;
  if (lift) base[model + 0x8E02] = lod0_flag;
  if (model && REXCVAR_GET(fm4_debug_car_lod)) CountLod(base, model);
}

// The model's LOD (model, LOD): model+0xB50 = the LOD clamped to the model's range (+0xB54 /
// +0xB58). From the choice (its last step, also after the in-car view's direct LOD0, which skips
// the +0x8E02 gate), LOD0 becomes LOD1 for the car marked above.
REX_HOOK_RAW(sub_82353800) {
  const bool lod1 = ctx.lr == kChoiceSetLodReturn && ctx.r3.u32 == t_lod1_model && t_lod1_model &&
                    int32_t(ctx.r4.u32) <= 0;
  if (lod1) {
    ctx.r4.u64 = 1;
    g_far_damage.fetch_add(1, std::memory_order_relaxed);
  }
  __imp__sub_82353800(ctx, base);
}

// The distance LOD (presentation, view) -> LOD, max(distance rule, the view's rank minimum). Called
// from the choice, which then adds one for a car the camera is not on (a returned -1 becomes LOD0):
// - HIGH and MAXIMUM return one less for those, so every car follows the same rule;
// - PLAYER MAX returns LOD0 for the player's car at any distance (-1 when the camera is not on it).
REX_HOOK_RAW(sub_82302658) {
  const uint32_t presentation = ctx.r3.u32;
  const bool from_choice = ctx.lr == kDistanceLodReturn;
  __imp__sub_82302658(ctx, base);
  if (!from_choice) return;
  const Level level = CurrentLevel();
  const bool not_focused = base[presentation + 0x6F8] == 0;
  if (level >= kHigh) {
    if (not_focused) ctx.r3.s64 = int64_t(int32_t(ctx.r3.u32)) - 1;
  } else if (level == kPlayerMax && IsPlayerCar(base, Load32(base, presentation + 0x1588))) {
    ctx.r3.s64 = not_focused ? -1 : 0;
  }
}

// The race load's LOD0 liveries (sub_826DDD30, one per entry of the load's list at +0x180; the
// entry is a livery reference, livery at +0x1C, owner at +0x20): sub_82852258(entry, p 4, ?)
// loads the livery's textures into its set (livery+0x98+0x170) synchronously. For the player's car
// at PLAYER MAX, HIGH and MAXIMUM the set's flags get the close-up damage sheet too (slot 9, below);
// a livery with vinyls gets none, and its flag is taken back (sub_828502E0, below).
REX_HOOK_RAW(sub_82852258) {
  const uint32_t entry = ctx.r3.u32;
  uint32_t set = 0, presentation = 0;
  if (ctx.lr == kLod0LiveryReturn && CurrentLevel() != kDefault) {
    const uint32_t owner = Load32(base, entry + 0x20);
    const uint32_t livery = Load32(base, entry + 0x1C);
    if (owner && livery) {
      presentation = CarPresentationOf(ctx, base, owner);
      if (presentation && IsPlayerCar(base, Load32(base, presentation + 0x1588))) {
        set = livery + 0x98 + 0x170;
      }
    }
  }
  t_close_damage_set = set;
  t_close_damage_flagged = false;
  __imp__sub_82852258(ctx, base);
  t_close_damage_set = 0;
  t_close_damage_flagged = false;
  if (set) {
    REXLOG_INFO("[car-detail] the player's car (car {}): close-up damage sheet {}",
                Load32(base, set - 0x170 + 0x10),
                Load32(base, set + 0x44 + 0x1C) ? "loaded"
                : base[set + 2] ? "not loaded" : "not loaded (left out, e.g. a livery with vinyls)");
  }
}

// CLiverySetup slot 9, the set's flags for a texture mode (setup, set, mode): mode 3 (the LOD0
// liveries, p 4) asks for BaseTexture _LOD0 only. For the set marked above it asks for
// DamageTexture _LOD0 as well (byte +2), which the load (slot 10) takes in mode 3, as mode 4 does
// for a car that keeps LOD0.
REX_HOOK_RAW(sub_8240AA88) {
  const uint32_t set = ctx.r4.u32, mode = ctx.r5.u32;
  __imp__sub_8240AA88(ctx, base);
  if (set && set == t_close_damage_set && mode == 3 && base[set] && !base[set + 2]) {
    base[set + 2] = 1;
    t_close_damage_flagged = true;
  }
}

// The livery's load step (job, installed; called by sub_82852258 after slot 9): slot 10 fills the
// set from the colour's textures, or, for a livery with vinyls, render targets are made for the
// livery renderer (see the top). If the set marked above came back without its close-up damage
// sheet, the flag set by slot 9 is taken back here, before the livery is queued for its render or
// handed to the model, so no reader finds the slot flagged without a resource.
REX_HOOK_RAW(sub_828502E0) {
  const uint32_t set = ctx.r3.u32 + 0x170;
  __imp__sub_828502E0(ctx, base);
  if (t_close_damage_flagged && set == t_close_damage_set && !Load32(base, set + 0x44 + 0x1C)) {
    base[set + 2] = 0;
    t_close_damage_flagged = false;
  }
}
