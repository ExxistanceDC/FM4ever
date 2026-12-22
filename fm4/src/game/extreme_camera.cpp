// EXTREME CAMERA: a free camera the player flies in three of the menus' 3D scenes - the
// dealership's car view (CARS > BUY CARS > a car), the garage's car view (CARS > MY CARS > a car >
// VIEW CAR) and the career home - next to the game's own camera. Y toggles it where the game has no
// use for Y. ENHANCEMENTS > EXTREME CAMERA (fm4_extreme_camera); OFF = the Xbox 360: no Y binding,
// no legend, none of the code below acts.
//
// The survey (scripted runs on the test profile; every UI action the game reads goes
// through sub_822D90E8(input, context, action, consume), and the screens match lists of actions with
// their vtable +0xAC, sub_82519408):
//   - Dealership and garage car view: ForzaUI::CCarColorSelect (vtable 0x82027E34, input slot 9
//     sub_82512EA8), the same screen for both (the garage's: CONTINUE / BACK / FREE LOOK). Its list
//     {0x56, 0x59, 0x42, 0x7E, 0x81}: Y is 0x81, the Car Token purchase screen, which
//     fm4_hide_car_tokens drops (game\car_tokens.cpp) - so Y is free here only while the
//     tokens are hidden (the default); with them shown Y keeps its Xbox 360 meaning. X (0x7E) is
//     FREE LOOK, LT (0x72) the shared home action (sub_8252F1A0), A / B buy or continue / back; the
//     sticks turn the game's own camera; LB, RB and RT read nothing.
//   - Career home: ForzaUI::CMainMenu (vtable 0x8203E9C4, input sub_82554410). Its list holds 0x81,
//     but the input only acts on A, B and up / down: Y merely counts as activity (it wakes the menu
//     after its idle fade, as any button does). The 3D scene is the game's slide show of camera cuts.
//   - Not in scope: Autovista (CNatalHomespace: Y = 0x81 toggles its +0x549,
//     taken), paint, upgrades. MY CARS' car list (CMyCars) uses Y for TOGGLE.
//
// Mechanics:
//   - Which screen has the controller: the UI hands the input to a screen in sub_82985620 (the
//     screen, then down its active child chain +0xB4 while +0x4C is set, none while +0x110 / +0x111
//     is set, to its vtable slot 9). The hook keeps the screen that got it.
//   - The camera: the menu scenes' camera is set on the render thread by sub_824BBF20 from a
//     parameter block (game\aspect.cpp, game\debug_camera.cpp: the world-to-view matrix at +0x10,
//     the vertical FOV in degrees at +0x50, near / far +0x54 / +0x58, viewport +0x60). On, this camera is
//     written there every frame, starting from the game's (no jump; its roll eases out until the
//     player rolls); off, the block is left alone, so the game's camera is back as it is.
//   - The controls: read from the pads by the host (host_input::ReadPads); while on, the game reads
//     an idle pad (host_input::HideFromGame), so nothing reaches its camera or menus, and B leaves this
//     camera, not the screen. Not BlockGuest, which is for FM4ever's pages and idles ReadPads too: with it
//     this camera read nothing of its own sticks, Y or B and stood still until the game was closed. Keyboard and mouse through the SDK's pad emulation (mnk_mode).
//   - The buttons are photo mode's, from the game's input map (sub_823E6388,
//     context 4, read by CCamFree::ReadInput, sub_82683048): left stick moves, right stick looks,
//     RT up / LT down, D-pad up zooms in / down out, D-pad left / right rolls; LB and RB do nothing.
//     Y, B and X are this camera's own. The speeds are this camera's too, but for the roll, which is
//     photo mode's 45 deg/s (CCamFree::Update, sub_8268B980).
//   - The menu scenes' slide show of camera cuts (CUI4AnimatedCamera, which also moves the car to
//     each cut's spot and fades between cuts; the career home always plays it, the car views about
//     9 s after the last press) is paused while this camera is on (the hook at the end).
//   - The focus (the car went out of focus once this camera moved): the depth of
//     field focuses on the car - half way into the box of its wheels' footprint along the view, or
//     half way to its far side from inside it - and X holds it at what is at the centre of the
//     picture (the car's box, the floor, the dome), X again goes back to the car. The game's focus
//     and its near plane for the post effects are replaced in this frame's copies only (the hooks
//     at the end), so they are the game's again the frame this camera ends.
//   - The room: every homespace is a panorama on a dome round the origin (the car's place) with a
//     flat floor at y = 0. Measured from the domes' vertices (homespace.py
//     dome_vertices): The Hangar (HomeSpace03, also the dealership's) wall ~10.5 m out, top 14.2 m,
//     the floor flat to ~6.5 m and rising to 0.2-0.3 m at 8-10 m; The Warehouse (HomeSpace20) 18 m;
//     the TopGear Test Track (HomeSpace02) 20 m. So the camera keeps 8.5 m from the origin, 0.12 m
//     above the floor (more where the dome's floor curves up) and below 8 m; the car itself does not
//     stop it (its interior can be seen).
//   - The legend: Y EXTREME CAMERA in the screen's button bar while off (the bar is a list of
//     0x38-byte items in a CDynamicListDataSource at bar +0x13C, the button kind - 3 = Y - at item
//     +8, the label at +0xC; sub_8263F978 adds one, sub_82675388 erases one, the list part at bar
//     +0x6C redraws through its vtable +0x28; the screen's bar is its scene's button bar
//     component, CarViewBar), in the car view only: the career home's bar (HELP_BUTTON_BAR in its
//     menu panel, setup sub_8258C8F8+0x1B0 keeps it at +0x178) has two button places in its scene
//     (102_h_car_home.fbf: HelpButton0, HelpButton1), both taken by A SELECT and B BACK - a Y item
//     added there was not drawn (seen). While on, as with the game's FREE LOOK, no
//     prompts: the game's UI is hidden (its A BUY and the like would do nothing then), for a clean
//     picture and F12 shot.
#include "game/extreme_camera.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/input/input.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/host_input.h"
#include "exec/hud.h"
#include "game/benchmark.h"
#include "game/guest_call.h"



#include "game/photo_hud.h"

REXCVAR_DEFINE_BOOL(fm4_extreme_camera, true, "FM4",
                    "Enhancement: Y in the dealership's and garage's car view and the career "
                    "home flies a free camera (EXTREME CAMERA); false = the Xbox 360, no Y "
                    "binding or legend");
REXCVAR_DEFINE_BOOL(fm4_extreme_camera_log, false, "FM4",
                    "Test aid: log the extreme camera's state, the screen taking input and the "
                    "camera once a second while it is on");
REXCVAR_DEFINE_BOOL(fm4_extreme_camera_focus, true, "FM4",
                    "Test aid: the extreme camera keeps the depth of field's focus on the car "
                    "(X: on the centre of the picture); false = the game's focus stays as it was");
REXCVAR_DECLARE(bool, fm4_hide_car_tokens);  // game\car_tokens.cpp

REX_EXTERN(__imp__sub_82985620);
REX_EXTERN(sub_8263F978);  // help bar: add a button (bar, kind, TRef* label)
REX_EXTERN(sub_82675388);  // CDynamicListDataSource: erase item (source, index)
REX_EXTERN(sub_82998C58);  // a UI name's hash
REX_EXTERN(sub_824B93C8);  // a screen's help bar component by name hash (0 if none)

namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;
using fm4::guest::Store32;
using Clock = std::chrono::steady_clock;

// Screens (RTTI names; vtables as their constructors store them).
constexpr uint32_t kCarViewVtable = 0x82027E34;     // ForzaUI::CCarColorSelect
constexpr uint32_t kCareerHomeVtable = 0x8203E9C4;  // ForzaUI::CMainMenu (102_H_CAR_HOME)
// ForzaUI::CNatalHomespace, Autovista: the RTTI locator before it (0x8223243C) has the type
// .?AVCNatalHomespace@ForzaUI@@ (0x82D6BABC); slot 2 is sub_8259C7F8, slot 9 its input
// sub_8259EF70 - the layout of CMainMenu's vtable above (slot 9 sub_82554410).
constexpr uint32_t kAutovistaVtable = 0x8203FE24;
// The input hand-over (sub_82985620).
constexpr uint32_t kScreenActive = 0x4C, kScreenNoInput1 = 0x110, kScreenNoInput2 = 0x111;
constexpr uint32_t kScreenChild = 0xB4;
// Help bars.
constexpr uint32_t kCarViewBarName = 0x8202B980;  // "COMPONENT_HELP_BUTTON_BAR"
constexpr uint32_t kBarSource = 0x13C, kBarList = 0x6C, kListRefresh = 0x28;
constexpr uint32_t kSourceBegin = 0x18, kSourceEnd = 0x1C;
constexpr uint32_t kItemSize = 0x38, kItemKind = 8, kItemLabel = 0xC;
constexpr uint32_t kButtonY = 3;  // the bar's kinds: A, B, X, Y, START, ... (table 0x82D6EEA8)
// The menu camera's parameter block (sub_824BBF20).
constexpr uint32_t kView = 0x10, kFov = 0x50, kNear = 0x54, kViewportW = 0x68, kViewportH = 0x6C;

// The room (see the header comment).
constexpr float kRoomRadius = 8.5f, kFloor = 0.12f, kCeiling = 8.0f;
constexpr float kFlatFloorRadius = 6.5f, kFloorRise = 0.15f;  // per metre past the flat floor
constexpr float kNearClip = 0.1f;  // as Autovista's (the career home's and car view's are 0.3)
// Speeds.
constexpr float kMoveSpeed = 2.5f, kClimbSpeed = 1.5f;              // m/s
constexpr float kYawSpeed = 100.0f, kPitchSpeed = 70.0f;            // deg/s at 55 deg FOV
constexpr float kZoomSpeed = 30.0f, kMinFov = 8.0f, kMaxFov = 90.0f;  // deg
constexpr float kRollSpeed = 45.0f;                                  // deg/s
constexpr float kDeadZone = 0.18f;
constexpr float kDeg = 57.29578f;

enum class Kind { kNone, kCarView, kCareerHome };

Kind KindOf(const uint8_t* base, uint32_t screen) {
  const uint32_t vtable = Load32(base, screen);
  // The car view's Y is the Car Token purchase screen unless the tokens are hidden.
  if (vtable == kCarViewVtable) return REXCVAR_GET(fm4_hide_car_tokens) ? Kind::kCarView : Kind::kNone;
  if (vtable == kCareerHomeVtable) return Kind::kCareerHome;
  return Kind::kNone;
}

const char* Name(Kind kind) {
  return kind == Kind::kCarView ? "car view" : kind == Kind::kCareerHome ? "career home" : "other";
}

bool Plausible(uint32_t p) { return p >= 0x00100000u && p < 0xE0000000u && !(p & 3); }

int64_t Ticks() { return Clock::now().time_since_epoch().count(); }
int64_t Ms(int64_t ms) {
  return std::chrono::duration_cast<Clock::duration>(std::chrono::milliseconds(ms)).count();
}

// Game thread: the screen with the controller.
std::atomic<uint32_t> g_focus{0};
std::atomic<Kind> g_focus_kind{Kind::kNone};
std::atomic<int64_t> g_focus_at{0};
// Render thread: the last full-screen menu camera.
std::atomic<int64_t> g_camera_at{0};
// Game thread: when Autovista last had the controller.
std::atomic<int64_t> g_autovista_at{0};
// The car view with the controller, and when (its FREE LOOK, the screen's byte +521 - X, action 0x7E,
// flips it in its input sub_82512EA8, 0x825131C4; its constructor sub_824C0C30 sets it to 1, so 1 is the car view as
// it opens and 0 is FREE LOOK - read the other way round in earlier builds).
std::atomic<const uint8_t*> g_input_base{nullptr};
std::atomic<uint32_t> g_car_view{0};
std::atomic<int64_t> g_car_view_at{0};
constexpr uint32_t kCarViewFreeLook = 521;

std::mutex g_mutex;  // on / off
std::atomic<bool> g_on{false};
std::atomic<float> g_focal_distance{5.0f};  // this camera's, while on (render thread)
std::atomic<float> g_near_clip{0.1f};       // the near plane drawn with, while on
std::atomic<int64_t> g_on_at{0};             // when this camera went on
std::atomic<uint32_t> g_on_screen{0};
bool g_blocking = false;  // a host_input::HideFromGame held (under g_mutex)

// Game thread: the label.
uint32_t g_label = 0;















struct Vec {
  float x = 0, y = 0, z = 0;
};
Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator*(Vec a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec Cross(Vec a, Vec b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
Vec Norm(Vec a) {
  const float l = std::sqrt(Dot(a, a));
  return l > 1e-9f ? a * (1.0f / l) : Vec{0, 0, 1};
}

float LoadFloat(const uint8_t* base, uint32_t address) {
  const uint32_t v = Load32(base, address);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}
void StoreFloat(uint8_t* base, uint32_t address, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  Store32(base, address, v);
}

// Render thread: the pose.
struct Pose {
  Vec eye;
  float yaw = 0, pitch = 0, roll = 0, fov = 55;  // degrees
  bool rolled = false;  // the player has rolled: the roll stays, the game's no longer eases out
  float limit_radius = kRoomRadius, limit_top = kCeiling, limit_floor = kFloor;
};
Pose g_pose;



int64_t g_last_update = 0;
uint16_t g_previous_buttons = 0;
int64_t g_logged_at = 0;

void Axes(const Pose& p, Vec* x, Vec* y, Vec* z) {
  const float yaw = p.yaw / kDeg, pitch = p.pitch / kDeg, roll = p.roll / kDeg;
  *z = {std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw)};
  const Vec x0 = Norm(Cross(Vec{0, 1, 0}, *z));
  const Vec y0 = Cross(*z, x0);
  *x = x0 * std::cos(roll) + y0 * std::sin(roll);
  *y = y0 * std::cos(roll) + x0 * -std::sin(roll);
}

void TurnOff(const char* why) {
  std::lock_guard lock(g_mutex);
  if (!g_on.exchange(false)) return;



  renderer::exec::g_hide_hud_camera.store(false, std::memory_order_relaxed);  // the game's UI back
  if (g_blocking) {
    fm4::host_input::ShowToGame();  // what is still held stays hidden from the game until let go
    g_blocking = false;
  }
  REXLOG_INFO("[extreme camera] off ({})", why);
}

// The room's floor at a distance from the origin.
float FloorAt(float r) {
  return kFloor + std::max(0.0f, r - kFlatFloorRadius) * kFloorRise;
}

// Keeps the eye in the room; limits the game's own camera already passed are kept as they were
// when this camera started, so starting never jumps.
void Confine(Pose& p) {










  const float r = std::hypot(p.eye.x, p.eye.z);
  if (r > p.limit_radius) {
    p.eye.x *= p.limit_radius / r;
    p.eye.z *= p.limit_radius / r;
  }
  const float floor = std::min(FloorAt(std::min(r, p.limit_radius)), p.limit_floor);
  p.eye.y = std::clamp(p.eye.y, floor, p.limit_top);
}

void TurnOn(const uint8_t* base, uint32_t params, uint32_t screen, Kind kind) {
  float m[16];
  for (int i = 0; i < 16; ++i) m[i] = LoadFloat(base, params + kView + 4 * i);
  const Vec x{m[0], m[4], m[8]}, y{m[1], m[5], m[9]}, z{m[2], m[6], m[10]};
  Pose p;
  p.eye = (x * m[12] + y * m[13] + z * m[14]) * -1.0f;
  const Vec f = Norm(z);
  p.yaw = std::atan2(f.x, f.z) * kDeg;
  p.pitch = std::asin(std::clamp(f.y, -1.0f, 1.0f)) * kDeg;
  const Vec x0 = Norm(Cross(Vec{0, 1, 0}, f)), y0 = Cross(f, x0);
  p.roll = std::atan2(Dot(x, y0), Dot(x, x0)) * kDeg;
  p.fov = std::clamp(LoadFloat(base, params + kFov), kMinFov, kMaxFov);
  const float r = std::hypot(p.eye.x, p.eye.z);
  p.limit_radius = std::max(kRoomRadius, r);
  p.limit_top = std::max(kCeiling, p.eye.y);
  p.limit_floor = std::min(FloorAt(std::min(r, kRoomRadius)), p.eye.y);
  {
    std::lock_guard lock(g_mutex);
    if (g_on) return;
    g_pose = p;
    g_last_update = Ticks();
    g_on_screen = screen;
    if (!g_blocking) {
      fm4::host_input::HideFromGame();  // not BlockGuest: that would idle this camera's own ReadPads
      g_blocking = true;
    }
    g_on_at = Ticks();
    g_on = true;
    // The game's UI hidden while on (its own flag, set once, exec\hud.h).



    renderer::exec::g_hide_hud_camera.store(true, std::memory_order_relaxed);
  }
  REXLOG_INFO("[extreme camera] on in the {} (screen {:08X}): eye {:.2f} {:.2f} {:.2f}, yaw {:.1f}, "
              "pitch {:.1f}, roll {:.1f}, fov {:.1f}", Name(kind), screen, p.eye.x, p.eye.y, p.eye.z,
              p.yaw, p.pitch, p.roll, p.fov);
}

float Stick(int16_t v) {
  const float a = std::clamp(float(v) / 32767.0f, -1.0f, 1.0f);
  if (std::abs(a) < kDeadZone) return 0.0f;
  const float t = (std::abs(a) - kDeadZone) / (1.0f - kDeadZone);
  return std::copysign(t * t, a);  // fine control near the centre
}

void Fly(Pose& p, const fm4::host_input::PadState& pad, float dt) {
  using namespace rex::input;
  const float zoom = std::tan(p.fov * 0.5f / kDeg) / std::tan(27.5f / kDeg);  // slower zoomed in
  p.yaw += Stick(pad.right_x) * kYawSpeed * zoom * dt;
  p.pitch = std::clamp(p.pitch + Stick(pad.right_y) * kPitchSpeed * zoom * dt, -85.0f, 85.0f);
  p.yaw = std::remainder(p.yaw, 360.0f);
  float roll_change = 0;
  if (pad.buttons & X_INPUT_GAMEPAD_DPAD_LEFT) roll_change += kRollSpeed;
  if (pad.buttons & X_INPUT_GAMEPAD_DPAD_RIGHT) roll_change -= kRollSpeed;
  if (roll_change != 0.0f) p.rolled = true;
  if (p.rolled) {
    p.roll = std::remainder(p.roll + roll_change * dt, 360.0f);
  } else {
    p.roll *= std::exp(-4.0f * dt);  // the game's roll eases out
    if (std::abs(p.roll) < 0.05f) p.roll = 0.0f;
  }
  const float yaw = p.yaw / kDeg;
  const Vec forward{std::sin(yaw), 0, std::cos(yaw)}, right{std::cos(yaw), 0, -std::sin(yaw)};
  float speed = kMoveSpeed;



  p.eye = p.eye + forward * (Stick(pad.left_y) * speed * dt) + right * (Stick(pad.left_x) * speed * dt);
  const float climb = (float(pad.right_trigger) - float(pad.left_trigger)) / 255.0f;
  p.eye.y += climb * std::abs(climb) * kClimbSpeed * dt;
  float fov_change = 0;
  if (pad.buttons & X_INPUT_GAMEPAD_DPAD_DOWN) fov_change += kZoomSpeed;
  if (pad.buttons & X_INPUT_GAMEPAD_DPAD_UP) fov_change -= kZoomSpeed;
  p.fov = std::clamp(p.fov + fov_change * dt, kMinFov, kMaxFov);
  Confine(p);
}

void Write(uint8_t* base, uint32_t params, const Pose& p) {
  Vec x, y, z;
  Axes(p, &x, &y, &z);
  const Vec e = p.eye;
  const float m[16] = {x.x, y.x, z.x, 0, x.y, y.y, z.y, 0, x.z, y.z, z.z, 0,
                       -Dot(x, e), -Dot(y, e), -Dot(z, e), 1};
  for (int i = 0; i < 16; ++i) StoreFloat(base, params + kView + 4 * i, m[i]);
  StoreFloat(base, params + kFov, p.fov);
  const float near_clip = std::min(LoadFloat(base, params + kNear), kNearClip);
  StoreFloat(base, params + kNear, near_clip);
  g_near_clip.store(near_clip, std::memory_order_relaxed);
}

// The drawn car as a box, from CCarPresentation::SetTireTransform (sub_822E4DC8, game\debug_camera.cpp
// for the layout: the body's world matrix at +0x50, rows right / up / back / position; wheel i's at
// +0x90 + i * 0x40): the wheels' footprint, grown by a tyre's width, the overhangs and a roof.
struct CarBox {
  Vec centre, axis[3], half;
  int64_t at = 0;
};
std::mutex g_car_mutex;
CarBox g_car;            // the last complete one (under g_car_mutex)
uint32_t g_car_pres = 0;  // the presentation whose wheels are being gathered (under g_car_mutex)
Vec g_wheels[4];
unsigned g_wheel_mask = 0;
constexpr float kTyreHalfWidth = 0.15f, kOverhang = 0.85f, kWheelRadius = 0.33f, kCarHeight = 1.35f;

Vec LoadVec(const uint8_t* base, uint32_t address) {
  return {LoadFloat(base, address), LoadFloat(base, address + 4), LoadFloat(base, address + 8)};
}

bool CurrentCar(CarBox* out) {
  std::lock_guard lock(g_car_mutex);
  // While this camera is on the slide show is paused and with it the car's placing, whose tyre transforms
  // feed this: the car stands still, so the box from before stays good.
  const int64_t since = g_on.load(std::memory_order_relaxed) ? g_on_at.load(std::memory_order_relaxed) : Ticks();
  if (!g_car.at || since - g_car.at > Ms(1000)) return false;
  *out = g_car;
  return true;
}

// The ray's entry and exit distances through the box (false if it misses).
bool RayBox(const CarBox& box, Vec eye, Vec dir, float* t_in, float* t_out) {
  float lo = -1e9f, hi = 1e9f;
  const float half[3] = {box.half.x, box.half.y, box.half.z};
  for (int i = 0; i < 3; ++i) {
    const float o = Dot(eye + box.centre * -1.0f, box.axis[i]), d = Dot(dir, box.axis[i]);
    if (std::abs(d) < 1e-6f) {
      if (std::abs(o) > half[i]) return false;
      continue;
    }
    float a = (-half[i] - o) / d, b = (half[i] - o) / d;
    if (a > b) std::swap(a, b);
    lo = std::max(lo, a);
    hi = std::min(hi, b);
  }
  if (lo > hi || hi <= 0.0f) return false;
  *t_in = lo;
  *t_out = hi;
  return true;
}

// The distance to focus at along the view: into the car when it is in front (the box is a little
// larger than the body: half way through it, at most 1 m past its near side), half way to its far
// side when the camera is in it, else the car's distance along the view.
float FocusOnCar(Vec eye, Vec dir) {
  CarBox car;
  if (!CurrentCar(&car)) {
    car.centre = {0, 0.6f, 0};  // the homespaces' car stands at the origin
    const float along = Dot(car.centre + eye * -1.0f, dir);
    return std::max(0.3f, along);
  }
  float t_in, t_out;
  if (RayBox(car, eye, dir, &t_in, &t_out)) {
    if (t_in <= 0.0f) return std::clamp(t_out * 0.5f, 0.3f, 1.5f);  // inside the car
    return t_in + std::min(1.0f, (t_out - t_in) * 0.5f);
  }
  const Vec to = car.centre + eye * -1.0f;
  const float along = Dot(to, dir);
  return along > 0.3f ? along : std::max(0.3f, std::sqrt(Dot(to, to)));
}

// What is at the centre of the picture: the car, else the room - its floor (y = 0), the dome's wall
// (~10.5 m, The Hangar's and the Mountain Pass's) or its top.
constexpr float kDomeRadius = 10.5f, kDomeTop = 9.5f;
float FocusAtCentre(Vec eye, Vec dir) {
  float best = 1e9f;
  CarBox car;
  float t_in, t_out;
  if (CurrentCar(&car) && RayBox(car, eye, dir, &t_in, &t_out)) {
    best = t_in <= 0.0f ? std::clamp(t_out * 0.5f, 0.3f, 1.5f) : t_in + std::min(1.0f, (t_out - t_in) * 0.5f);
  }
  if (dir.y < -1e-4f) best = std::min(best, -eye.y / dir.y);
  if (dir.y > 1e-4f) best = std::min(best, (kDomeTop - eye.y) / dir.y);
  const float a = dir.x * dir.x + dir.z * dir.z;
  if (a > 1e-6f) {
    const float b = eye.x * dir.x + eye.z * dir.z;
    const float c = eye.x * eye.x + eye.z * eye.z - kDomeRadius * kDomeRadius;
    const float disc = b * b - a * c;
    if (disc >= 0.0f) {
      const float t = (-b + std::sqrt(disc)) / a;
      if (t > 0.0f) best = std::min(best, t);
    }
  }
  return std::clamp(best, 0.3f, 50.0f);
}



































// Render thread: the focus while on.
enum class Focus { kCar, kHeld };
Focus g_focus_mode = Focus::kCar;
float g_held_distance = 5.0f;

// The screen with the controller (sub_82985620's walk); 0 when none gets the input.
uint32_t InputScreen(const uint8_t* base, uint32_t screen) {
  if (!Plausible(screen) || !base[screen + kScreenActive]) return 0;
  for (int depth = 0; depth < 16; ++depth) {
    if (base[screen + kScreenNoInput1] || base[screen + kScreenNoInput2]) return 0;
    const uint32_t child = Load32(base, screen + kScreenChild);
    if (!child) return screen;
    if (!Plausible(child) || !base[child + kScreenActive]) return 0;
    screen = child;
  }
  return 0;
}

// The bar's index of this camera's Y item, or -1.
int FindLabel(const uint8_t* base, uint32_t source) {
  const uint32_t begin = Load32(base, source + kSourceBegin), end = Load32(base, source + kSourceEnd);
  if (!Plausible(begin) || end < begin || end - begin > 16 * kItemSize) return -1;
  for (uint32_t i = 0; begin + (i + 1) * kItemSize <= end; ++i) {
    const uint32_t item = begin + i * kItemSize;
    if (Load32(base, item + kItemKind) == kButtonY && Load32(base, item + kItemLabel) == g_label) {
      return int(i);
    }
  }
  return -1;
}

// Puts this camera's Y item in the bar or takes it out.
void Label(Guest& g, uint32_t bar, bool want, const char* where) {
  uint8_t* base = g.base();
  if (!Plausible(bar)) {
    static std::atomic<int> warned{0};
    if (REXCVAR_GET(fm4_extreme_camera_log) && warned.fetch_add(1) < 4) {
      REXLOG_WARN("[extreme camera] the {} has no button bar ({:08X})", where, bar);
    }
    return;
  }
  const uint32_t source = Load32(base, bar + kBarSource);
  if (!Plausible(source)) return;
  if (want && !g_label) g_label = g.String("EXTREME CAMERA");  // one reference, kept for good
  if (!g_label) return;
  const int index = FindLabel(base, source);
  if (want == (index >= 0)) return;
  if (want) {
    g.Call(sub_8263F978, {bar, kButtonY, g.Slot(g_label)});  // the item takes its own reference
  } else {
    g.Call(sub_82675388, {source, uint32_t(index)});
  }
  g.Reset();
  g.CallVirtual(bar + kBarList, kListRefresh, {bar + kBarList});
  if (REXCVAR_GET(fm4_extreme_camera_log)) {
    REXLOG_INFO("[extreme camera] Y EXTREME CAMERA {} the {} bar {:08X}", want ? "added to" : "taken off",
                where, bar);
  }
}

// The car view's button bar, found as its vtable +0xB0 (sub_824EBF80) finds it: the component
// COMPONENT_HELP_BUTTON_BAR by its name's hash, sub_824B93C8(screen, sub_82998C58(name)), which
// casts to the bar type (0 if none).
uint32_t CarViewBar(Guest& g, uint32_t screen) {
  const uint32_t hash = g.Call(sub_82998C58, {kCarViewBarName});
  return g.Call(sub_824B93C8, {screen, hash});
}

// Several screens take the input in one frame (the front end's background, a notification popup
// and the career home all do, seen): Y works while one of FM4ever's screens took it within 300 ms.
void OnInput(PPCContext& ctx, uint8_t* base, uint32_t screen) {
  const Kind kind = screen ? KindOf(base, screen) : Kind::kNone;
  const int64_t now = Ticks();
  const bool enabled = REXCVAR_GET(fm4_extreme_camera);
  const bool log = REXCVAR_GET(fm4_extreme_camera_log);
  static bool reported = false;  // the screen below was logged as having the controller
  if (kind != Kind::kNone) {
    if ((screen != g_focus.load(std::memory_order_relaxed) || !reported) && log) {
      REXLOG_INFO("[extreme camera] the {} (screen {:08X}) takes the controller", Name(kind), screen);
    }
    reported = true;
    g_focus.store(screen, std::memory_order_relaxed);
    g_focus_kind.store(kind, std::memory_order_relaxed);
    g_focus_at.store(now, std::memory_order_relaxed);
  }
  // Autovista (the keyboard's free-camera keys and mouse look there).
  if (screen && Load32(base, screen) == kAutovistaVtable) g_autovista_at.store(now, std::memory_order_relaxed);
  if (screen && Load32(base, screen) == kCarViewVtable) {
#if FM4EVER_DEV_TOOLS
    static uint32_t last_screen = 0;
    static uint8_t last_flag = 0;
    if (screen != last_screen || base[screen + kCarViewFreeLook] != last_flag) {
      last_screen = screen;
      last_flag = base[screen + kCarViewFreeLook];
      REXLOG_INFO("[keyboard] car view {:08X} has the controller, its FREE LOOK byte {}", screen, last_flag);
    }
#endif
    g_input_base.store(base, std::memory_order_relaxed);
    g_car_view.store(screen, std::memory_order_relaxed);
    g_car_view_at.store(now, std::memory_order_relaxed);
  }
  const bool ours = now - g_focus_at.load(std::memory_order_relaxed) <= Ms(300);
  if (!ours && reported) {
    reported = false;
    if (log) REXLOG_INFO("[extreme camera] none of its screens has the controller");
  }



  if (g_on) {
    if (!ours || g_focus.load(std::memory_order_relaxed) != g_on_screen) {
      TurnOff("its screen lost the controller");
    } else if (now - g_camera_at.load(std::memory_order_relaxed) > Ms(500)) {
      TurnOff("the 3D scene ended");
    }
  }
  if (kind == Kind::kCarView) {
    Guest g(ctx, base);
    Label(g, CarViewBar(g, screen), enabled, Name(kind));
  }
}

}  // namespace

// CUI4AnimatedCamera::Update (vtable 0x8202D530 slot 1): the menu scenes' slide show of camera cuts
// (Media\Camera\HomeSpaceCams.xml) - every frame it plays the cut on by 1/60 s ([this+0x120] vtable
// +0xC) and, with +0x12D set, places the car at the cut's CarPositioning (sub_824B9B30). The career
// home always plays it, the car views after about 9 s without input. While this camera is on it is paused:
// the car stays where it stood, no cut fades to black under this camera, and the game's camera
// carries on from where it was when this camera ends.
REX_EXTERN(__imp__sub_824BDCA0);
REX_HOOK_RAW(sub_824BDCA0) {
  if (g_on.load(std::memory_order_relaxed)) return;



  __imp__sub_824BDCA0(ctx, base);
}

// The depth of field's focus. The menu cameras' cuts carry it (PostEffectsAnim FocalDistance /
// FocalLength / FocalMaxBlur), and every frame the game hands its camera's post-effect settings to the
// render thread: CRenderThreadLink's deferred ApplyPostEffectsSettingsFromCamera, whose render-thread
// side sub_822A1930 (r4 = the call's copy, its 0x80-byte payload from +0x10) passes them on to the
// renderer's vtable +0x64. The payload's floats 4, 5, 6 are the focal distance (m), length and maximum
// blur (9.05 / 33.85 / 5.0 in a career home cut, a HomeSpaceCams.xml key). While this camera
// is on the distance is this camera's: only this frame's copy changes, so the game's focus is back as it was
// the frame this camera ends.
constexpr uint32_t kFocalDistance = 0x10 + 0x10;
REX_EXTERN(__imp__sub_822A1930);
REX_HOOK_RAW(sub_822A1930) {
  if (g_on.load(std::memory_order_relaxed) && ctx.r4.u32 && REXCVAR_GET(fm4_extreme_camera_focus)) {
    StoreFloat(base, ctx.r4.u32 + kFocalDistance, g_focal_distance.load(std::memory_order_relaxed));
  }





  __imp__sub_822A1930(ctx, base);
}

// The post effects' camera state: CRenderThreadLink's deferred UpdatePostEffectsCameraState, render
// side sub_822A1A28 (r4 = the call's copy, its 0x60-byte payload from +0x10; the renderer's vtable
// +0x60): near, far, the eye, forward, up, the FOV (0.3, 7500, ...). The depth of
// field turns the depth buffer back into metres with that near plane, so with this camera's (0.1 m, to look
// into the car) the game's 0.3 put everything three times as far: focusing at 3.5 m blurred a car 3.5 m
// away (a sweep of the focal distance at a fixed camera, sharpest at 8-12 m). While this camera is
// on the state's near plane is the one drawn with.
REX_EXTERN(__imp__sub_822A1A28);
REX_HOOK_RAW(sub_822A1A28) {
  if (g_on.load(std::memory_order_relaxed) && ctx.r4.u32 && REXCVAR_GET(fm4_extreme_camera_focus)) {
    StoreFloat(base, ctx.r4.u32 + 0x10, g_near_clip.load(std::memory_order_relaxed));
  }
  __imp__sub_822A1A28(ctx, base);
}
// The scenes' fades to black between cuts: CRenderThreadLink's deferred SetCombineFade (game side
// sub_822B2C30, a colour and amount in v1), render side sub_822A19A8 (r3 = the renderer, r4 = the
// call's copy, the vector at +0x10) -> the renderer's vtable +0xC0. The slide show sends it every frame
// (the amount, w, 0 between fades; seen 0.25 and 0.70 in a cut's fade). Paused, it sends
// none, so a fade under way when this camera went on stayed on the screen: while this camera is on the renderer is
// told every frame that there is none.
REX_EXTERN(__imp__sub_822A19A8);
std::atomic<uint32_t> g_fade_renderer{0};
REX_HOOK_RAW(sub_822A19A8) {
  g_fade_renderer.store(ctx.r3.u32, std::memory_order_relaxed);
  __imp__sub_822A19A8(ctx, base);
}

namespace {
void ClearFade(const PPCContext& parent, uint8_t* base) {
  const uint32_t renderer = g_fade_renderer.load(std::memory_order_relaxed);
  if (!Plausible(renderer)) return;
  const uint32_t vtable = Load32(base, renderer);
  if (vtable < 0x82000000u || vtable >= 0x83000000u) return;
  PPCContext c{};
  c.r13 = parent.r13;
  c.fpscr = parent.fpscr;
  c.r1.u32 = ((parent.r1.u32 - 0x200) & ~0xFu) - 0x100;
  c.r3.u64 = renderer;
  c.v1 = {};  // colour black, amount 0
  rex::runtime::ResolveIndirectFunction(Load32(base, vtable + 0xC0))(c, base);
}
}  // namespace
// The UI hands the input to a screen (r3; r4 = the input) - down its child chain. Photo mode's full-screen
// view (game\photo_hud.cpp) looks before and after the game handles it.
REX_HOOK_RAW(sub_82985620) {
  const uint32_t root = ctx.r3.u32;
  const uint32_t screen = InputScreen(base, root);
  fm4::photo_hud::BeforeInput(ctx, base, root, screen, ctx.r4.u32);
  __imp__sub_82985620(ctx, base);
  fm4::photo_hud::AfterInput(base, screen);
  OnInput(ctx, base, screen);



}

namespace fm4::extreme_camera {

bool On() { return g_on.load(std::memory_order_relaxed); }

































// In FREE LOOK the car view may take no input (its UI is hidden), so the screen is the last car view that had the
// controller, still a car view (its vtable), with FREE LOOK on (+521 0), its 3D scene drawn within the last half
// second, and no other screen of FM4ever's (the career home) with the controller since.
bool CarViewFreeLook() {
  const int64_t at = g_car_view_at.load(std::memory_order_relaxed);
  const uint8_t* base = g_input_base.load(std::memory_order_relaxed);
  const uint32_t screen = g_car_view.load(std::memory_order_relaxed);
  if (!at || !base || !screen || g_on.load(std::memory_order_relaxed)) return false;
  const int64_t now = Ticks();
  const uint32_t focus = g_focus.load(std::memory_order_relaxed);
  const int64_t focus_at = g_focus_at.load(std::memory_order_relaxed);
  const bool other = focus && focus != screen && focus_at > at;
  const bool car_view = Load32(base, screen) == kCarViewVtable;
  const uint8_t flag = base[screen + kCarViewFreeLook];
  const int64_t camera_age = now - g_camera_at.load(std::memory_order_relaxed);
  const bool on = !other && car_view && flag == 0 && camera_age <= Ms(500);
#if FM4EVER_DEV_TOOLS
  // Each change, with what decided it (the FREE LOOK keys still went 1-5 s in).
  static std::atomic<int> logged{-1};
  if (logged.exchange(on ? 1 : 0) != (on ? 1 : 0)) {
    const auto ms = [](int64_t ticks) {
      return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::duration(ticks)).count();
    };
    REXLOG_INFO("[keyboard] car view {:08X} FREE LOOK {}: still a car view {}, FREE LOOK byte {}, its 3D scene "
                "drawn {} ms ago, its last input {} ms ago, another screen of ours with the controller {} ("
                "{:08X}, {} ms ago)",
                screen, on ? "on" : "off", car_view ? "yes" : "no", flag, ms(camera_age), ms(now - at),
                other ? "yes" : "no", focus, ms(now - focus_at));
  }
#endif
  return on;
}

bool AutovistaHasInput() {
  const int64_t at = g_autovista_at.load(std::memory_order_relaxed);
  return at && Ticks() - at <= Ms(300);
}


































































void OnMenuCamera(PPCContext& ctx, uint8_t* base, uint32_t params) {
  if (Load32(base, params + kViewportW) != 1280 || Load32(base, params + kViewportH) != 720) return;
  const int64_t now = Ticks();
  g_camera_at.store(now, std::memory_order_relaxed);
  fm4::host_input::PadState pad;
  fm4::host_input::ReadPads(&pad);
  const uint16_t pressed = uint16_t(pad.buttons & ~g_previous_buttons);
  g_previous_buttons = pad.buttons;
  using namespace rex::input;
  bool garage = false;  // flying in a room of the unreleased features







  if (garage) {
  } else if (!g_on) {
    if (!(pressed & X_INPUT_GAMEPAD_Y) || !REXCVAR_GET(fm4_extreme_camera)) return;
    const uint32_t screen = g_focus.load(std::memory_order_relaxed);
    const Kind kind = g_focus_kind.load(std::memory_order_relaxed);
    if (!screen || kind == Kind::kNone || fm4::benchmark::Active() ||
        now - g_focus_at.load(std::memory_order_relaxed) > Ms(250)) {
      return;
    }
    TurnOn(base, params, screen, kind);
    if (!g_on) return;
    g_focus_mode = Focus::kCar;
  } else if (!REXCVAR_GET(fm4_extreme_camera)) {
    TurnOff("the setting is OFF");
    return;
  } else if (pressed & (X_INPUT_GAMEPAD_Y | X_INPUT_GAMEPAD_B)) {
    TurnOff(pressed & X_INPUT_GAMEPAD_Y ? "Y" : "B");
    return;
  }
  // The guest's frames come at 30 (or 60) a second; a stall is not a leap.



  const float dt = std::clamp(float(std::chrono::duration<double>(Clock::duration(now - g_last_update))
                                        .count()),
                              0.0f, 0.1f);
  g_last_update = now;
  Fly(g_pose, pad, dt);
  Write(base, params, g_pose);
  // The focus: on the car, or (X) held at what is at the centre of the picture; X again, the car.
  Vec x, y, view;
  Axes(g_pose, &x, &y, &view);
  if (pressed & X_INPUT_GAMEPAD_X) {
    if (g_focus_mode == Focus::kCar) {
      g_focus_mode = Focus::kHeld;
      g_held_distance = FocusAtCentre(g_pose.eye, view);



    } else {
      g_focus_mode = Focus::kCar;
    }
    REXLOG_INFO("[extreme camera] focus: {}", g_focus_mode == Focus::kCar
                                                   ? std::string("on the car")
                                                   : fmt::format("held at {:.2f} m", g_held_distance));
  }
  float on_car = FocusOnCar(g_pose.eye, view);



  g_focal_distance.store(g_focus_mode == Focus::kHeld ? g_held_distance : on_car, std::memory_order_relaxed);
  ClearFade(ctx, base);
  if (REXCVAR_GET(fm4_extreme_camera_log) && now - g_logged_at > Ms(1000)) {
    g_logged_at = now;
    REXLOG_INFO("[extreme camera] eye {:.2f} {:.2f} {:.2f} yaw {:.1f} pitch {:.1f} roll {:.1f} fov {:.1f}",
                g_pose.eye.x, g_pose.eye.y, g_pose.eye.z, g_pose.yaw, g_pose.pitch, g_pose.roll,
                g_pose.fov);
    REXLOG_INFO("[extreme camera] focal distance {:.2f} m", g_focal_distance.load());
  }
}

void OnTireTransform(const uint8_t* base, uint32_t pres, uint32_t wheel) {
  if (!REXCVAR_GET(fm4_extreme_camera) || !Plausible(pres) || wheel > 3) return;
  std::lock_guard lock(g_car_mutex);
  if (pres != g_car_pres) {
    g_car_pres = pres;
    g_wheel_mask = 0;
  }
  g_wheels[wheel] = LoadVec(base, pres + 0x90 + wheel * 0x40 + 48);
  g_wheel_mask |= 1u << wheel;
  if (g_wheel_mask != 0xF) return;
  g_wheel_mask = 0;
  Vec axis[3];
  for (int r = 0; r < 3; ++r) axis[r] = Norm(LoadVec(base, pres + 0x50 + 16 * r));
  const Vec origin = LoadVec(base, pres + 0x50 + 48);
  float x = 0, y_low = 1e9f, z_low = 1e9f, z_high = -1e9f;
  for (const Vec& w : g_wheels) {
    const Vec d = w + origin * -1.0f;
    x = std::max(x, std::abs(Dot(d, axis[0])));
    y_low = std::min(y_low, Dot(d, axis[1]));
    const float z = Dot(d, axis[2]);
    z_low = std::min(z_low, z);
    z_high = std::max(z_high, z);
  }
  if (REXCVAR_GET(fm4_extreme_camera_log)) {
    static int64_t logged = 0;
    if (Ticks() - logged > Ms(2000)) {
      logged = Ticks();
      REXLOG_INFO("[extreme camera] car {:08X}: origin {:.2f} {:.2f} {:.2f}, wheels half track {:.2f}, "
                  "base {:.2f}..{:.2f}, low {:.2f}", pres, origin.x, origin.y, origin.z, x, z_low, z_high,
                  y_low);
    }
  }
  if (x < 0.3f || x > 1.5f || z_high - z_low < 1.0f || z_high - z_low > 6.0f) return;  // not a car
  const float ground = y_low - kWheelRadius;
  CarBox box;
  box.axis[0] = axis[0];
  box.axis[1] = axis[1];
  box.axis[2] = axis[2];
  box.half = {x + kTyreHalfWidth, kCarHeight * 0.5f, (z_high - z_low) * 0.5f + kOverhang};
  box.centre = origin + axis[1] * (ground + kCarHeight * 0.5f) + axis[2] * ((z_low + z_high) * 0.5f);
  box.at = Ticks();
  g_car = box;
}

}  // namespace fm4::extreme_camera
