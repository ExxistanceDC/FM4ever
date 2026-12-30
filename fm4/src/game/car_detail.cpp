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
//     every view of its outside, also where the game's own focus rule would take LOD0.
//     The whole grid's close-up damage sheets would not fit in guest memory.
//   - The view from inside the car (cockpit and driver view: view+0x218 and view+0x24D bit 0x02) is left to
//     the game, which takes LOD0 (GitHub issue 217): the cockpit's model, <car>_cockpit.carbin,
//     is LOD0 only, and LOD1's cabin is a black outline for looking in from outside, with no gauges, pillars
//     or mirror glass. A car's playback (sub_82312F60) leaves the body and bumpers (list 0) out of that
//     view; the hood, mirrors and cage (list 0x12) come from the cockpit's model and take the far damage
//     sheet, as on the Xbox 360, whose race cars have no other.
//   - A livery with vinyls (GitHub issue 32) gets no close-up damage sheet. Its set is
//     not filled by slot 10: the load step sub_828502E0 (job, installed) takes another path when
//     sub_828407F0 (its layer count, sub_8283DC08(livery, 6), over the six sections) says the
//     livery is drawn, and makes render targets for the livery renderer instead - for p 4 only
//     slot 0's ("LivPristine0-%s", 1024); "LivDamage0-%s" (slot 2) for p 5 and 6. The model's latch
//     (sub_829169D8: the LOD0 livery's slots 0 and 2 into the model's set at +0xD80) then copied
//     our flag with no resource behind it, and its readiness check read the null resource's +0x24
//     (the race load's crash, lr 0x82917104). So a flag whose sheet did not load is taken back as
//     soon as the load step returns (before the livery is queued for its render): such a car is one
//     "without the close-up damage sheet" above (LOD1 once damaged). Hot Lap was not
//     affected, most likely as its 1-car scenario keeps LOD0 (CarKeepLOD0): the race load's state
//     machine then skips the LOD0 streaming step, and the car's livery loads in mode 4 as
//     1 1 1 1 (p 5, which makes "LivDamage0" too).
//   - The vinyls' own close-up damage sheet (GitHub issue 217). The game's p 6 is p 4 with that sheet: its load
//     step makes "LivPristine0" and "LivDamage0" at 1024 (4 MB each). So the player's livery with vinyls runs
//     the load step as p 6, and as p 4 again after it. The rest goes by the set's flags, the same for 4 and 6:
//     the job (sub_828513A0) takes the four slots in turn (+0x1FC = 9 ... 0xC), and for a flagged one loads the
//     colour's factory sheet (sub_828482F0 -> slot 10), waits for it (sub_82848420), has the vinyls drawn over it
//     into the slot's texture, and lets the factory sheet go. The race load goes on once the job is done (+0x1FC =
//     0x10, sub_826D9440), and LoadLOD0 gives the set to the model, whose textures are counted references, as
//     slot 0's: the sheet goes when they do.
//     What can fail, and what then happens (the car is one "without the close-up damage sheet", as before):
//       no room in the car heaps (RoomForDrawnSheet) or damage textures off: the load step runs as p 4;
//       the sheet's texture not made: its flag is taken back, as for any (below);
//       it or the factory sheet failed to load, or did not come in time: the game would wait for ever; the slot is
//       emptied and its flag taken back while the job waits (sub_82848420, below), before anything else sees it.
//
// The cabin's light (GitHub issues 218 and 238). A track's settings have two factors for the cabin materials only,
// CockpitDirectionalScalar and CockpitHemisphericalScalar (read by sub_828D7240): 5 on the sun and 8 on the sky light in
// races, 1 and 3 in the garage. The LOD choice's function copies them into every view it draws a car into (view+0x190 /
// +0x194, stored at 0x82335550) and then calls the car's playback (sub_82312F60), which uploads them (sub_82316018, pixel
// constant c69) before any of the car's cabin is drawn. Seen from outside, LOD0's cabin came out near white with light
// seats, 2.5 times as bright in the sun as the same color on the body. So above DEFAULT a view from outside gets at
// most the garage's two for the length of the playback (CabinLightScope, round it in game\car_shadow.cpp). The views from
// inside keep the track's: the cockpit and driver views, the countdown's shot in the car (IsInCockpit in
// 321Cams.xml) and photo mode's free camera in the cabin all set view+0x218. The driver's hands are drawn before the
// playback, with an upload of their own.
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
#include "game/car_detail.h"
#include "game/car_detail_rules.h"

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
REX_EXTERN(__imp__sub_82848420);  // whether the factory sheet of a livery job's slot is there (job)
REX_EXTERN(__imp__sub_82850288);  // a job's livery, a new reference (out, job)
REX_EXTERN(__imp__sub_82479318);  // another reference (out, reference)
REX_EXTERN(__imp__sub_828407F0);  // whether a livery is drawn: it has vinyls (reference, let go; p)
REX_EXTERN(__imp__sub_828F9D20);  // a texture handle takes another resource (handle, resource or 0)
REX_EXTERN(__imp__sub_822DC350);  // the thread's memory tag for a scope (scope, tag)
REX_EXTERN(__imp__sub_822DC3A8);  // the heaps
REX_EXTERN(__imp__sub_822DC208);  // the thread's memory tag (heaps, tag)

namespace {

using namespace fm4::car_detail;

// The view's cabin light, floats: the factors on the sun and on the sky light.
constexpr uint32_t kViewCabinSun = 0x190, kViewCabinSky = 0x194;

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
thread_local bool t_close_damage_drawn = false;  // it is the livery renderer's to draw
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

// The guest memory free in a heap category's GPU heap (game\guest_memory.cpp), 0 while it is not in use.
uint64_t FreeIn(const uint8_t* base, uint32_t category) {
  const uint32_t entry = 0x82D9B910 + category * 0x22C, heap = entry + 0x11C;
  if (!base[entry + 0x228]) return 0;
  const uint32_t size = Load32(base, heap + 0x28), used = Load32(base, heap + 0x34);
  return size > used ? size - used : 0;
}
constexpr uint32_t kFixedHeap = 2, kNuiHeap = 3, kCompressedHeap = 5;

// A livery job: its step (9 to 0xC, one for each slot of a set), its p, and its sets: the factory sheets' and the livery's
// own. Slot 2 is the close-up damage sheet.
constexpr uint32_t kJobStep = 0x1FC, kJobP = 0x200, kJobFactorySet = 0x60, kJobSet = 0x170;
constexpr uint32_t kSlot2 = 0x44, kSlot2Flag = 2, kStepSlot2 = 0xB;
constexpr uint32_t kRaceCloseP = 4, kCloseWithDamageP = 6, kCloseTag = 0x25;

Texture TextureIn(const uint8_t* base, uint32_t handle) {
  const uint32_t resource = Load32(base, handle + 0x1C);
  if (!resource) return {};
  return {true, Load32(base, resource + 0x24), Load32(base, resource + 0x28)};
}

// Whether a job's livery is drawn, asked as the load step itself asks a moment later, under its memory tag.
bool HasVinyls(PPCContext& ctx, uint8_t* base, uint32_t job) {
  fm4::guest::Guest g(ctx, base);
  const uint32_t scope = g.Alloc(8), livery = g.Alloc(4), again = g.Alloc(4);
  g.Call(__imp__sub_822DC350, {scope, kCloseTag});
  g.Call(__imp__sub_82850288, {livery, job});
  g.Call(__imp__sub_82479318, {again, livery});
  const bool drawn = (g.Call(__imp__sub_828407F0, {again, Load32(base, job + kJobP)}) & 0xFF) != 0;
  if (const uint32_t object = Load32(base, livery)) g.CallVirtual(object, 8, {object});
  if (const uint32_t tag = Load32(base, scope + 4); tag != 6) {
    g.Call(__imp__sub_822DC208, {g.Call(__imp__sub_822DC3A8, {}), tag});
  }
  return drawn;
}

// The close-up damage sheet of a job given up: its texture and the factory sheet let go, no slot flagged.
void DropSheet(PPCContext& ctx, uint8_t* base, uint32_t job) {
  fm4::guest::Guest g(ctx, base);
  for (const uint32_t set : {job + kJobSet, job + kJobFactorySet}) {
    base[set + kSlot2Flag] = 0;
    g.Call(__imp__sub_828F9D20, {set + kSlot2, 0});
  }
}

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// Debug counts: car LOD choices per chosen LOD, for the player's car and for the others.
std::atomic<uint64_t> g_player_counts[6];
std::atomic<uint64_t> g_other_counts[6];
std::atomic<uint64_t> g_lod0_without_data{0};  // LOD0 chosen while it is not in memory
std::atomic<uint64_t> g_far_damage{0};  // choices kept off LOD0: damaged, no close-up damage sheet
std::atomic<uint64_t> g_cabin_lowered{0}, g_cabin_inside{0};  // playbacks with the garage's cabin light; from inside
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
              "sheet: {}; cabin light lowered {} times, left alone for a view from inside {} times",
              REXCVAR_GET(fm4_car_detail), player, others, g_lod0_without_data.exchange(0),
              g_far_damage.exchange(0), g_cabin_lowered.exchange(0), g_cabin_inside.exchange(0));
}
}  // namespace

namespace fm4::car_detail {

CabinLightScope::CabinLightScope(uint8_t* base, uint32_t view) {
  const Level level = CurrentLevel();
  if (level == kDefault || !view) return;
  const bool inside = InsideThisCar(base[view + kViewInCockpit], base[view + kViewFlags]);
  if (inside) g_cabin_inside.fetch_add(1, std::memory_order_relaxed);
  const CabinLight track{LoadFloat(base, view + kViewCabinSun), LoadFloat(base, view + kViewCabinSky)};
  const CabinLight light = CabinLightFor(level, inside, track);
  if (light.sun == track.sun && light.sky == track.sky) return;
  base_ = base;
  view_ = view;
  sun_ = Load32(base, view + kViewCabinSun);
  sky_ = Load32(base, view + kViewCabinSky);
  StoreFloat(base, view + kViewCabinSun, light.sun);
  StoreFloat(base, view + kViewCabinSky, light.sky);
  g_cabin_lowered.fetch_add(1, std::memory_order_relaxed);
}

CabinLightScope::~CabinLightScope() {
  if (!base_) return;
  Store32(base_, view_ + kViewCabinSun, sun_);
  Store32(base_, view_ + kViewCabinSky, sky_);
}

}  // namespace fm4::car_detail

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
// the call instead, so the choice's last step gives it LOD1 (below; see the top), except in the view
// from inside it, which needs LOD0 for the cockpit.
REX_HOOK_RAW(sub_82334DB0) {
  const uint32_t presentation = ctx.r3.u32, view = ctx.r5.u32;
  const uint32_t model = Load32(base, presentation + 0x1588);
  const uint8_t lod0_flag = model ? base[model + 0x8E02] : 1;
  Step step = Step::kGame;
  if (const Level level = CurrentLevel(); level != kDefault && Lod0Resident(base, model)) {
    step = StepFor({level, true, lod0_flag != 0, IsPlayerCar(base, model), HasCloseDamageSheet(base, model),
                    InsideThisCar(base[view + kViewInCockpit], base[view + kViewFlags])},
                   [&] { return Damaged(base, presentation); });
  }
  const bool lift = step == Step::kLift;
  if (lift) base[model + 0x8E02] = 1;
  t_lod1_model = step == Step::kFarther ? model : 0;
  __imp__sub_82334DB0(ctx, base);
  t_lod1_model = 0;
  if (lift) base[model + 0x8E02] = lod0_flag;
  if (model && REXCVAR_GET(fm4_debug_car_lod)) CountLod(base, model);
}

// The model's LOD (model, LOD): model+0xB50 = the LOD clamped to the model's range (+0xB54 /
// +0xB58). From the choice (its last step), LOD0 becomes LOD1 for the car marked above.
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
// a livery with vinyls has it drawn (sub_828502E0, below).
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
  t_close_damage_drawn = false;
  __imp__sub_82852258(ctx, base);
  const bool drawn = t_close_damage_drawn;
  t_close_damage_set = 0;
  t_close_damage_flagged = false;
  if (set) {
    REXLOG_INFO("[car-detail] the player's car (car {}): close-up damage sheet {}",
                Load32(base, set - 0x170 + 0x10),
                Load32(base, set + 0x44 + 0x1C) ? (drawn ? "to be drawn with the car's vinyls" : "loaded")
                : base[set + 2] ? "not loaded" : "not loaded (left out)");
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
// livery renderer (see the top): for the set marked above the close-up damage sheet's too, as p 6 makes
// it, when it fits. If the set marked above came back without its close-up damage
// sheet, the flag set by slot 9 is taken back here, before the livery is queued for its render or
// handed to the model, so no reader finds the slot flagged without a resource.
REX_HOOK_RAW(sub_828502E0) {
  const uint32_t job = ctx.r3.u32, set = job + kJobSet;
  const bool marked = t_close_damage_flagged && set == t_close_damage_set;
  bool draw = false;
  if (marked && (ctx.r4.u32 & 0xFF) && Load32(base, job + kJobP) == kRaceCloseP && HasVinyls(ctx, base, job)) {
    const uint64_t own = FreeIn(base, kCompressedHeap), shared = FreeIn(base, kNuiHeap) + FreeIn(base, kFixedHeap);
    draw = RoomForDrawnSheet(own, shared);
    REXLOG_INFO("[car-detail] the player's car has vinyls: car memory free {:.1f} + {:.1f} MB, a close-up damage sheet {}",
                double(own) / 1048576.0, double(shared) / 1048576.0, draw ? "fits" : "does not fit");
  }
  if (draw) Store32(base, job + kJobP, kCloseWithDamageP);
  __imp__sub_828502E0(ctx, base);
  if (draw) Store32(base, job + kJobP, kRaceCloseP);
  if (!marked) return;
  if (!Load32(base, set + kSlot2 + 0x1C)) {
    base[set + kSlot2Flag] = 0;
    t_close_damage_flagged = false;
  } else {
    t_close_damage_drawn = draw;
  }
}

// Whether a livery job may go on to draw the vinyls into the slot it is at (job): the slot's factory sheet is there. The
// race's close-up livery has a slot 2 only from the hook above; it is given up rather than waited for for ever.
REX_HOOK_RAW(sub_82848420) {
  const uint32_t job = ctx.r3.u32;
  __imp__sub_82848420(ctx, base);
  if (Load32(base, job + kJobStep) != kStepSlot2 || Load32(base, job + kJobP) != kRaceCloseP ||
      !base[job + kJobSet + kSlot2Flag]) {
    return;
  }
  static std::atomic<uint32_t> waiting_job{0};
  static std::atomic<int64_t> waiting_since{0};
  const int64_t now = NowMs();
  if (waiting_job.exchange(job) != job) waiting_since = now;
  const Texture factory = TextureIn(base, job + kJobFactorySet + kSlot2), drawn = TextureIn(base, job + kJobSet + kSlot2);
  const Wait wait = SheetWait(factory, drawn, now - waiting_since);
  if (wait == Wait::kWait) {
    ctx.r3.u64 = 0;
    return;
  }
  waiting_job = 0;
  if (wait == Wait::kGiveUp) {
    REXLOG_WARN("[car-detail] the player's car: its close-up damage sheet is left out (factory sheet {} {}/{}, its own {} "
                "{}/{}, waited {} ms)", factory.there, factory.state, factory.asked, drawn.there, drawn.state, drawn.asked,
                now - waiting_since);
    DropSheet(ctx, base, job);
  } else {
    REXLOG_INFO("[car-detail] the player's car: its close-up damage sheet is drawn with its vinyls");
  }
  ctx.r3.u64 = 1;
}
