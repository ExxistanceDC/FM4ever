// DualSense trigger effects and shift light. CONTROLLER > DUALSENSE THROTTLE, THROTTLE
// FEEL, BRAKE, ABS PULSE and LIGHT EFFECTS (all off by default): with a
// DualSense in use and the player driving, R2 has a light, steady weight (with ROAD FEEL a faint
// vibration from the finger on while a wheel runs over a kerb or rough ground), L2 is free for most of
// its pull and firms at the end, vibrating gently under the finger while ABS acts (with the ABS
// assist off, buzzing when a wheel locks), and the light bar is green, then orange near the redline, then red flashing at it
// (app\dualsense_feel.h). Anywhere else
// (menus, pause, replays, another controller) the pad is as the driver leaves it: free triggers and
// the player-number colour (SDK patch 94 keeps that right; it was the "player 2" red of the report).
// CONTROLLER > TRIGGER RUMBLE (off by default): with an Xbox One / Series pad in use whose
// connection reaches its trigger motors, the same values drive them (app\impulse_feel.h): the brake
// trigger pulses while ABS acts and buzzes for a locked wheel with ABS off, the throttle trigger
// buzzes with wheelspin and pulses while traction control acts; at rest anywhere else, with the
// window in the background, and with the pads' rumble off (the SDK's vibration setting).
//
// Read-only taps: the car's update (CCar::Update) is hooked only to read the player car's values
// after it ran, on the game's own thread while the car is alive; a thread of FM4ever's turns them into
// effects every 10 ms and sends them (the SDK sends a state only when it changes). Nothing of the
// game's is written and its timing is untouched. A replay runs no car updates (it draws and sounds
// its cars from its recording), so nothing is sent there by construction; pause stops them too.
//
// Guest pieces (default.xex 0.0.4.8, FM4ever's own analysis; "seen" = the dev log of the opening race,
// fm4_debug_dualsense, the player's car standing and an AI car driving the lap):
//   [0x82DC3830] the game (CForza); +4 its play state (0 in the menus; +0xC paused, the byte
//     sub_823EE138 sets from sub_82406580's state); play state +4 the race, whose cars are the
//     vector at +0x68 (begin, end; sub_82389F58 returns race + 0x68, walked by sub_82406580 and the
//     camera's car boxes sub_826873A8).
//   [0x82DC3828] +0x10 the game mode (24 while a replay plays; game\benchmark.cpp; 9 in the race).
//   CCar (the vector's entries): sub_82344178 its update (r3 = car, f1 = dt; called per car from
//     sub_826E2B20); +8 bit 0x200 out of the race (sub_82366318 on car + 4); +0x2D90 who drives it
//     (sub_822C7050 tests for 0 or 1; set from +0x327C in sub_823E4288): seen 0 for the player's
//     car, 1 for the AI's, 2 for every car of a replay; +0x2D50 its dynamics.
//   The dynamics (TRefCountedObject<CCarDynamics>, vtable 0x820080B4 - seen; its getters are
//   CCarDynamics' own, vtable 0x820D0B5C), read as the getters read them (the digital dash
//   sub_82368800 and the car audio's state, sub_8233ADB0, call them):
//     +0x144 engine speed (rad/s) and +0x1C8 the most it can reach - slot +0x158 (sub_823765B0)
//       returns the smaller, which the audio turns into rpm with x 9.549296 (60 / 2 pi); seen: idle
//       703-800 rpm, 10000 the most for the player's car (it revved to 9240 at the start line);
//     +0x1C4 the redline speed - slot +0x15C (sub_8281B788); the dash's shift lights are
//       engine / (0.9 x redline) (0x8236964C-0x82369688); seen 9000 rpm for the player's Ferrari,
//       7000 for the AI car, which shifted at 6400-6800;
//     +0xE90 throttle - slot +0x488 (sub_82365A70), the audio's "Throttle"; seen 0-1;
//     +0xE94 brake - slot +0x48C (sub_822C6AA0); seen 0-0.5 where the AI car braked, the tyres
//       slipping backwards at the same moments;
//     +0x8BC the gear - slot +0xAC (sub_822DD1D8), a byte the audio state carries as an int; seen
//       1-5, stepping with each rpm drop;
//     +0xBAC and +0xCB8 ABS - slot +0x2FC (sub_823A1C38): both non-zero lights the dash's ABS
//       cockpit light (0x823695C8-0x823695E4); seen +0xCB8 = 1 throughout (the assist on) and
//       +0xBAC set briefly under the AI car's hardest braking (slips -0.4 to -0.55) - one sample in
//       a lap of hard stops with slips of -0.2 to -0.6, so it is seldom set when the car's update
//       ends; the pulse therefore also counts a backward slip past fm4_dualsense_abs_slip with the
//       assist on as ABS acting (plain braking seen up to about -0.15, the AI car's
//       opening race: the flag in 2 of 36 braking samples, slip past 0.2 in 22, all the hard stops);
//     +0x8C0 the gearbox's input speed (slot +0x34C, sub_822CA158), below 0 when reversing;
//     per tyre t (0-3) at + t x 0x420: +0x10C0 the slip ratio - slot +0x26C (sub_8234F078), which
//       the audio clamps to +-5 and negates when reversing; seen +0.5 on the driven rear tyres at
//       the AI car's launch, 0.05-0.2 under full throttle, down to -0.6 braking;
//     per tyre, the ground under it: slot +0x22C (sub_82340B20) returns the contact at
//       +0xFF0 while the byte at +0x11EC is set (else null); the car audio's state (sub_8233ADB0)
//       keeps that contact's byte +1 per tyre (-1 without one), and the stuck-car check
//       (sub_82349A78) hands the same byte to sub_822E62D8, which indexes 336-byte surface records
//       and tests one flag of each - so +0xFF1 is the tyre's surface type. The types are
//       Media\physics\surfaceTypes.xml's SurfaceTypes in order (0 Asphalt, 2 Grass, 6 RumbleStrip,
//       ...; app\dualsense_feel.cpp TextureOf). Seen (the AI car's opening race): 0 on
//       the road, 20 (AsphaultNoPenalty) and 29 (Concrete2) off its edges, a front wheel on 6
//       (RumbleStrip) beside 20 at a corner, and 39 / 41 (BumpyAsphalt) and 48 (CobblestoneSmall)
//       crossed by the front pair, then the rear pair a moment later; -1 as a wheel lifts.
#include "game/pad_effects.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/input/device.h>
#include <rex/input/input_driver.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/dualsense_feel.h"
#include "app/host_input.h"
#include "app/impulse_feel.h"
#include "game/guest_call.h"

// CONTROLLER page rows (app\user_settings.cpp), all off by default.
REXCVAR_DEFINE_INT32(fm4_dualsense_throttle, 0, "FM4",
                     "Controller > DUALSENSE THROTTLE: R2's weight with a DualSense while "
                     "driving - 0 off, 1 weak, 2 medium, 3 strong")
    .range(0, 3);
REXCVAR_DEFINE_INT32(fm4_dualsense_throttle_feel, 0, "FM4",
                     "Controller > DUALSENSE THROTTLE FEEL: 0 steady (a fixed weight), 1 road "
                     "feel (the weight, plus a faint vibration from the finger on over kerbs and "
                     "rough ground)")
    .range(0, 1);
REXCVAR_DEFINE_INT32(fm4_dualsense_brake, 0, "FM4",
                     "Controller > DUALSENSE BRAKE: L2's weight at the end of its pull - 0 "
                     "off, 1 weak, 2 medium, 3 strong")
    .range(0, 3);
REXCVAR_DEFINE_INT32(fm4_dualsense_abs_pulse, 0, "FM4",
                     "Controller > DUALSENSE ABS PULSE: 0 off, 1 low, 2 medium - L2 pulses "
                     "while ABS acts; with the ABS assist off, a locked wheel buzzes")
    .range(0, 2);
REXCVAR_DEFINE_BOOL(fm4_dualsense_lights, false, "FM4",
                    "Controller > DUALSENSE LIGHT EFFECTS: with a DualSense, the light bar is "
                    "a shift light while driving (green, orange near the redline, red "
                    "flashing at it)");
// Zones are the
// travel, 0 (at rest) to 9 (fully pulled); strengths 1-8, the MEDIUM ones (WEAK and STRONG scale
// them).
REXCVAR_DEFINE_DOUBLE(fm4_dualsense_weak_scale, 0.6, "FM4",
                      "DualSense WEAK: the MEDIUM strengths times this")
    .range(0.0, 4.0);
REXCVAR_DEFINE_DOUBLE(fm4_dualsense_strong_scale, 1.6, "FM4",
                      "DualSense STRONG: the MEDIUM strengths times this")
    .range(0.0, 4.0);
REXCVAR_DEFINE_INT32(fm4_dualsense_brake_start_zone, 8, "FM4",
                     "DualSense brake: the zone (0-9 of the travel) its weight starts at")
    .range(0, 9);
REXCVAR_DEFINE_INT32(fm4_dualsense_brake_end_zone, 9, "FM4",
                     "DualSense brake: the zone (0-9) it reaches its end strength at")
    .range(0, 9);
REXCVAR_DEFINE_INT32(fm4_dualsense_brake_start_strength, 1, "FM4",
                     "DualSense brake (MEDIUM): its weight at the start zone (1-8)")
    .range(1, 8);
REXCVAR_DEFINE_INT32(fm4_dualsense_brake_end_strength, 2, "FM4",
                     "DualSense brake (MEDIUM): its weight from the end zone on (1-8)")
    .range(1, 8);
REXCVAR_DEFINE_INT32(fm4_dualsense_abs_hz, 20, "FM4", "DualSense ABS pulse rate on L2 (Hz)")
    .range(1, 255);
REXCVAR_DEFINE_INT32(fm4_dualsense_abs_low, 2, "FM4",
                     "DualSense ABS PULSE LOW: the pulse's strength (1-8)")
    .range(1, 8);
REXCVAR_DEFINE_INT32(fm4_dualsense_abs_medium, 3, "FM4",
                     "DualSense ABS PULSE MEDIUM: the pulse's strength (1-8)")
    .range(1, 8);
REXCVAR_DEFINE_INT32(fm4_dualsense_abs_hold_ms, 150, "FM4",
                     "DualSense ABS pulse: the least time it runs once ABS acts (ms)")
    .range(0, 2000);
REXCVAR_DEFINE_DOUBLE(fm4_dualsense_abs_slip, 0.2, "FM4",
                      "DualSense ABS pulse (ABS assist on): a tyre's backward slip ratio that counts "
                      "as ABS acting")
    .range(0.0, 5.0);
REXCVAR_DEFINE_INT32(fm4_dualsense_abs_lead, 1, "FM4",
                     "DualSense ABS pulse: how many zones before the finger it starts")
    .range(0, 9);
REXCVAR_DEFINE_DOUBLE(fm4_dualsense_lock_slip, 0.8, "FM4",
                      "DualSense lock-up buzz (ABS assist off): a tyre's backward slip ratio that "
                      "counts as locked")
    .range(0.0, 5.0);
REXCVAR_DEFINE_INT32(fm4_dualsense_lock_hz, 40, "FM4", "DualSense lock-up buzz rate (Hz)")
    .range(1, 255);
REXCVAR_DEFINE_INT32(fm4_dualsense_lock_low, 3, "FM4",
                     "DualSense lock-up buzz with ABS PULSE LOW (1-8)")
    .range(1, 8);
REXCVAR_DEFINE_INT32(fm4_dualsense_lock_medium, 5, "FM4",
                     "DualSense lock-up buzz with ABS PULSE MEDIUM (1-8)")
    .range(1, 8);
REXCVAR_DEFINE_INT32(fm4_dualsense_throttle_start_strength, 2, "FM4",
                     "DualSense throttle (MEDIUM): its weight at rest (1-8)")
    .range(1, 8);
REXCVAR_DEFINE_INT32(fm4_dualsense_throttle_end_strength, 4, "FM4",
                     "DualSense throttle (MEDIUM): its weight at full pull (1-8)")
    .range(1, 8);
REXCVAR_DEFINE_INT32(fm4_dualsense_road_strength, 1, "FM4",
                     "DualSense ROAD FEEL (MEDIUM): the strength of R2's vibration over kerbs and "
                     "rough ground (1-8; WEAK and STRONG scale it)")
    .range(1, 8);
REXCVAR_DEFINE_DOUBLE(fm4_dualsense_road_min_kmh, 10.0, "FM4",
                      "DualSense ROAD FEEL: no vibration below this speed (km/h)")
    .range(0.0, 400.0);
REXCVAR_DEFINE_INT32(fm4_dualsense_road_hold_ms, 60, "FM4",
                     "DualSense ROAD FEEL: how long the vibration lasts after the wheel leaves the "
                     "surface (ms)")
    .range(0, 2000);
REXCVAR_DEFINE_DOUBLE(fm4_dualsense_road_kerb_hz_per_kmh, 0.2, "FM4",
                      "DualSense ROAD FEEL: a kerb's vibration rate per km/h of speed (Hz)")
    .range(0.0, 5.0);
REXCVAR_DEFINE_INT32(fm4_dualsense_road_kerb_min_hz, 10, "FM4",
                     "DualSense ROAD FEEL: a kerb's slowest vibration rate (Hz)")
    .range(1, 255);
REXCVAR_DEFINE_INT32(fm4_dualsense_road_kerb_max_hz, 60, "FM4",
                     "DualSense ROAD FEEL: a kerb's fastest vibration rate (Hz)")
    .range(1, 255);
REXCVAR_DEFINE_BOOL(fm4_dualsense_road_rough, true, "FM4",
                    "DualSense ROAD FEEL: rough ground (grass, gravel, dirt, sand, cobbles, brick, "
                    "the bumpiest tarmac) vibrates too; false: kerbs only");
REXCVAR_DEFINE_INT32(fm4_dualsense_road_rough_hz, 25, "FM4",
                     "DualSense ROAD FEEL: rough ground's vibration rate (Hz)")
    .range(1, 255);
REXCVAR_DEFINE_DOUBLE(fm4_dualsense_light_orange_start, 0.8, "FM4",
                      "DualSense shift light: green up to this fraction of the redline")
    .range(0.0, 1.5);
REXCVAR_DEFINE_DOUBLE(fm4_dualsense_light_orange_full, 0.88, "FM4",
                      "DualSense shift light: orange from this fraction of the redline")
    .range(0.0, 1.5);
REXCVAR_DEFINE_DOUBLE(fm4_dualsense_light_flash, 0.98, "FM4",
                      "DualSense shift light: red flashing from this fraction of the redline")
    .range(0.0, 1.5);
REXCVAR_DEFINE_INT32(fm4_dualsense_light_flash_hz, 8, "FM4",
                     "DualSense shift light: flashes a second at the top (0: no flash)")
    .range(0, 30);
REXCVAR_DEFINE_INT32(fm4_dualsense_light_brightness, 255, "FM4",
                     "DualSense shift light brightness (0-255)")
    .range(0, 255);
// Xbox One / Series trigger motors (app\impulse_feel.h): CONTROLLER > TRIGGER RUMBLE, off
// by default (the Xbox 360's pad had none), and the feel's hidden values, read every frame.
// Amplitudes are percent of the motor, the MEDIUM ones.
REXCVAR_DEFINE_INT32(fm4_trigger_rumble, 0, "FM4",
                     "Controller > TRIGGER RUMBLE: an Xbox One / Series controller's "
                     "trigger motors while driving - 0 off, 1 weak, 2 medium, 3 strong")
    .range(0, 3);
REXCVAR_DEFINE_DOUBLE(fm4_trigger_rumble_weak_scale, 0.4, "FM4",
                      "TRIGGER RUMBLE WEAK: the MEDIUM amplitudes times this")
    .range(0.0, 4.0);
REXCVAR_DEFINE_DOUBLE(fm4_trigger_rumble_strong_scale, 1.3, "FM4",
                      "TRIGGER RUMBLE STRONG: the MEDIUM amplitudes times this")
    .range(0.0, 4.0);
REXCVAR_DEFINE_INT32(fm4_trigger_rumble_abs_amp, 18, "FM4",
                     "Trigger rumble: the brake trigger's ABS pulse (MEDIUM, percent of the motor)")
    .range(0, 100);
REXCVAR_DEFINE_INT32(fm4_trigger_rumble_abs_on_ms, 50, "FM4",
                     "Trigger rumble: the ABS pulse's on time (ms)")
    .range(1, 1000);
REXCVAR_DEFINE_INT32(fm4_trigger_rumble_abs_off_ms, 50, "FM4",
                     "Trigger rumble: the ABS pulse's off time (ms)")
    .range(0, 1000);
REXCVAR_DEFINE_INT32(fm4_trigger_rumble_abs_hold_ms, 150, "FM4",
                     "Trigger rumble: the least time the ABS pulse runs once ABS acts (ms)")
    .range(0, 2000);
REXCVAR_DEFINE_DOUBLE(fm4_trigger_rumble_abs_slip, 0.2, "FM4",
                      "Trigger rumble (ABS assist on): a tyre's backward slip ratio that counts as "
                      "ABS acting")
    .range(0.0, 5.0);
REXCVAR_DEFINE_DOUBLE(fm4_trigger_rumble_lock_slip, 0.8, "FM4",
                      "Trigger rumble (ABS assist off): a tyre's backward slip ratio that counts as "
                      "locked")
    .range(0.0, 5.0);
REXCVAR_DEFINE_INT32(fm4_trigger_rumble_lock_amp, 35, "FM4",
                     "Trigger rumble: the brake trigger's lock-up buzz (MEDIUM, percent)")
    .range(0, 100);
REXCVAR_DEFINE_DOUBLE(fm4_trigger_rumble_spin_start, 0.25, "FM4",
                      "Trigger rumble: the driven tyres' forward slip ratio the throttle trigger's "
                      "wheelspin buzz starts at")
    .range(0.0, 5.0);
REXCVAR_DEFINE_DOUBLE(fm4_trigger_rumble_spin_full, 0.9, "FM4",
                      "Trigger rumble: the slip ratio the wheelspin buzz reaches its most at")
    .range(0.0, 5.0);
REXCVAR_DEFINE_INT32(fm4_trigger_rumble_spin_min_amp, 10, "FM4",
                     "Trigger rumble: the wheelspin buzz at its start (MEDIUM, percent)")
    .range(0, 100);
REXCVAR_DEFINE_INT32(fm4_trigger_rumble_spin_max_amp, 35, "FM4",
                     "Trigger rumble: the wheelspin buzz at its most (MEDIUM, percent)")
    .range(0, 100);
REXCVAR_DEFINE_INT32(fm4_trigger_rumble_spin_smooth_ms, 80, "FM4",
                     "Trigger rumble: how long the wheelspin buzz takes to follow the slip (ms)")
    .range(0, 2000);
REXCVAR_DEFINE_INT32(fm4_trigger_rumble_tcs_amp, 18, "FM4",
                     "Trigger rumble: the throttle trigger's traction-control pulse (MEDIUM, percent)")
    .range(0, 100);
REXCVAR_DEFINE_INT32(fm4_trigger_rumble_tcs_on_ms, 50, "FM4",
                     "Trigger rumble: the traction-control pulse's on time (ms)")
    .range(1, 1000);
REXCVAR_DEFINE_INT32(fm4_trigger_rumble_tcs_off_ms, 50, "FM4",
                     "Trigger rumble: the traction-control pulse's off time (ms)")
    .range(0, 1000);
REXCVAR_DEFINE_INT32(fm4_trigger_rumble_tcs_hold_ms, 150, "FM4",
                     "Trigger rumble: the least time the traction-control pulse runs (ms)")
    .range(0, 2000);
REXCVAR_DECLARE(bool, vibration);  // the SDK's master switch for the pads' rumble
#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_BOOL(fm4_debug_dualsense_light_test, false, "FM4",
                    "Development: once a DualSense is in use and the player is not driving, the "
                    "light bar shows red, green, blue and white for 4 s each, then the shift "
                    "light's sweep over 12 s (60 to 105 % of a redline), then the player colour "
                    "(each step is logged)");
REXCVAR_DEFINE_BOOL(fm4_debug_dualsense, false, "FM4",
                    "Development: log the player car's live values and the DualSense effects made "
                    "from them four times a second, in replays too");
#endif

REX_EXTERN(__imp__sub_82344178);

namespace fm4::pad_effects {
namespace {

using fm4::guest::Load32;
using Clock = std::chrono::steady_clock;
namespace feel = fm4::dualsense_feel;

constexpr uint32_t kGame = 0x82DC3830, kPlayState = 0x4, kPaused = 0xC, kRace = 0x4;
constexpr uint32_t kRaceCars = 0x68;  // vector<CCar*>: begin, end
constexpr uint32_t kFrontEnd = 0x82DC3828, kMode = 0x10;
constexpr uint32_t kReplayMode = 24;
constexpr uint32_t kCarFlags = 0x8, kCarGone = 0x200;
constexpr uint32_t kCarDriver = 0x2D90, kCarDriverSource = 0x327C, kHumanDriver = 0;
constexpr uint32_t kCarDynamics = 0x2D50;
// CCarDynamics, and TRefCountedObject<CCarDynamics> - what a race's cars hold (seen in the dev log);
// every getter used below is the same function in both vtables.
constexpr uint32_t kDynamicsVtable = 0x820D0B5C, kRefCountedDynamicsVtable = 0x820080B4;
constexpr uint32_t kEngineSpeed = 0x144, kEngineLimit = 0x1C8, kRedline = 0x1C4;
constexpr uint32_t kThrottle = 0xE90, kBrake = 0xE94, kGear = 0x8BC;
constexpr uint32_t kAbsActing = 0xBAC, kAbsAssist = 0xCB8, kTcs = 0xB9C;
// The dash's TCS cockpit light: slot +0x300 (sub_822A3518) is +0xB9C > 0.1 (the float at
// 0x82000F2C), read by the digital dash sub_82368800 beside ABS's slot +0x2FC.
constexpr float kTcsActing = 0.1f;
// The body's velocity (world, m/s) lies before the dynamics' vtable pointer, this far below it
// (slot +0x118, sub_822F5878, which the car audio clamps to +-300).
constexpr uint32_t kBodyVelocity = 0x910;
constexpr uint32_t kGearboxSpeed = 0x8C0;
constexpr uint32_t kTyreStride = 0x420, kTyreSlip = 0x10C0;
constexpr uint32_t kTyreSurface = 0xFF1, kTyreContact = 0x11EC;
constexpr float kRpmPerRadS = 9.549296f;
constexpr size_t kMaxCars = 32;
constexpr int64_t kStaleMs = 250;  // no update for this long: not driving (paused, menus, loading)

// A guest heap address (the race's car vector sits in the 4 KB-page heap below 0x40000000, the cars
// above it).
bool Plausible(uint32_t address) { return address >= 0x00010000u && address < 0xA0000000u; }

float LoadF(const uint8_t* base, uint32_t address) {
  const uint32_t bits = Load32(base, address);
  float f;
  std::memcpy(&f, &bits, 4);
  return std::isfinite(f) ? f : 0.0f;
}

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch())
      .count();
}

// The player car's values, from its last update.
struct Snapshot {
  int64_t at_ms = 0;  // 0: none yet
  bool paused = false, replay = false;
  uint32_t mode = 0;
  int index = -1, cars = 0;  // the player's car in the race's vector, and how many there are
  bool players_car = false;  // false: the dev log's AI car
  feel::CarInput car;
  // For the dev log.
  uint32_t car_address = 0, dynamics_vtable = 0, abs_acting = 0, abs_assist = 0;
  float tcs = 0, gearbox_rpm = 0, slip[4] = {};
  uint32_t drivers[kMaxCars] = {};  // each car's +0x2D90, for the log
};

std::mutex g_mutex;
Snapshot g_snapshot;  // under g_mutex
Snapshot g_check;     // the dev log's second car, an AI one: its values move through a race

std::atomic<int> g_throttle{0}, g_brake{0}, g_abs{0}, g_trigger_rumble{0};
std::atomic<bool> g_road_feel{false}, g_lights{false}, g_debug{false};
std::atomic<bool> g_running{false};
std::thread g_thread;
std::once_flag g_started;

#if FM4EVER_DEV_TOOLS
// The tyres' surface types last logged, for the player's car [0] and the dev log's AI car [1] (the
// game thread only).
std::array<int, 4> g_logged_surface[2] = {{-2, -2, -2, -2}, {-2, -2, -2, -2}};
#endif

// The play state of the last car update, for PlayerDriving's live look at the paused flag.
std::atomic<const uint8_t*> g_base{nullptr};
std::atomic<uint32_t> g_play{0};

// Reads the car just updated, if it is the player's.
void OnCarUpdated(const uint8_t* base, uint32_t car) {
  const uint32_t game = Load32(base, kGame);
  const uint32_t play = game ? Load32(base, game + kPlayState) : 0;
  const uint32_t race = play ? Load32(base, play + kRace) : 0;
  if (!Plausible(race)) return;
  g_base.store(base, std::memory_order_relaxed);
  g_play.store(play, std::memory_order_relaxed);
  const uint32_t begin = Load32(base, race + kRaceCars), end = Load32(base, race + kRaceCars + 4);
  if (!Plausible(begin) || end < begin || (end - begin) / 4 > kMaxCars) return;
  const int cars = int((end - begin) / 4);
  // The player's car: the first in the race driven by the player.
  int player = -1, self = -1;
  uint32_t drivers[kMaxCars] = {};
  for (int i = 0; i < cars; ++i) {
    const uint32_t c = Load32(base, begin + 4 * uint32_t(i));
    if (c == car) self = i;
    if (!Plausible(c)) continue;
    drivers[i] = Load32(base, c + kCarDriver);
    if (player < 0 && drivers[i] == kHumanDriver && !(Load32(base, c + kCarFlags) & kCarGone)) {
      player = i;
    }
  }
  // The dev log also follows the first car the player does not drive, to show the values moving
  // (it is never driven by the effects). In a replay no car's update runs: the replay draws and
  // sounds its cars from its recording.
  const bool debug = g_debug.load(std::memory_order_relaxed);
  const int check = player == 0 ? 1 : 0;
  if (self < 0 || (self != player && !(debug && self == check))) return;
  const uint32_t dyn = Load32(base, car + kCarDynamics);
  if (!Plausible(dyn)) return;
  const uint32_t vtable = Load32(base, dyn);
  if (vtable != kDynamicsVtable && vtable != kRefCountedDynamicsVtable) return;

  Snapshot s;
  s.at_ms = NowMs();
  s.paused = base[play + kPaused] != 0;
  const uint32_t front = Load32(base, kFrontEnd);
  s.mode = front ? Load32(base, front + kMode) : 0;
  s.replay = s.mode == kReplayMode;
  s.index = self;
  s.cars = cars;
  s.players_car = self == player;
  std::memcpy(s.drivers, drivers, sizeof(drivers));
  s.car_address = car;
  s.dynamics_vtable = vtable;
  const float engine = LoadF(base, dyn + kEngineSpeed), limit = LoadF(base, dyn + kEngineLimit);
  s.car.rpm = std::max(0.0f, (limit > 0 ? std::min(engine, limit) : engine) * kRpmPerRadS);
  s.car.limiter_rpm = std::max(0.0f, limit * kRpmPerRadS);
  s.car.redline_rpm = std::max(0.0f, LoadF(base, dyn + kRedline) * kRpmPerRadS);
  s.car.throttle = std::clamp(LoadF(base, dyn + kThrottle), 0.0f, 1.0f);
  s.car.brake = std::clamp(LoadF(base, dyn + kBrake), 0.0f, 1.0f);
  s.car.gear = base[dyn + kGear];
  s.abs_acting = Load32(base, dyn + kAbsActing);
  s.abs_assist = Load32(base, dyn + kAbsAssist);
  s.car.abs_active = s.abs_acting != 0 && s.abs_assist != 0;
  s.car.abs_enabled = s.abs_assist != 0;
  s.tcs = LoadF(base, dyn + kTcs);
  s.car.tcs_active = s.tcs > kTcsActing;
  s.gearbox_rpm = LoadF(base, dyn + kGearboxSpeed) * kRpmPerRadS;
  const float direction = s.gearbox_rpm < 0 ? -1.0f : 1.0f;
  float spin = 0, backwards = 0;
  for (uint32_t t = 0; t < 4; ++t) {
    const uint32_t tyre = dyn + t * kTyreStride;
    s.slip[t] = std::clamp(LoadF(base, tyre + kTyreSlip), -5.0f, 5.0f) * direction;
    spin = std::max(spin, s.slip[t]);
    backwards = std::max(backwards, -s.slip[t]);
    s.car.surface[t] = base[tyre + kTyreContact] ? int(base[tyre + kTyreSurface]) : -1;
  }
  s.car.wheel_spin = spin;
  s.car.wheel_lock = backwards;
  float v2 = 0;
  for (uint32_t i = 0; i < 3; ++i) {
    const float v = LoadF(base, dyn - kBodyVelocity + 4 * i);
    v2 += v * v;
  }
  s.car.speed_kmh = std::sqrt(v2) * 3.6f;
#if FM4EVER_DEV_TOOLS
  // Every change of the tyres' surfaces, so a kerb crossed between two of the log's lines shows.
  if (debug) {
    std::array<int, 4>& logged = g_logged_surface[s.players_car ? 0 : 1];
    if (logged != s.car.surface) {
      logged = s.car.surface;
      REXLOG_INFO("[dualsense] {} surfaces {} {} {} {} at {:.0f} km/h", s.players_car ? "player" : "AI car",
                  logged[0], logged[1], logged[2], logged[3], s.car.speed_kmh);
    }
  }
#endif
  std::lock_guard lock(g_mutex);
  (s.players_car ? g_snapshot : g_check) = s;
}

feel::Tuning ReadTuning() {
  feel::Tuning t;
  t.brake_start_zone = REXCVAR_GET(fm4_dualsense_brake_start_zone);
  t.brake_end_zone = REXCVAR_GET(fm4_dualsense_brake_end_zone);
  t.brake_start_strength = REXCVAR_GET(fm4_dualsense_brake_start_strength);
  t.brake_end_strength = REXCVAR_GET(fm4_dualsense_brake_end_strength);
  t.weak_scale = float(REXCVAR_GET(fm4_dualsense_weak_scale));
  t.strong_scale = float(REXCVAR_GET(fm4_dualsense_strong_scale));
  t.abs_hz = REXCVAR_GET(fm4_dualsense_abs_hz);
  t.abs_low = REXCVAR_GET(fm4_dualsense_abs_low);
  t.abs_medium = REXCVAR_GET(fm4_dualsense_abs_medium);
  t.abs_hold_ms = REXCVAR_GET(fm4_dualsense_abs_hold_ms);
  t.abs_slip = float(REXCVAR_GET(fm4_dualsense_abs_slip));
  t.abs_lead = REXCVAR_GET(fm4_dualsense_abs_lead);
  t.lock_slip = float(REXCVAR_GET(fm4_dualsense_lock_slip));
  t.lock_hz = REXCVAR_GET(fm4_dualsense_lock_hz);
  t.lock_low = REXCVAR_GET(fm4_dualsense_lock_low);
  t.lock_medium = REXCVAR_GET(fm4_dualsense_lock_medium);
  t.throttle_start_strength = REXCVAR_GET(fm4_dualsense_throttle_start_strength);
  t.throttle_end_strength = REXCVAR_GET(fm4_dualsense_throttle_end_strength);
  t.road_strength = REXCVAR_GET(fm4_dualsense_road_strength);
  t.road_min_kmh = float(REXCVAR_GET(fm4_dualsense_road_min_kmh));
  t.road_hold_ms = REXCVAR_GET(fm4_dualsense_road_hold_ms);
  t.road_kerb_hz_per_kmh = float(REXCVAR_GET(fm4_dualsense_road_kerb_hz_per_kmh));
  t.road_kerb_min_hz = REXCVAR_GET(fm4_dualsense_road_kerb_min_hz);
  t.road_kerb_max_hz = REXCVAR_GET(fm4_dualsense_road_kerb_max_hz);
  t.road_rough = REXCVAR_GET(fm4_dualsense_road_rough);
  t.road_rough_hz = REXCVAR_GET(fm4_dualsense_road_rough_hz);
  t.light_orange_start = float(REXCVAR_GET(fm4_dualsense_light_orange_start));
  t.light_orange_full = float(REXCVAR_GET(fm4_dualsense_light_orange_full));
  t.light_flash = float(REXCVAR_GET(fm4_dualsense_light_flash));
  t.light_flash_hz = REXCVAR_GET(fm4_dualsense_light_flash_hz);
  t.light_brightness = REXCVAR_GET(fm4_dualsense_light_brightness);
  return t;
}

namespace impulse = fm4::impulse_feel;

impulse::Tuning ReadImpulseTuning() {
  impulse::Tuning t;
  t.weak_scale = float(REXCVAR_GET(fm4_trigger_rumble_weak_scale));
  t.strong_scale = float(REXCVAR_GET(fm4_trigger_rumble_strong_scale));
  t.abs_amp = REXCVAR_GET(fm4_trigger_rumble_abs_amp);
  t.abs_on_ms = REXCVAR_GET(fm4_trigger_rumble_abs_on_ms);
  t.abs_off_ms = REXCVAR_GET(fm4_trigger_rumble_abs_off_ms);
  t.abs_hold_ms = REXCVAR_GET(fm4_trigger_rumble_abs_hold_ms);
  t.abs_slip = float(REXCVAR_GET(fm4_trigger_rumble_abs_slip));
  t.lock_slip = float(REXCVAR_GET(fm4_trigger_rumble_lock_slip));
  t.lock_amp = REXCVAR_GET(fm4_trigger_rumble_lock_amp);
  t.spin_start = float(REXCVAR_GET(fm4_trigger_rumble_spin_start));
  t.spin_full = float(REXCVAR_GET(fm4_trigger_rumble_spin_full));
  t.spin_min_amp = REXCVAR_GET(fm4_trigger_rumble_spin_min_amp);
  t.spin_max_amp = REXCVAR_GET(fm4_trigger_rumble_spin_max_amp);
  t.spin_smooth_ms = REXCVAR_GET(fm4_trigger_rumble_spin_smooth_ms);
  t.tcs_amp = REXCVAR_GET(fm4_trigger_rumble_tcs_amp);
  t.tcs_on_ms = REXCVAR_GET(fm4_trigger_rumble_tcs_on_ms);
  t.tcs_off_ms = REXCVAR_GET(fm4_trigger_rumble_tcs_off_ms);
  t.tcs_hold_ms = REXCVAR_GET(fm4_trigger_rumble_tcs_hold_ms);
  return t;
}

// The trigger motors are armed for kArmMs at a time and re-armed every kRearmMs while running, so a
// stopped or crashed game leaves them running for at most kArmMs (SDL would otherwise keep re-sending
// the last value for up to 65 s).
constexpr uint32_t kArmMs = 200;
constexpr int64_t kRearmMs = 100;

// Worth sending: a motor starting or stopping, or moving by more than a few percent (the eased
// wheelspin changes a little every frame).
bool Differs(const impulse::Output& a, const impulse::Output& b) {
  auto moved = [](int x, int y) { return (x == 0) != (y == 0) || std::abs(x - y) >= 3; };
  return moved(a.left, b.left) || moved(a.right, b.right);
}

#if FM4EVER_DEV_TOOLS
std::string Hex(const rex::input::dualsense::TriggerEffect& e) {
  std::string s;
  for (uint8_t b : e) s += fmt::format("{:02X}", b);
  return s;
}
#endif

// The CONTROLLER page's DualSense rows, as they stand.
feel::Options CurrentOptions() {
  feel::Options o;
  o.throttle = g_throttle.load(std::memory_order_relaxed);
  o.road_feel = g_road_feel.load(std::memory_order_relaxed);
  o.brake = g_brake.load(std::memory_order_relaxed);
  o.abs = g_abs.load(std::memory_order_relaxed);
  o.lights = g_lights.load(std::memory_order_relaxed);
  return o;
}

bool AnyOn(const feel::Options& o) { return o.throttle || o.brake || o.abs || o.lights; }

void Run() {
  feel::Feel feel_state;
  [[maybe_unused]] feel::Feel feel_check;  // the dev log's AI car
  rex::input::DeviceInfo shown_on;  // the pad the effects are on (id kInvalid: none)
  rex::input::PadEffects shown;
  impulse::Feel impulse_state;
  rex::input::DeviceInfo rumble_on;  // the pad whose trigger motors run (id kInvalid: none)
  impulse::Output rumble_sent;
  int64_t rumble_ms = 0;  // when the trigger motors were last armed
  int64_t rumble_refused_until = 0;
  int64_t next_log = 0;
  int64_t light_ms = 0;  // when the light bar colour last changed
#if FM4EVER_DEV_TOOLS
  bool light_test = REXCVAR_GET(fm4_debug_dualsense_light_test);
  int64_t test_start = 0;
  int test_step = -1;
#else
  constexpr bool light_test = false;
#endif
  while (g_running.load(std::memory_order_relaxed)) {
    const feel::Options options = CurrentOptions();
    const bool debug = g_debug.load(std::memory_order_relaxed);
    const int trigger_rumble = g_trigger_rumble.load(std::memory_order_relaxed);
    if (!AnyOn(options) && !trigger_rumble && !debug && !light_test &&
        shown_on.id == rex::input::DeviceId::kInvalid &&
        rumble_on.id == rex::input::DeviceId::kInvalid) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      continue;
    }
    Snapshot s;
    {
      std::lock_guard lock(g_mutex);
      s = g_snapshot;
    }
    const int64_t now = NowMs();
    const bool fresh = s.at_ms && now - s.at_ms < kStaleMs;
    const bool driving = fresh && s.players_car && !s.paused && !s.replay;
    rex::input::DeviceInfo pad;
    const bool have_pad = host_input::ActiveDevice(&pad);
    const bool dualsense =
        have_pad && !pad.synthetic && pad.pad_type == rex::input::PadType::kPS5;
    // Where the finger holds R2, from the pad itself (the car's throttle can differ: traction
    // control, an automatic shift's lift).
    host_input::PadState pads;
    if (host_input::ReadPads(&pads)) {
      s.car.finger = float(pads.right_trigger) / 255.0f;
      s.car.brake_finger = float(pads.left_trigger) / 255.0f;
    }
    const feel::Tuning tuning = ReadTuning();
    // The dev log works the effects out with every row on (MEDIUM, ROAD FEEL), in replays too; only
    // a drive with a row on sends any.
    const feel::Options worked =
        debug ? feel::Options{feel::kMedium, true, feel::kMedium, 2, true} : options;
    const bool work = fresh && (driving || debug) && AnyOn(worked);
    const feel::Output out = work ? feel_state.Drive(now, s.car, tuning, worked) : feel_state.Idle();
    rex::input::PadEffects want;
    if (driving) {
      if (options.brake || options.abs) want.left_trigger = out.left_trigger;
      if (options.throttle) want.right_trigger = out.right_trigger;
      if (options.lights) want.light_bar = out.light_bar;
    }
    // At most ~30 light bar colours a second (a sweep changes it every frame; Bluetooth carries one
    // report at a time): a new colour waits until 30 ms after the last one; a light turned on or off
    // goes at once.
    if (want.light_bar && shown.light_bar && want.light_bar != shown.light_bar &&
        now - light_ms < 30) {
      want.light_bar = shown.light_bar;
    }
#if FM4EVER_DEV_TOOLS
    // fm4_debug_dualsense_light_test: a fixed sequence the player can watch on the pad.
    if (light_test && dualsense && !driving) {
      if (!test_start) test_start = now;
      const int64_t t = now - test_start;
      static constexpr rex::input::dualsense::Rgb kSteps[] = {
          {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 255}};
      static constexpr const char* kNames[] = {"red", "green", "blue", "white",
                                               "the shift light's sweep: green, orange, red flashing",
                                               "done: the player colour"};
      int step;
      if (t < 16000) {
        step = int(t / 4000);
        want.light_bar = kSteps[step];
      } else if (t < 28000) {
        step = 4;
        want.light_bar =
            feel::Feel::ShiftLight(0.6f + 0.45f * float(t - 16000) / 12000.0f, now, tuning);
      } else {
        step = 5;
        light_test = false;
      }
      if (step != test_step) {
        test_step = step;
        REXLOG_INFO("[dualsense] light test: {}", kNames[step]);
      }
    }
#endif

    // A pad the effects are on that is no longer the one in use goes back to the driver's look.
    if (shown_on.id != rex::input::DeviceId::kInvalid && (!dualsense || pad.id != shown_on.id)) {
      host_input::SetPadEffects(shown_on, {});
      shown_on = {};
      shown = {};
    }
    if (dualsense && want != shown) {
      if (host_input::SetPadEffects(pad, want)) {
        if (want.light_bar != shown.light_bar) light_ms = now;
        shown = want;
        shown_on = want == rex::input::PadEffects{} ? rex::input::DeviceInfo{} : pad;
      }
    }

    // Xbox One / Series trigger motors: only on the pad in use, only while driving with
    // the game's window in front and the pads' rumble on; at rest everywhere else.
    const bool xbox = have_pad && host_input::HasTriggerRumble(pad);
    const bool rumble_ok = trigger_rumble > 0 && xbox && driving && REXCVAR_GET(vibration) &&
                           now >= rumble_refused_until && host_input::GameWindowFocused();
    const impulse::Output rumble =
        rumble_ok ? impulse_state.Drive(now, s.car, ReadImpulseTuning(), trigger_rumble)
                  : impulse_state.Idle();
    if (rumble_on.id != rex::input::DeviceId::kInvalid && (!xbox || pad.id != rumble_on.id)) {
      host_input::SetTriggerRumble(rumble_on, 0, 0, 0);
      rumble_on = {};
      rumble_sent = {};
    }
    const bool running = rumble.left || rumble.right;
    if (xbox && (Differs(rumble, rumble_sent) || (running && now - rumble_ms >= kRearmMs))) {
      if (host_input::SetTriggerRumble(pad, impulse::Feel::ToMotor(rumble.left),
                                       impulse::Feel::ToMotor(rumble.right), running ? kArmMs : 0)) {
        rumble_sent = rumble;
        rumble_ms = now;
        rumble_on = running ? pad : rex::input::DeviceInfo{};
      } else {
        // Refused (the SDK logs SDL's reason): tried again in a while, not every frame.
        rumble_refused_until = now + 2000;
        rumble_sent = {};
      }
    }
#if FM4EVER_DEV_TOOLS
    if (debug) {
      // The AI car's effects, worked out as if it were the player's, show the triggers and light
      // following a car that drives.
      Snapshot c;
      {
        std::lock_guard lock(g_mutex);
        c = g_check;
      }
      const bool check_fresh = c.at_ms && now - c.at_ms < kStaleMs;
      const feel::Output check_out = check_fresh ? feel_check.Drive(now, c.car, tuning, worked)
                                                 : feel_check.Idle();
      if (now >= next_log && (s.at_ms || c.at_ms)) {
        next_log = now + 250;
        const auto line = [](const char* who, const Snapshot& v, bool fresh_v, const feel::Output& o) {
          std::string drivers;
          for (int i = 0; i < std::min<int>(v.cars, int(kMaxCars)); ++i) {
            drivers += fmt::format("{}{}", i ? "," : "", v.drivers[i]);
          }
          const auto light = o.light_bar.value_or(rex::input::dualsense::Rgb{});
          return fmt::format(
              "{} mode {}{}{} car {}/{} {:08X} (drivers {}; dynamics {:08X}) rpm {:.0f} redline {:.0f} "
              "engine max {:.0f} gear {} speed {:.0f} km/h surfaces {} {} {} {} throttle {:.2f} "
              "finger {:.2f} brake {:.2f} abs acting {} assist {} tcs {:.2f} gearbox {:.0f} slip "
              "{:.2f} {:.2f} {:.2f} {:.2f} -> L2 {} {} R2 {} {} light {:02X}{:02X}{:02X}",
              who, v.mode, v.paused ? " paused" : "", fresh_v ? "" : " stale", v.index, v.cars,
              v.car_address, drivers, v.dynamics_vtable, v.car.rpm, v.car.redline_rpm,
              v.car.limiter_rpm, v.car.gear, v.car.speed_kmh, v.car.surface[0], v.car.surface[1],
              v.car.surface[2], v.car.surface[3], v.car.throttle,
              v.car.finger, v.car.brake, v.abs_acting, v.abs_assist, v.tcs, v.gearbox_rpm,
              v.slip[0], v.slip[1], v.slip[2], v.slip[3], feel::NameOf(o.brake),
              Hex(o.left_trigger), feel::NameOf(o.throttle), Hex(o.right_trigger), light.red,
              light.green, light.blue);
        };
        if (s.at_ms) {
          REXLOG_INFO("[dualsense] {}; {} pad {}; tcs {} trigger rumble L {} {} R {} {}{}",
                      line(driving ? "player driving" : "player not driving", s, fresh, out),
                      driving && AnyOn(options) ? "sent to the" : "not sent, the",
                      dualsense ? "is a DualSense" : "is not a DualSense",
                      s.car.tcs_active ? "acting" : "-", impulse::NameOf(rumble.brake),
                      rumble.left, impulse::NameOf(rumble.throttle), rumble.right,
                      xbox ? "" : " (no trigger motors on the pad in use)");
        }
        if (c.at_ms) {
          REXLOG_INFO("[dualsense] {} (check only, never sent)", line("AI car", c, check_fresh, check_out));
        }
      }
    }
#else
    (void)next_log;
#endif
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  if (shown_on.id != rex::input::DeviceId::kInvalid) host_input::SetPadEffects(shown_on, {});
  if (rumble_on.id != rex::input::DeviceId::kInvalid) host_input::SetTriggerRumble(rumble_on, 0, 0, 0);
}

void StartOnce() {
  // The rows are kept from their cvars by change callbacks (the UI thread sets them).
  g_throttle = REXCVAR_GET(fm4_dualsense_throttle);
  g_road_feel = REXCVAR_GET(fm4_dualsense_throttle_feel) == 1;
  g_brake = REXCVAR_GET(fm4_dualsense_brake);
  g_abs = REXCVAR_GET(fm4_dualsense_abs_pulse);
  g_lights = REXCVAR_GET(fm4_dualsense_lights);
  const auto number = [](std::string_view v) { return std::clamp(std::atoi(std::string(v).c_str()), 0, 3); };
  rex::cvar::RegisterChangeCallback("fm4_dualsense_throttle", [number](std::string_view, std::string_view v) {
    g_throttle = number(v);
  });
  rex::cvar::RegisterChangeCallback("fm4_dualsense_throttle_feel", [number](std::string_view, std::string_view v) {
    g_road_feel = number(v) == 1;
  });
  rex::cvar::RegisterChangeCallback("fm4_dualsense_brake", [number](std::string_view, std::string_view v) {
    g_brake = number(v);
  });
  rex::cvar::RegisterChangeCallback("fm4_dualsense_abs_pulse", [number](std::string_view, std::string_view v) {
    g_abs = std::min(number(v), 2);
  });
  rex::cvar::RegisterChangeCallback("fm4_dualsense_lights", [](std::string_view, std::string_view v) {
    g_lights = v == "true" || v == "1";
  });
  g_trigger_rumble = REXCVAR_GET(fm4_trigger_rumble);
  rex::cvar::RegisterChangeCallback("fm4_trigger_rumble", [number](std::string_view, std::string_view v) {
    g_trigger_rumble = number(v);
  });
  static constexpr const char* kStrengths[] = {"off", "weak", "medium", "strong"};
  REXLOG_INFO("[trigger rumble] {} (Xbox One / Series controllers whose connection reaches the "
              "trigger motors)",
              kStrengths[std::clamp(g_trigger_rumble.load(), 0, 3)]);
#if FM4EVER_DEV_TOOLS
  g_debug = REXCVAR_GET(fm4_debug_dualsense);
#endif
  g_running = true;
  g_thread = std::thread(Run);
  REXLOG_INFO("[dualsense] throttle {}{} / brake {} / abs pulse {} / lights {}{}", g_throttle.load(),
              g_road_feel ? " road feel" : " steady", g_brake.load(), g_abs.load(),
              g_lights ? "on" : "off", g_debug ? " (live values logged)" : "");
}

}  // namespace

void Start() { std::call_once(g_started, StartOnce); }

bool PlayerDriving(float* speed_kmh) {
  Snapshot s;
  {
    std::lock_guard lock(g_mutex);
    s.at_ms = g_snapshot.at_ms;
    s.players_car = g_snapshot.players_car;
    s.replay = g_snapshot.replay;
    s.car.speed_kmh = g_snapshot.car.speed_kmh;
  }
  if (!s.at_ms || NowMs() - s.at_ms >= kStaleMs || !s.players_car || s.replay) return false;
  // Paused now (the pause menu, photo mode): the flag itself, not the car's last update.
  const uint8_t* base = g_base.load(std::memory_order_relaxed);
  const uint32_t play = g_play.load(std::memory_order_relaxed);
  if (!base || !Plausible(play) || base[play + kPaused] != 0) return false;
  if (speed_kmh) *speed_kmh = s.car.speed_kmh;
  return true;
}

void Stop() {
  if (!g_running.exchange(false)) return;
  if (g_thread.joinable()) g_thread.join();
}

}  // namespace fm4::pad_effects

// CCar::Update (r3 = the car, f1 = dt): after it, the player car's values are read.
REX_HOOK_RAW(sub_82344178) {
  const uint32_t car = ctx.r3.u32;
  __imp__sub_82344178(ctx, base);
  fm4::pad_effects::Start();
  fm4::pad_effects::OnCarUpdated(base, car);
}
