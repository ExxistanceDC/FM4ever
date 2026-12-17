// Unit test of the keyboard and mouse pad (app\keyboard_pad.h), its binding table
// (app\key_bindings.h: the templates against the tables before it, overrides, the
// toml strings, bad lines, the lock-out rule, the pages' keys of stage 2 and
// app\imgui_keys.h), the race keys under the CONTROLLER page's 13 layouts and its
// swaps (app\drive_layout.h) and of the SDK keyboard driver's modifier rule (SDK
// patch 129, rex/input/mnk/bind_modifiers.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_keyboard_pad_test
//   out\fm4\fm4_keyboard_pad_test.exe        (exit code 0 = every case passed)
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <random>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include <rex/input/mnk/bind_modifiers.h>
#include <rex/input/mnk/wheel_presses.h>

#include "app/drive_layout.h"
#include "app/imgui_keys.h"
#include "app/key_bindings.h"
#include "app/keyboard_pad.h"

using namespace fm4::keyboard_pad;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    ++g_failed;
  }
}

bool Near(double a, double b, double tolerance = 1e-3) { return std::abs(a - b) <= tolerance; }

struct Keys {
  std::array<bool, 256> down{};
  Keys& Press(std::initializer_list<uint8_t> keys) {
    for (uint8_t k : keys) down[k] = true;
    return *this;
  }
  Keys& Release(std::initializer_list<uint8_t> keys) {
    for (uint8_t k : keys) down[k] = false;
    return *this;
  }
};

Input In(const Keys& keys, Context context, double seconds) {
  Input in;
  in.keys = keys.down.data();
  in.context = context;
  in.seconds = seconds;
  return in;
}

bool Same(const Binding& a, const Binding& b) {
  return a.key == b.key && a.buttons == b.buttons && a.axis == b.axis && a.direction == b.direction;
}

// The key's binding in a table (null if unbound).
const Binding* Find(Context context, Layout layout, uint8_t k) {
  for (const Binding& b : Bindings(context, layout)) {
    if (b.key == k) return &b;
  }
  return nullptr;
}

bool Is(Context context, Layout layout, uint8_t k, uint16_t buttons, Axis axis = Axis::kNone, int direction = 0) {
  const Binding* b = Find(context, layout, k);
  return b && b->buttons == buttons && b->axis == axis && (axis == Axis::kNone || b->direction == direction);
}

// Holds `keys` in a race for `total` seconds read `reads` times, from a fresh mapper.
Mapper HoldInRace(const Keys& keys, double total, int reads, const Options& options = {}, float speed = 0) {
  Mapper m;
  const Tuning tuning;
  Keys none;
  m.Update(In(none, Context::kRace, 0), options, tuning);  // in the race before the press
  for (int i = 0; i < reads; ++i) {
    Input in = In(keys, Context::kRace, total / reads);
    in.speed_kmh = speed;
    m.Update(in, options, tuning);
  }
  return m;
}

void TestBindings() {
  using key::Letter;
  using key::Numpad;
  const Layout np = Layout::kNumpad, nn = Layout::kNoNumpad;
  const Context race = Context::kRace, menu = Context::kMenu, cam = Context::kFreeCamera;
  // FM2023's default layout.
  Check(Is(race, np, Letter('W'), 0, Axis::kRightTrigger, 1), "numpad: W gas");
  Check(Is(race, np, Letter('S'), 0, Axis::kLeftTrigger, 1), "numpad: S brake");
  Check(Is(race, np, Letter('A'), 0, Axis::kLeftX, -1) && Is(race, np, Letter('D'), 0, Axis::kLeftX, 1),
        "numpad: A / D steer");
  Check(Is(race, np, Numpad(0), kA), "numpad: Num0 handbrake (A)");
  Check(Is(race, np, Numpad(9), kB) && Is(race, np, Numpad(7), kX), "numpad: Num9 / Num7 shift up / down");
  Check(Is(race, np, Numpad(8), kLeftShoulder), "numpad: Num8 clutch (LB)");
  Check(Is(race, np, key::kTab, kBack), "numpad: Tab camera");
  Check(Is(race, np, key::kEnter, 0, Axis::kRightY, 1), "numpad: Enter look forward");
  Check(Is(race, np, Numpad(2), kRightShoulder, Axis::kRightY, -1), "numpad: Num2 look back and straight back");
  Check(Is(race, np, Numpad(4), 0, Axis::kRightX, -1) && Is(race, np, Numpad(6), 0, Axis::kRightX, 1),
        "numpad: Num4 / Num6 look left / right");
  Check(Is(race, np, Letter('R'), kY) && Is(race, np, key::kEscape, kStart), "numpad: R rewind, Esc pause");
  Check(Is(race, np, key::kUp, kDpadUp) && Is(race, np, key::kDown, kDpadDown), "numpad: Up / Down telemetry");
  Check(Is(race, np, Letter('T'), kDpadUp), "numpad: T telemetry");
  Check(Is(race, np, Letter('H'), kRightThumb), "numpad: H heat / damage");
  // FM2023's "WASD No NumPad".
  Check(Is(race, nn, key::kSpace, kA), "no numpad: Space handbrake");
  Check(Is(race, nn, key::kPageDown, kB) && Is(race, nn, key::kPageUp, kX), "no numpad: PgDn / PgUp shifts");
  Check(Is(race, nn, key::kShift, kLeftShoulder), "no numpad: Shift clutch");
  Check(Is(race, nn, key::kEnter, kBack), "no numpad: Enter camera");
  Check(Is(race, nn, key::kUp, 0, Axis::kRightY, 1) && Is(race, nn, key::kDown, kRightShoulder, Axis::kRightY, -1),
        "no numpad: Up / Down look (no telemetry)");
  Check(Is(race, nn, Letter('T'), kDpadUp) && Is(race, nn, Letter('H'), kRightThumb), "no numpad: T and H");
  Check(!Find(race, nn, Numpad(0)), "no numpad: no numpad key");
  Check(Is(race, nn, key::kBackspace, kDpadDown), "no numpad: Backspace the D-pad's down (telemetry)");
  // Menus.
  Check(Is(menu, np, key::kEnter, kA) && Is(menu, np, key::kSpace, kA), "menu: Enter / Space A");
  Check(Is(menu, np, key::kEscape, kB) && Is(menu, np, key::kBackspace, kB) && Is(menu, np, key::kRightMouse, kB),
        "menu: Esc / Backspace / right mouse B");
  Check(Is(menu, np, Letter('F'), kX) && Is(menu, np, Letter('R'), kY), "menu: F X, R Y");
  Check(Is(menu, np, key::kLeftBracket, kLeftShoulder) && Is(menu, np, key::kRightBracket, kRightShoulder),
        "menu: [ ] bumpers");
  Check(Is(menu, np, Letter('C'), kBack) && Is(menu, np, Letter('V'), kStart), "menu: C Back, V Start");
  Check(Is(menu, np, key::kUp, kDpadUp) && Is(menu, np, Letter('W'), 0, Axis::kLeftY, 1), "menu: arrows, WASD");
  Check(std::equal(Bindings(menu, np).begin(), Bindings(menu, np).end(), Bindings(menu, nn).begin(),
                   Bindings(menu, nn).end(), Same),
        "menu: the same in both layouts");
  // Page Up / Page Down: the right stick's up / down (the follow-up, GitHub issue 65: the long lists).
  Check(Is(menu, np, key::kPageUp, 0, Axis::kRightY, 1) && Is(menu, np, key::kPageDown, 0, Axis::kRightY, -1),
        "menu: PgUp / PgDn the right stick's up / down");
  Check(Is(menu, np, Letter('I'), 0, Axis::kRightY, 1) && Is(menu, np, Letter('K'), 0, Axis::kRightY, -1),
        "menu: I / K still the right stick");
  // Free camera.
  Check(Is(cam, np, key::kPageUp, 0, Axis::kRightTrigger, 1) && Is(cam, np, key::kPageDown, 0, Axis::kLeftTrigger, 1),
        "camera: PgUp / PgDn up / down");
  Check(Is(cam, np, Letter('Z'), kDpadUp) && Is(cam, np, Letter('X'), kDpadDown), "camera: Z / X zoom");
  Check(Is(cam, np, Letter('Q'), kDpadLeft) && Is(cam, np, Letter('E'), kDpadRight), "camera: Q / E roll");
  Check(Is(cam, np, Letter('I'), 0, Axis::kRightY, 1) && Is(cam, np, key::kEnter, kA), "camera: IJKL, menu keys");
  // The car view's FREE LOOK: the arrows, W A S D and I J K L turn round the car, F leaves it.
  const Context look = Context::kCarLook;
  Check(Is(look, np, key::kLeft, 0, Axis::kRightX, -1) && Is(look, np, key::kRight, 0, Axis::kRightX, 1) &&
            Is(look, np, key::kUp, 0, Axis::kRightY, 1) && Is(look, np, key::kDown, 0, Axis::kRightY, -1),
        "car look: arrows turn round the car");
  Check(Is(look, np, Letter('J'), 0, Axis::kRightX, -1) && Is(look, np, Letter('F'), kX) &&
            Is(look, np, Letter('A'), 0, Axis::kRightX, -1) && Is(look, np, Letter('W'), 0, Axis::kRightY, 1) &&
            Is(look, np, key::kEscape, kB),
        "car look: IJKL, F, WASD, Esc");
  // No key twice in a table.
  for (Context c : {race, menu, cam, look}) {
    for (Layout l : {np, nn}) {
      std::set<uint8_t> seen;
      bool once = true;
      for (const Binding& b : Bindings(c, l)) once = seen.insert(b.key).second && once;
      Check(once, "a key bound once per table");
    }
  }
  // FM4ever's own keys stay free: F1-F12, Alt, Backtick.
  for (Context c : {race, menu, cam, look}) {
    for (Layout l : {np, nn}) {
      for (const Binding& b : Bindings(c, l)) {
        Check(!(b.key >= 0x70 && b.key <= 0x7B) && b.key != key::kAlt && b.key != 0xC0, "no F-key, Alt or backtick");
      }
    }
  }
}

void TestRamps() {
  const Tuning t;
  using key::Letter;
  // The pedals by the clock: 0.1 s of W is half a pedal however often it is read.
  for (int reads : {1, 6, 12, 25}) {
    const Mapper m = HoldInRace(Keys().Press({Letter('W')}), 0.1, reads);
    Check(Near(m.throttle(), 0.5f), "throttle 0.5 after 0.1 s at any read rate");
  }
  Check(Near(HoldInRace(Keys().Press({Letter('W')}), 0.5, 60).throttle(), 1.0f), "throttle full after 0.2 s");
  // Steering: full lock in 0.25 s, the same at 60 and 144 reads a second.
  Check(Near(HoldInRace(Keys().Press({Letter('D')}), 0.125, 8).steer(), 0.5f), "steer half at 0.125 s, 60 Hz");
  Check(Near(HoldInRace(Keys().Press({Letter('D')}), 0.125, 18).steer(), 0.5f), "steer half at 0.125 s, 144 Hz");
  Check(Near(HoldInRace(Keys().Press({Letter('A')}), 0.3, 18).steer(), -1.0f), "steer full left");
  // Return to the centre twice as fast; a reversal goes through the centre.
  Check(Near(StepAxis(1.0f, 0.0f, t.steer_speed, t.steer_return, 0.0625f), 0.5f), "return at 8 a second");
  Check(Near(StepAxis(1.0f, -1.0f, t.steer_speed, t.steer_return, 0.125f), 0.0f), "reversal: centre at 0.125 s");
  Check(Near(StepAxis(1.0f, -1.0f, t.steer_speed, t.steer_return, 0.25f), -0.5f), "reversal: then out at 4");
  Check(Near(StepAxis(0.0f, 0.0f, 4, 8, 1), 0.0f), "at rest stays");
  // Speed-sensitive steering: LOW gives 0.75 of the lock at 250 km/h, OFF the full lock.
  Check(Near(SteeringLock(1, 250), 0.75f) && Near(SteeringLock(1, 0), 1.0f), "LOW lock");
  Check(Near(SteeringLock(0, 300), 1.0f) && Near(SteeringLock(3, 125), 0.7f), "OFF and HIGH lock");
  Options low;  // LOW is the default
  Check(Near(HoldInRace(Keys().Press({Letter('D')}), 1.0, 60, low, 250).steer(), 0.75f), "full key at speed: 0.75");
  // The read cap: a stall of a second counts as 0.1 s, so no jump.
  Check(Near(HoldInRace(Keys().Press({Letter('W')}), 1.0, 1).throttle(), 0.5f), "a stall is held to 0.1 s");
}

void TestSteeringKeys() {
  using key::Letter;
  const Tuning t;
  const Options o;
  // Both steering keys held: the one pressed last wins.
  Mapper m;
  Keys k;
  m.Update(In(k, Context::kRace, 0), o, t);
  k.Press({Letter('A')});
  for (int i = 0; i < 30; ++i) m.Update(In(k, Context::kRace, 1.0 / 60), o, t);
  Check(Near(m.steer(), -1.0f), "A: full left");
  k.Press({Letter('D')});
  for (int i = 0; i < 30; ++i) m.Update(In(k, Context::kRace, 1.0 / 60), o, t);
  Check(Near(m.steer(), 1.0f), "A then D: right wins");
  k.Release({Letter('D')});
  for (int i = 0; i < 30; ++i) m.Update(In(k, Context::kRace, 1.0 / 60), o, t);
  Check(Near(m.steer(), -1.0f), "D let go, A still held: left");
}

void TestModifiers() {
  using namespace rex::input::mnk;
  // The SDK driver's rule: a bind without modifiers fires with Shift held ...
  Check(ModifiersMatch(0, kModShift, 0), "W with Shift held fires");
  Check(ModifiersMatch(0, kModShift | kModCtrl, 0), "W with Shift and Ctrl held fires");
  // ... unless the key's other bind takes Shift (the SDK's Up / Shift+Up).
  Check(!ModifiersMatch(0, kModShift, kModShift), "Up yields to Shift+Up");
  Check(ModifiersMatch(kModShift, kModShift, kModShift), "Shift+Up fires with Shift");
  Check(!ModifiersMatch(kModShift, 0, kModShift), "Shift+Up needs Shift");
  Check(ModifiersMatch(kModShift, kModShift | kModCtrl, kModShift), "Shift+Up with Ctrl too");
  Check(ModifiersMatch(0, 0, kModShift), "Up alone");
  // FM4ever's own mapping reads keys, not modifiers: Shift as the clutch leaves the pedals and steering working.
  using key::Letter;
  Options nn;
  nn.layout = Layout::kNoNumpad;
  Mapper m = HoldInRace(Keys().Press({key::kShift, Letter('W'), Letter('D')}), 0.1, 6, nn);
  Check(Near(m.throttle(), 0.5f) && m.steer() > 0.39f, "Shift held: W and D still work");
  Mapper m2;
  Keys k;
  m2.Update(In(k, Context::kRace, 0.016), nn, Tuning());
  k.Press({key::kShift, Letter('W')});
  const Pad pad = m2.Update(In(k, Context::kRace, 0.016), nn, Tuning());
  Check((pad.buttons & kLeftShoulder) != 0, "Shift is the clutch (LB)");
}

void TestContexts() {
  using key::Letter;
  const Tuning t;
  const Options o;
  // Esc pauses the race as Start; held on into the pause menu it is not B until pressed again.
  Mapper m;
  Keys k;
  m.Update(In(k, Context::kRace, 0.016), o, t);
  k.Press({key::kEscape});
  Check((m.Update(In(k, Context::kRace, 0.016), o, t).buttons & kStart) != 0, "Esc in a race: Start");
  Check(m.Update(In(k, Context::kMenu, 0.016), o, t).buttons == 0, "Esc still held in the pause menu: nothing");
  k.Release({key::kEscape});
  m.Update(In(k, Context::kMenu, 0.016), o, t);
  k.Press({key::kEscape});
  Check(m.Update(In(k, Context::kMenu, 0.016), o, t).buttons == kB, "Esc pressed again: B");
  // Enter picks a menu item that starts the drive; held into the race it is not look forward.
  Mapper e;
  Keys ke;
  ke.Press({key::kEnter});
  Check(e.Update(In(ke, Context::kMenu, 0.016), o, t).buttons == 0, "a key held at the first read: ignored");
  ke.Release({key::kEnter});
  e.Update(In(ke, Context::kMenu, 0.016), o, t);
  ke.Press({key::kEnter});
  Check(e.Update(In(ke, Context::kMenu, 0.016), o, t).buttons == kA, "Enter: A");
  Check(e.Update(In(ke, Context::kRace, 0.016), o, t).ry == 0, "Enter held into the race: no look");
  // The pedals carry on into a race: W held as the drive starts accelerates.
  Mapper w;
  Keys kw;
  w.Update(In(kw, Context::kMenu, 0.016), o, t);
  kw.Press({Letter('W')});
  w.Update(In(kw, Context::kMenu, 0.016), o, t);
  for (int i = 0; i < 6; ++i) w.Update(In(kw, Context::kRace, 1.0 / 60), o, t);
  Check(w.throttle() > 0.45f, "W held into the race: throttle");
  // Leaving the race lets go of the pedals.
  w.Update(In(kw, Context::kMenu, 0.016), o, t);
  Check(w.throttle() == 0.0f && w.steer() == 0.0f, "pedals and steering drop in a menu");
  // In a menu W is the left stick, digital.
  Keys kmenu;
  Mapper mm;
  mm.Update(In(kmenu, Context::kMenu, 0.016), o, t);
  kmenu.Press({Letter('W'), Letter('A')});
  const Pad p = mm.Update(In(kmenu, Context::kMenu, 0.016), o, t);
  Check(p.ly == 32767 && p.lx == -32767 && p.right_trigger == 0, "menu: W A the left stick, full");
  // The warning and title screens: Enter is START as well.
  Mapper s;
  Keys ks;
  s.Update(In(ks, Context::kMenu, 0.016), o, t);
  ks.Press({key::kEnter});
  Input start = In(ks, Context::kMenu, 0.016);
  start.start_screens = true;
  Check(s.Update(start, o, t).buttons == (kA | kStart), "title: Enter is A and START");
  start.start_screens = false;
  Check(s.Update(start, o, t).buttons == kA, "elsewhere: Enter is A");
}

void TestMouse() {
  const Tuning t;
  Options o;  // mouse look on, steering off
  // The speed by the clock: 600 px/s read at 60, 144 and 500 a second gives 600 px/s.
  for (int rate : {60, 144, 500}) {
    MouseSpeed s;
    for (int i = 0; i < rate / 2; ++i) s.Add(float(600.0 / rate), 0.0f, 1.0 / rate);
    Check(Near(s.x(), 600.0, 1.0), "mouse speed independent of the read rate");
  }
  // Two reads in one frame (the game's and the host's) do not halve it.
  {
    MouseSpeed s;
    for (int i = 0; i < 60; ++i) {
      s.Add(10.0f, 0.0f, 1.0 / 60);
      s.Add(0.0f, 0.0f, 0.0);
    }
    Check(Near(s.x(), 600.0, 1.0), "a second read in the same frame keeps the speed");
  }
  Check(LookStick(0, 1, 1500, 0.2) == 0.0f, "still mouse: no look");
  Check(LookStick(1500, 1, 1500, 0.2) == 1.0f && LookStick(-3000, 1, 1500, 0.2) == -1.0f, "full speed: full stick");
  Check(LookStick(375, 1, 1500, 0.2) > LookStick(150, 1, 1500, 0.2), "faster: more look");
  Check(Near(LookStick(375, 1, 1500, 0.0), 0.5f), "square root (the cameras square it)");
  Check(Near(LookStick(375, 2, 1500, 0.0), LookStick(750, 1, 1500, 0.0)), "sensitivity scales the speed");
  // In a free camera: the pointer is held and the mouse turns the right stick; same at 60 and 144 frames.
  Keys none;
  auto look = [&](int rate) {
    Mapper m;
    Pad pad;
    for (int i = 0; i < rate / 2; ++i) {
      Input in = In(none, Context::kFreeCamera, 1.0 / rate);
      in.mouse_captured = true;
      in.mouse_dx = float(600.0 / rate);
      in.mouse_dy = float(-300.0 / rate);  // up
      pad = m.Update(in, o, t);
    }
    return pad;
  };
  const Pad p60 = look(60), p144 = look(144);
  Check(p60.capture_mouse && p60.rx > 0 && p60.ry > 0, "free camera: mouse look right and up");
  Check(std::abs(p60.rx - p144.rx) <= 1 && std::abs(p60.ry - p144.ry) <= 1, "mouse look the same at 60 and 144");
  // Not held (the cursor over a menu): no look.
  {
    Mapper m;
    Input in = In(none, Context::kFreeCamera, 1.0 / 60);
    in.mouse_dx = 50;
    const Pad pad = m.Update(in, o, t);
    Check(pad.rx == 0 && pad.capture_mouse, "pointer not held yet: no look, but asked for");
  }
  // Mouse look off: no capture there; menus never capture; a race only with mouse steering.
  Options off;
  off.mouse_look = false;
  Mapper m1, m2, m3;
  Check(!m1.Update(In(none, Context::kFreeCamera, 0.016), off, t).capture_mouse, "mouse look off: free pointer");
  Check(!m2.Update(In(none, Context::kMenu, 0.016), o, t).capture_mouse, "menus: free pointer");
  Check(!m3.Update(In(none, Context::kRace, 0.016), o, t).capture_mouse, "race without mouse steering: free");
  Mapper m4;
  Input car = In(none, Context::kCarLook, 1.0 / 60);
  car.mouse_captured = true;
  car.mouse_dx = 20;
  const Pad car_pad = m4.Update(car, o, t);
  Check(car_pad.capture_mouse && car_pad.rx > 0, "car view free look: the mouse turns round the car");
}

void TestMouseSteering() {
  using key::Letter;
  const Tuning t;
  Options o;
  o.mouse_steering = true;
  o.speed_sensitivity = 0;
  Keys none;
  Mapper m;
  Input in = In(none, Context::kRace, 1.0 / 60);
  in.mouse_captured = true;
  Check(m.Update(in, o, t).capture_mouse, "mouse steering: the pointer is held in a race");
  in.mouse_dx = 250;  // half of steer_pixels
  in.seconds = 0.0;
  m.Update(in, o, t);
  Check(Near(m.steer(), 0.5f), "250 px: half lock");
  in.mouse_dx = 0;
  in.seconds = 0.3466 / 4;  // ln 2 / 2 in all: the spring halves it
  for (int i = 0; i < 4; ++i) m.Update(in, o, t);
  Check(Near(m.steer(), 0.25f, 0.01), "the centre spring");
  // A key overrides the mouse.
  Keys d;
  d.Press({Letter('A')});
  Input key_in = In(d, Context::kRace, 1.0 / 60);
  key_in.mouse_captured = true;
  key_in.mouse_dx = 400;  // right, while A steers left
  for (int i = 0; i < 40; ++i) m.Update(key_in, o, t);
  Check(Near(m.steer(), -1.0f), "keys override the mouse");
  // Full lock at most.
  Mapper big;
  Input far = In(none, Context::kRace, 0);
  far.mouse_captured = true;
  far.mouse_dx = 5000;
  big.Update(far, o, t);
  Check(Near(big.steer(), 1.0f), "the mouse wheel stops at full lock");
}

// ----: the binding table ------------------------------------------------------------------------

// The tables before the binding table (keyboard_pad.cpp's), copied as they were: the reference the
// templates must give back key for key.
namespace before {
using key::Letter;
using key::Numpad;
#define FM4_MENU_KEYS                                                                    \
  {key::kEnter, kA}, {key::kSpace, kA}, {key::kEscape, kB}, {key::kBackspace, kB},       \
      {key::kRightMouse, kB}, {Letter('F'), kX}, {Letter('R'), kY},                      \
      {key::kLeftBracket, kLeftShoulder}, {key::kRightBracket, kRightShoulder},          \
      {key::kMinus, 0, Axis::kLeftTrigger, 1}, {key::kNumpadSubtract, 0, Axis::kLeftTrigger, 1}, \
      {key::kEquals, 0, Axis::kRightTrigger, 1}, {key::kNumpadAdd, 0, Axis::kRightTrigger, 1},  \
      {Letter('C'), kBack}, {Letter('V'), kStart}, {key::kSemicolon, kLeftThumb},        \
      {key::kQuote, kRightThumb}, {key::kUp, kDpadUp}, {key::kDown, kDpadDown},          \
      {key::kLeft, kDpadLeft}, {key::kRight, kDpadRight},                                \
      {Letter('W'), 0, Axis::kLeftY, 1}, {Letter('S'), 0, Axis::kLeftY, -1},             \
      {Letter('A'), 0, Axis::kLeftX, -1}, {Letter('D'), 0, Axis::kLeftX, 1},             \
      {Letter('I'), 0, Axis::kRightY, 1}, {Letter('K'), 0, Axis::kRightY, -1},           \
      {Letter('J'), 0, Axis::kRightX, -1}, {Letter('L'), 0, Axis::kRightX, 1}
constexpr Binding kMenu[] = {{key::kPageUp, 0, Axis::kRightY, 1}, {key::kPageDown, 0, Axis::kRightY, -1},
                             FM4_MENU_KEYS};
constexpr Binding kFreeCamera[] = {
    {key::kPageUp, 0, Axis::kRightTrigger, 1}, {key::kPageDown, 0, Axis::kLeftTrigger, 1},
    {Letter('Z'), kDpadUp}, {Letter('X'), kDpadDown}, {Letter('Q'), kDpadLeft}, {Letter('E'), kDpadRight},
    FM4_MENU_KEYS};
constexpr Binding kCarLook[] = {
    {key::kUp, 0, Axis::kRightY, 1},    {key::kDown, 0, Axis::kRightY, -1},
    {key::kLeft, 0, Axis::kRightX, -1}, {key::kRight, 0, Axis::kRightX, 1},
    {key::kEnter, kA}, {key::kSpace, kA}, {key::kEscape, kB}, {key::kBackspace, kB}, {key::kRightMouse, kB},
    {Letter('F'), kX}, {Letter('R'), kY}, {key::kLeftBracket, kLeftShoulder}, {key::kRightBracket, kRightShoulder},
    {key::kMinus, 0, Axis::kLeftTrigger, 1}, {key::kNumpadSubtract, 0, Axis::kLeftTrigger, 1},
    {key::kEquals, 0, Axis::kRightTrigger, 1}, {key::kNumpadAdd, 0, Axis::kRightTrigger, 1},
    {key::kPageUp, 0, Axis::kRightTrigger, 1}, {key::kPageDown, 0, Axis::kLeftTrigger, 1},
    {Letter('C'), kBack}, {Letter('V'), kStart}, {key::kSemicolon, kLeftThumb}, {key::kQuote, kRightThumb},
    {Letter('W'), 0, Axis::kRightY, 1}, {Letter('S'), 0, Axis::kRightY, -1},
    {Letter('A'), 0, Axis::kRightX, -1}, {Letter('D'), 0, Axis::kRightX, 1},
    {Letter('I'), 0, Axis::kRightY, 1}, {Letter('K'), 0, Axis::kRightY, -1},
    {Letter('J'), 0, Axis::kRightX, -1}, {Letter('L'), 0, Axis::kRightX, 1}};
#undef FM4_MENU_KEYS
constexpr Binding kRaceNumpad[] = {
    {Letter('W'), 0, Axis::kRightTrigger, 1}, {Letter('S'), 0, Axis::kLeftTrigger, 1},
    {Letter('A'), 0, Axis::kLeftX, -1},       {Letter('D'), 0, Axis::kLeftX, 1},
    {Numpad(0), kA},                          {Numpad(9), kB},
    {Numpad(7), kX},                          {Numpad(8), kLeftShoulder},
    {key::kTab, kBack},                       {key::kEnter, 0, Axis::kRightY, 1},
    {Numpad(2), kRightShoulder, Axis::kRightY, -1},
    {Numpad(4), 0, Axis::kRightX, -1},        {Numpad(6), 0, Axis::kRightX, 1},
    {Letter('R'), kY},                        {key::kEscape, kStart},
    {key::kUp, kDpadUp},                      {key::kDown, kDpadDown},
    {Letter('T'), kDpadUp},                   {Letter('H'), kRightThumb},
};
constexpr Binding kRaceNoNumpad[] = {
    {Letter('W'), 0, Axis::kRightTrigger, 1}, {Letter('S'), 0, Axis::kLeftTrigger, 1},
    {Letter('A'), 0, Axis::kLeftX, -1},       {Letter('D'), 0, Axis::kLeftX, 1},
    {key::kSpace, kA},                        {key::kPageDown, kB},
    {key::kPageUp, kX},                       {key::kShift, kLeftShoulder},
    {key::kEnter, kBack},                     {key::kUp, 0, Axis::kRightY, 1},
    {key::kDown, kRightShoulder, Axis::kRightY, -1},
    {key::kLeft, 0, Axis::kRightX, -1},       {key::kRight, 0, Axis::kRightX, 1},
    {Letter('R'), kY},                        {key::kEscape, kStart},
    {Letter('T'), kDpadUp},                   {Letter('H'), kRightThumb},
    {key::kBackspace, kDpadDown},
};
std::span<const Binding> Table(Context context, Layout layout) {
  switch (context) {
    case Context::kRace:
      return layout == Layout::kNoNumpad ? std::span<const Binding>(kRaceNoNumpad)
                                         : std::span<const Binding>(kRaceNumpad);
    case Context::kFreeCamera:
      return kFreeCamera;
    case Context::kCarLook:
      return kCarLook;
    default:
      return kMenu;
  }
}
}  // namespace before

// What a key does in a table, all its entries together: the buttons, and each axis's push.
struct KeyEffect {
  uint16_t buttons = 0;
  std::array<int, 7> axes{};
  int entries = 0;
  bool operator==(const KeyEffect& o) const { return buttons == o.buttons && axes == o.axes && entries == o.entries; }
};

std::array<KeyEffect, 256> Effects(std::span<const Binding> table) {
  std::array<KeyEffect, 256> out{};
  for (const Binding& b : table) {
    KeyEffect& e = out[b.key];
    e.buttons |= b.buttons;
    if (b.axis != Axis::kNone) e.axes[size_t(b.axis)] += b.direction;
    ++e.entries;
  }
  return out;
}

int IndexOf(std::span<const Binding> table, uint8_t k) {
  for (size_t i = 0; i < table.size(); ++i) {
    if (table[i].key == k) return int(i);
  }
  return -1;
}

const char* ContextName(Context c) {
  switch (c) {
    case Context::kRace:
      return "race";
    case Context::kFreeCamera:
      return "free camera";
    case Context::kCarLook:
      return "car look";
    default:
      return "menus";
  }
}

// No override: every key in every context and both layouts does what it did before the table, key by key.
void TestSameAsBefore() {
  int keys_compared = 0, tables_in_order = 0;
  for (Context c : {Context::kMenu, Context::kRace, Context::kFreeCamera, Context::kCarLook}) {
    for (Layout l : {Layout::kNumpad, Layout::kNoNumpad}) {
      const std::span<const Binding> now = BindingSet::Defaults().Table(c, l), old = before::Table(c, l);
      const auto a = Effects(now), b = Effects(old);
      for (size_t k = 0; k < 256; ++k) {
        ++keys_compared;
        if (!(a[k] == b[k])) {
          std::printf("FAILED: %s, %s layout: key 0x%02zX differs from before\n", ContextName(c),
                      l == Layout::kNumpad ? "numpad" : "no-numpad", k);
          ++g_failed;
        }
      }
      // The same entries (the mapper reads each key's entries; their order matters only to the steering below).
      std::vector<Binding> x(now.begin(), now.end()), y(old.begin(), old.end());
      auto less = [](const Binding& p, const Binding& q) {
        return std::tie(p.key, p.buttons, p.axis, p.direction) < std::tie(q.key, q.buttons, q.axis, q.direction);
      };
      std::sort(x.begin(), x.end(), less);
      std::sort(y.begin(), y.end(), less);
      Check(std::equal(x.begin(), x.end(), y.begin(), y.end(), Same), "the same entries as before");
      if (std::equal(now.begin(), now.end(), old.begin(), old.end(), Same)) ++tables_in_order;
    }
  }
  // The race's steering: A before D, so with both pressed in one read D counts as pressed last, as before.
  for (Layout l : {Layout::kNumpad, Layout::kNoNumpad}) {
    const auto t = BindingSet::Defaults().Table(Context::kRace, l);
    Check(IndexOf(t, key::Letter('A')) < IndexOf(t, key::Letter('D')), "race: A before D, as before");
  }
  std::printf("binding table: %d keys compared with the tables before it (4 contexts x 2 layouts x 256), %d of 8 "
              "tables in the same order too\n",
              keys_compared, tables_in_order);
  // Both pressed in the same read: the right one, as before.
  Mapper m;
  Keys k;
  m.Update(In(k, Context::kRace, 0), Options(), Tuning());
  k.Press({key::Letter('A'), key::Letter('D')});
  for (int i = 0; i < 30; ++i) m.Update(In(k, Context::kRace, 1.0 / 60), Options(), Tuning());
  Check(Near(m.steer(), 1.0f), "A and D pressed together: right");
  // Every template is the default.
  Check(BindingSet::Defaults().IsDefault(Layout::kNumpad) && BindingSet::Defaults().IsDefault(Layout::kNoNumpad),
        "no override: the defaults");
}

BindingSet Make(std::initializer_list<std::pair<Group, const char*>> texts, std::vector<std::string>* problems) {
  Overrides o;
  for (const auto& [group, text] : texts) {
    std::vector<std::string> p = ParseOverrides(group, text, &o);
    if (problems) problems->insert(problems->end(), p.begin(), p.end());
  }
  return BindingSet(std::move(o), problems);
}

bool Does(const BindingSet& set, Context c, Layout l, uint8_t k, uint16_t buttons, Axis axis = Axis::kNone,
          int direction = 0) {
  const KeyEffect e = Effects(set.Table(c, l))[k];
  KeyEffect want;
  want.buttons = buttons;
  if (axis != Axis::kNone) want.axes[size_t(axis)] = direction;
  return e.buttons == want.buttons && e.axes == want.axes;
}

bool Unbound(const BindingSet& set, Context c, Layout l, uint8_t k) { return Effects(set.Table(c, l))[k].entries == 0; }

void TestOverrides() {
  using key::Letter;
  using key::Numpad;
  const Layout np = Layout::kNumpad, nn = Layout::kNoNumpad;
  const Context race = Context::kRace, menu = Context::kMenu, cam = Context::kFreeCamera, look = Context::kCarLook;
  std::vector<std::string> problems;
  // Gas on W and Up: Up leaves telemetry (its template key taken), T stays there.
  {
    const BindingSet s = Make({{Group::kRace, "accelerate=W,Up;handbrake=Space"}}, &problems);
    Check(problems.empty(), "good overrides: no problem");
    Check(Does(s, race, np, key::kUp, 0, Axis::kRightTrigger, 1), "Up is gas");
    Check(Does(s, race, np, Letter('T'), kDpadUp), "T still telemetry");
    Check(Does(s, race, np, key::kSpace, kA) && Unbound(s, race, np, Numpad(0)), "handbrake on Space, Num0 free");
    // The layout switch keeps the overrides; the other actions follow the new template.
    Check(Does(s, race, nn, key::kUp, 0, Axis::kRightTrigger, 1), "no numpad: Up is gas (not look forward)");
    Check(Does(s, race, nn, key::kPageDown, kB), "no numpad: the rest its own");
    Check(!s.IsDefault(np) && !s.IsDefault(nn), "an override: not the defaults");
    Check(Does(s, menu, np, key::kUp, kDpadUp), "the menus untouched");
    // Up held in a race: the throttle ramps as W's does.
    Mapper m;
    Keys k;
    Options o;
    o.bindings = &s;
    m.Update(In(k, race, 0), o, Tuning());
    k.Press({key::kUp});
    Pad pad;
    for (int i = 0; i < 6; ++i) pad = m.Update(In(k, race, 0.1 / 6), o, Tuning());
    Check(Near(m.throttle(), 0.5f) && !(pad.buttons & kDpadUp), "Up held: throttle, no telemetry");
  }
  // Unbound on purpose; a shared default key (Num2: look back and look straight back) split.
  {
    const BindingSet s = Make({{Group::kRace, "pause=;look_back=K"}}, &problems);
    Check(Unbound(s, race, np, key::kEscape), "pause= leaves Esc free");
    Check(s.Keys(Group::kRace, np, size_t(FindAction(Group::kRace, "pause"))).count == 0, "pause has no key");
    Check(Does(s, race, np, Numpad(2), kRightShoulder), "Num2 still look straight back, no longer look back");
    Check(Does(s, race, np, Letter('K'), 0, Axis::kRightY, -1), "K looks back");
  }
  // An override the same as the template is still the defaults.
  Check(Make({{Group::kRace, "handbrake=Numpad0"}}, nullptr).IsDefault(np), "template keys again: the defaults");
  // CAMERAS inherits MENUS: a menu key moved reaches the free camera; a camera key taken from the menus wins there.
  {
    const BindingSet s = Make({{Group::kMenus, "x=G"}, {Group::kCameras, "zoom_in=F"}}, &problems);
    Check(Does(s, menu, np, Letter('G'), kX) && Unbound(s, menu, np, Letter('F')), "menus: X on G, F free");
    Check(Does(s, cam, np, Letter('G'), kX), "free camera: X on G (inherited)");
    Check(Does(s, cam, np, Letter('F'), kDpadUp) && Unbound(s, cam, np, Letter('Z')), "free camera: zoom in on F");
    Check(Does(s, look, np, Letter('G'), kX), "car look: X on G (follows the menus)");
  }
  // The car view's FREE LOOK follows the menus' stick keys; its triggers follow CAMERAS' up / down.
  {
    const BindingSet s = Make({{Group::kMenus, "ls_up=Y"}, {Group::kCameras, "up=Home"}}, &problems);
    Check(Does(s, look, np, Letter('Y'), 0, Axis::kRightY, 1) && Unbound(s, look, np, Letter('W')),
          "car look: Y turns up, W free");
    Check(Does(s, look, np, key::kHome, 0, Axis::kRightTrigger, 1) && Unbound(s, look, np, key::kPageUp),
          "car look: Home is up");
    Check(Does(s, menu, np, key::kPageUp, 0, Axis::kRightY, 1), "menus: Page Up still lists");
  }
  Check(problems.empty(), "the overrides above: no problem");
  // Up to three keys; names in any case and the aliases; mouse buttons.
  {
    Overrides o;
    Check(ParseOverrides(Group::kMenus, " a = enter , SPACE,lmb ; b=Esc;rt=Equals", &o).empty(), "aliases read");
    Check(FormatOverrides(Group::kMenus, o) == "a=Return,Space,LMB;b=Escape;rt=Plus", "written with the SDK's names");
    const BindingSet s(o);
    Check(Does(s, menu, np, key::kLeftMouse, kA), "the left mouse button is A");
  }
}

void TestSaveFormat() {
  // Read, written, read again: the same overrides and the same text.
  const char* texts[][2] = {
      {"fm4_keys_race", "accelerate=W,Up;brake=S,Down,Numpad5;handbrake=Space;pause=;telemetry_down=Backspace"},
      {"fm4_keys_menu", "list_up=PageUp,Home;a=Return,Space,G;dpad_left=Left,Q;rs_right=L,Quote"},
      {"fm4_keys_camera", "up=Shift;zoom_in=Z,MMB;roll_right=E"},
  };
  const Group groups[] = {Group::kRace, Group::kMenus, Group::kCameras};
  for (size_t i = 0; i < 3; ++i) {
    Check(std::string(CvarName(groups[i])) == texts[i][0], "the context's toml key");
    Overrides a, b;
    Check(ParseOverrides(groups[i], texts[i][1], &a).empty(), "a saved line reads");
    const std::string written = FormatOverrides(groups[i], a);
    Check(written == texts[i][1], "written back as it was");
    Check(ParseOverrides(groups[i], written, &b).empty(), "the written line reads");
    bool same = true;
    for (size_t j = 0; j < a.actions[size_t(groups[i])].size(); ++j) {
      same = same && a.at(groups[i], j) == b.at(groups[i], j);
    }
    Check(same, "round trip: the same overrides");
  }
  Overrides none;
  Check(FormatOverrides(Group::kRace, none).empty() && none.Count() == 0, "no override: an empty string");
  Check(ParseOverrides(Group::kRace, "", &none).empty() && none.Count() == 0, "an empty string: no override");
  // Every named key reads back as itself; the reserved ones are refused.
  for (int k = 1; k < 256; ++k) {
    const std::string_view name = KeyName(uint8_t(k));
    if (name.empty()) continue;
    Check(ParseKey(name) == uint8_t(k), "a key's name reads back");
  }
  for (const char* name : {"F1", "F12", "F24", "Alt", "LWin", "RWin", "Apps", "PrintScreen", "Pause", "CapsLock",
                           "NumLock", "ScrollLock"}) {
    Check(ParseKey(name) && Reserved(*ParseKey(name)), "reserved");
  }
  for (const char* name : {"W", "Return", "Escape", "Shift", "Control", "Numpad0", "LMB", "RMB", "MMB"}) {
    Check(ParseKey(name) && !Reserved(*ParseKey(name)), "bindable");
  }
  // No template uses a reserved key.
  for (Group g : {Group::kMenus, Group::kRace, Group::kCameras}) {
    for (Layout l : {Layout::kNumpad, Layout::kNoNumpad}) {
      for (size_t i = 0; i < Actions(g).size(); ++i) {
        const KeyList keys = TemplateKeys(g, l, i);
        for (uint8_t k : keys.view()) Check(!Reserved(k) && !KeyName(k).empty(), "template keys");
      }
    }
  }
}

void TestMalformed() {
  using key::Letter;
  // Each bad entry is skipped with a line for the log; the good ones count; input keeps working.
  Overrides o;
  const std::vector<std::string> problems = ParseOverrides(
      Group::kRace,
      "bogus=W; accelerate=F5 ;brake=S,,Down;steer_left;handbrake=Space,Space;shift_up=A,B,C,D;camera=Foo;"
      "rewind=Backspace;rewind=P;;heat = H , J",
      &o);
  for (const std::string& p : problems) std::printf("  (log) %s\n", p.c_str());
  Check(problems.size() == 8, "eight bad entries, eight log lines");
  const auto at = [](const char* id) { return size_t(FindAction(Group::kRace, id)); };
  Check(!o.at(Group::kRace, at("accelerate")) && !o.at(Group::kRace, at("brake")) &&
            !o.at(Group::kRace, at("steer_left")) && !o.at(Group::kRace, at("handbrake")) &&
            !o.at(Group::kRace, at("shift_up")) && !o.at(Group::kRace, at("camera")),
        "bad entries: their actions keep the template");
  Check(o.at(Group::kRace, at("rewind")) && o.at(Group::kRace, at("rewind"))->count == 1 &&
            o.at(Group::kRace, at("rewind"))->keys[0] == key::kBackspace,
        "an action named twice: the first kept");
  Check(o.at(Group::kRace, at("heat")) && o.at(Group::kRace, at("heat"))->count == 2, "spaces around names: fine");
  const BindingSet s(o);
  Check(Does(s, Context::kRace, Layout::kNumpad, Letter('W'), 0, Axis::kRightTrigger, 1), "W still gas");
  Check(Does(s, Context::kRace, Layout::kNumpad, key::kEscape, kStart), "Esc still pause");
  Mapper m;
  Keys k;
  Options opt;
  opt.bindings = &s;
  m.Update(In(k, Context::kRace, 0), opt, Tuning());
  k.Press({Letter('W')});
  for (int i = 0; i < 6; ++i) m.Update(In(k, Context::kRace, 0.1 / 6), opt, Tuning());
  Check(Near(m.throttle(), 0.5f), "a bad line: the keys still drive");
  // Text that is not a list at all.
  Overrides junk;
  Check(ParseOverrides(Group::kMenus, "this is not a list", &junk).size() == 1 && junk.Count() == 0, "junk: skipped");
  Check(ParseOverrides(Group::kCameras, "=Z", &junk).size() == 1 && junk.Count() == 0, "no action: skipped");
}

void TestLockOut() {
  // MENUS' A, B and D-pad never end without a key: a config that leaves one keyless gets its own keys back.
  std::vector<std::string> problems;
  const BindingSet s = Make({{Group::kMenus, "a=;b=Return,Space;dpad_up=Down"}}, &problems);
  for (const std::string& p : problems) std::printf("  (log) %s\n", p.c_str());
  const Layout np = Layout::kNumpad;
  const Context menu = Context::kMenu;
  Check(Does(s, menu, np, key::kEnter, kA) && Does(s, menu, np, key::kSpace, kA), "A keeps Enter and Space");
  Check(Does(s, menu, np, key::kEscape, kB), "B, its taken keys given back to A, keeps its own");
  // D-pad up on Down took D-pad down's only key: D-pad down takes it back, which leaves D-pad up keyless, so it gets
  // Up back - the line undone.
  Check(Does(s, menu, np, key::kDown, kDpadDown) && Does(s, menu, np, key::kUp, kDpadUp),
        "D-pad down takes Down back; D-pad up gets Up back");
  Check(problems.size() == 4, "a log line for each action given its keys back");
  for (Group g : {Group::kMenus}) {
    for (size_t i = 0; i < Actions(g).size(); ++i) {
      if (Actions(g)[i].guard == Guard::kNeedsKey) Check(s.Keys(g, np, i).count > 0, "every needed action has a key");
    }
  }
}

// Many random sets of held keys, read through the mapper in every context: the pad from the binding table's
// defaults equals the pad from the tables before it (a mapper fed each, the same code).
void TestRandomPresses() {
  std::mt19937 rng(426);
  std::vector<uint8_t> pool;
  for (Context c : {Context::kMenu, Context::kRace, Context::kFreeCamera, Context::kCarLook}) {
    for (Layout l : {Layout::kNumpad, Layout::kNoNumpad}) {
      for (const Binding& b : before::Table(c, l)) pool.push_back(b.key);
    }
  }
  pool.push_back(key::Letter('G'));  // and keys bound nowhere
  pool.push_back(key::kHome);
  std::sort(pool.begin(), pool.end());
  pool.erase(std::unique(pool.begin(), pool.end()), pool.end());
  // The tables before, as a BindingSet cannot hold them: the mapper's sum per read, done here.
  auto reference = [](std::span<const Binding> t, const std::array<bool, 256>& down) {
    uint16_t buttons = 0;
    std::array<int, 7> axes{};
    for (const Binding& b : t) {
      if (!down[b.key]) continue;
      buttons |= b.buttons;
      if (b.axis != Axis::kNone) axes[size_t(b.axis)] += b.direction;
    }
    return std::make_pair(buttons, axes);
  };
  int sets = 0, differ = 0;
  for (int round = 0; round < 20000; ++round) {
    const Context c = Context(rng() % 4);
    const Layout l = Layout(rng() % 2);
    std::array<bool, 256> down{};
    const int n = 1 + int(rng() % 6);
    for (int i = 0; i < n; ++i) down[pool[rng() % pool.size()]] = true;
    if (reference(BindingSet::Defaults().Table(c, l), down) != reference(before::Table(c, l), down)) ++differ;
    ++sets;
  }
  std::printf("binding table: %d random held-key sets, %d differ from before\n", sets, differ);
  Check(differ == 0, "random presses: as before");
}

// FM4ever's pages read the keyboard as the pad (by the bindings) instead of their fixed keys.
// With no override every fixed key they read gives, through the pad, the very control the page reads; the pages'
// own keys are free; LIST UP / DOWN are Page Up / Down; the title's extra START is Enter alone. Rebound, the old key
// stops and the new one acts.
void TestHostPages() {
  using key::Letter;
  const Context menu = Context::kMenu;
  const BindingSet& d = BindingSet::Defaults();
  const int list_up = FindAction(Group::kMenus, "list_up"), list_down = FindAction(Group::kMenus, "list_down");
  for (Layout l : {Layout::kNumpad, Layout::kNoNumpad}) {
    // The fixed keys of the guide, the quit / laps / ROOM dialogs, the benchmark results, the message box and the
    // achievements page: Enter A, Esc B, the arrows the D-pad, R (the laps dialog's) Y - and nothing else.
    Check(Does(d, menu, l, key::kEnter, kA) && Does(d, menu, l, key::kEscape, kB), "pages: Enter A, Esc B");
    Check(Does(d, menu, l, key::kUp, kDpadUp) && Does(d, menu, l, key::kDown, kDpadDown) &&
              Does(d, menu, l, key::kLeft, kDpadLeft) && Does(d, menu, l, key::kRight, kDpadRight),
          "pages: the arrows the D-pad");
    Check(Does(d, menu, l, Letter('R'), kY), "pages: R is Y");
    // The achievements page's page jump: LIST UP / DOWN's keys, Page Up / Page Down.
    Check(d.Keys(Group::kMenus, l, size_t(list_up)) == KeyList{{key::kPageUp}, 1} &&
              d.Keys(Group::kMenus, l, size_t(list_down)) == KeyList{{key::kPageDown}, 1},
          "pages: LIST UP / DOWN on Page Up / Page Down");
    // The pages' own keys: the benchmark results' X and Y letters, the achievements' Home and End - free.
    for (uint8_t k : {Letter('X'), Letter('Y'), key::kHome, key::kEnd}) {
      Check(!d.Binds(menu, l, k), "pages: their own keys free in the menus");
    }
    // The title's START: Enter only (Space is A alone, as before).
    Check(d.StartScreensKey(l) == key::kEnter, "title: Enter is the START key");
  }
  const Tuning t;
  auto title = [&t](const BindingSet* set, uint8_t k) {
    Options o;
    o.bindings = set;
    Mapper m;
    Keys none, keys;
    m.Update(In(none, Context::kMenu, 0.016), o, t);
    keys.Press({k});
    Input in = In(keys, Context::kMenu, 0.016);
    in.start_screens = true;
    return m.Update(in, o, t).buttons;
  };
  Check(title(nullptr, key::kEnter) == (kA | kStart), "title: Enter is A and START");
  Check(title(nullptr, key::kSpace) == kA, "title: Space is A only");
  Check(title(nullptr, key::kEscape) == kB, "title: Esc is B (the quit)");
  std::vector<std::string> problems;
  {
    // A moved to G: G starts the game on the title screens, Enter does nothing there or on a page.
    const BindingSet s = Make({{Group::kMenus, "a=G"}}, &problems);
    Check(title(&s, Letter('G')) == (kA | kStart) && title(&s, key::kEnter) == 0, "a=G: G is A and START, Enter none");
    Check(Unbound(s, menu, Layout::kNumpad, key::kEnter), "a=G: Enter free on the pages");
  }
  {
    // A's first key is the START key.
    const BindingSet s = Make({{Group::kMenus, "a=Space,Return"}}, &problems);
    Check(s.StartScreensKey(Layout::kNumpad) == key::kSpace && title(&s, key::kSpace) == (kA | kStart) &&
              title(&s, key::kEnter) == kA,
          "a=Space,Return: Space is START, Enter A only");
  }
  {
    // B moved: the title's quit and the pages' back follow it; Esc no longer.
    const BindingSet s = Make({{Group::kMenus, "b=G"}}, &problems);
    Check(title(&s, Letter('G')) == kB && title(&s, key::kEscape) == 0, "b=G: G quits on the title, Esc not");
  }
  {
    // A page's own key bound in the menus: the binding has it (the page's own reading stops).
    const BindingSet s = Make({{Group::kMenus, "y=Y;list_up=Home"}}, &problems);
    Check(s.Binds(menu, Layout::kNumpad, Letter('Y')) && s.Binds(menu, Layout::kNumpad, key::kHome),
          "y=Y, list_up=Home: Y and Home bound, no longer the pages' own");
    Check(s.Keys(Group::kMenus, Layout::kNumpad, size_t(list_up)) == KeyList{{key::kHome}, 1} &&
              !s.Binds(menu, Layout::kNumpad, key::kPageUp),
          "list_up=Home: the page jump on Home, Page Up free");
  }
  Check(problems.empty(), "the stage 2 overrides: no problem");
}

// The pages read bound keys through ImGui (app\imgui_keys.h, the SDK drawer's own table): every key a binding can
// name reaches a page as an ImGui key of its own.
void TestImGuiKeys() {
  std::set<int> seen;
  for (int k = 1; k < 256; ++k) {
    if (KeyName(uint8_t(k)).empty() || Reserved(uint8_t(k))) continue;
    const int mouse = fm4::imgui_keys::MouseOf(uint8_t(k));
    if (k == key::kLeftMouse || k == key::kRightMouse) {
      Check(mouse == (k == key::kLeftMouse ? 0 : 1), "imgui keys: the left and right mouse buttons");
      continue;
    }
    if (k == key::kMiddleMouse) {
      Check(mouse < 0 && fm4::imgui_keys::KeyOf(uint8_t(k)) == ImGuiKey_None, "imgui keys: no middle button");
      continue;
    }
    // The side buttons are ImGui's mouse buttons 3 and 4 (SDK patch 0192), the wheel keys its wheel.
    if (k == key::kMouseBack || k == key::kMouseForward) {
      Check(mouse == (k == key::kMouseBack ? 3 : 4), "imgui keys: the side buttons");
      continue;
    }
    if (k == key::kWheelUp || k == key::kWheelDown) {
      Check(mouse < 0 && fm4::imgui_keys::WheelOf(uint8_t(k)) == (k == key::kWheelUp ? 1 : -1) &&
                fm4::imgui_keys::KeyOf(uint8_t(k)) == ImGuiKey_None,
            "imgui keys: the wheel");
      continue;
    }
    Check(fm4::imgui_keys::WheelOf(uint8_t(k)) == 0, "imgui keys: no other key is the wheel");
    const ImGuiKey g = fm4::imgui_keys::KeyOf(uint8_t(k));
    if (g == ImGuiKey_None) std::printf("  no ImGui key for %s\n", std::string(KeyName(uint8_t(k))).c_str());
    Check(g != ImGuiKey_None, "imgui keys: every bindable key has one");
    Check(seen.insert(int(g)).second, "imgui keys: each its own");
  }
  using fm4::imgui_keys::KeyOf;
  Check(KeyOf(key::kEnter) == ImGuiKey_Enter && KeyOf(key::kEscape) == ImGuiKey_Escape &&
            KeyOf(key::kEquals) == ImGuiKey_Equal && KeyOf(key::Numpad(0)) == ImGuiKey_Keypad0 &&
            KeyOf('Z') == ImGuiKey_Z && KeyOf('9') == ImGuiKey_9 && KeyOf(key::kPageUp) == ImGuiKey_PageUp &&
            KeyOf(key::kQuote) == ImGuiKey_Apostrophe && KeyOf(0x6E) == ImGuiKey_KeypadDecimal,
        "imgui keys: as the SDK's drawer");
}

// ----: the mouse's side buttons and wheel as keys ----

using rex::input::mnk::WheelPresses;

// What a title polling every `period` seconds sees of the wheel's two keys, events (time, scroll) fed in between;
// with `host_period`, a second reader (FM4ever's pages) reading too, whose reads count as seen as well.
struct WheelSeen {
  int presses = 0;          // rising edges the title saw
  int reads_down = 0;       // its reads with the key down
  int fewest = 1 << 30;     // the fewest of its reads one press lasted
  int down_at_end = 0;
};
std::array<WheelSeen, 2> RunWheel(const std::vector<std::pair<double, int32_t>>& events, double period, double until,
                                  double host_period = 0.0) {
  WheelPresses w;
  std::array<WheelSeen, 2> out{};
  std::array<bool, 2> was{};
  std::array<int, 2> run{};
  size_t e = 0;
  double next_read = 0.0, next_host = host_period > 0.0 ? 0.0013 : 1e9;
  for (int step = 0; step <= int(until * 10000.0); ++step) {  // 0.1 ms steps
    const double t = step / 10000.0;
    while (e < events.size() && events[e].first <= t) {
      w.Scroll(events[e].second, t);
      ++e;
    }
    if (t >= next_host) {
      w.Advance(t);
      w.Seen();
      next_host += host_period;
    }
    if (t >= next_read) {
      w.Advance(t);
      for (int d = 0; d < 2; ++d) {
        const bool down = w.Down(WheelPresses::Direction(d));
        if (down) {
          ++out[d].reads_down;
          ++run[d];
          if (!was[d]) ++out[d].presses;
        } else if (was[d]) {
          out[d].fewest = std::min(out[d].fewest, run[d]);
          run[d] = 0;
        }
        was[d] = down;
      }
      w.Seen();
      next_read += period;
    }
  }
  for (int d = 0; d < 2; ++d) out[d].down_at_end = was[d] ? 1 : 0;
  return out;
}

void TestMouseExtras() {
  constexpr Layout np = Layout::kNumpad, nn = Layout::kNoNumpad;
  constexpr Context race = Context::kRace, menu = Context::kMenu;
  // The names: read in any case, written as the SDK's; none reserved; no template uses them.
  Check(ParseKey("X1") == key::kMouseBack && ParseKey("x2") == key::kMouseForward &&
            ParseKey("WheelUp") == key::kWheelUp && ParseKey("WHEELDOWN") == key::kWheelDown,
        "mouse extras: the names read");
  Check(KeyName(key::kMouseBack) == "X1" && KeyName(key::kMouseForward) == "X2" && KeyName(key::kWheelUp) == "WheelUp" &&
            KeyName(key::kWheelDown) == "WheelDown",
        "mouse extras: the names written");
  const uint8_t extras[] = {key::kMouseBack, key::kMouseForward, key::kWheelUp, key::kWheelDown};
  for (uint8_t k : extras) {
    Check(!Reserved(k), "mouse extras: bindable");
    for (Group g : {Group::kMenus, Group::kRace, Group::kCameras}) {
      for (Layout l : {np, nn}) {
        for (size_t i = 0; i < Actions(g).size(); ++i) Check(!TemplateKeys(g, l, i).Has(k), "mouse extras: no default");
      }
    }
    for (Context c : {Context::kMenu, Context::kRace, Context::kFreeCamera, Context::kCarLook}) {
      for (Layout l : {np, nn}) Check(Unbound(BindingSet::Defaults(), c, l, k), "mouse extras: unbound by default");
    }
  }
  // Bound: written back as read; X1 does what the handbrake's key did, the wheel up what CHANGE VIEW's did.
  std::vector<std::string> problems;
  const char* text = "handbrake=X1;camera=WheelUp,Tab";
  const BindingSet s = Make({{Group::kRace, text}, {Group::kMenus, "list_down=WheelDown;x=X2"}}, &problems);
  Check(problems.empty(), "mouse extras: a line with them reads");
  Check(FormatOverrides(Group::kRace, s.overrides()) == text, "mouse extras: written back as it was");
  const auto effects = Effects(s.Table(race, np));
  const auto before = Effects(BindingSet::Defaults().Table(race, np));
  Check(effects[key::kMouseBack].buttons == before[key::Numpad(0)].buttons &&
            effects[key::kMouseBack].axes == before[key::Numpad(0)].axes && Unbound(s, race, np, key::Numpad(0)),
        "mouse extras: X1 is the handbrake, Num 0 free");
  Check(effects[key::kWheelUp].buttons == before[key::kTab].buttons && effects[key::kWheelUp].buttons != 0 &&
            effects[key::kTab].buttons == before[key::kTab].buttons,
        "mouse extras: the wheel up changes the view, Tab too");
  Check(Does(s, menu, np, key::kMouseForward, kX) && Does(s, menu, np, key::kWheelDown, 0, Axis::kRightY, -1),
        "mouse extras: menus: X2 is X, the wheel down lists down");
  Check(Unbound(s, menu, np, key::kWheelUp) && Unbound(s, race, np, key::kWheelDown), "mouse extras: by context");
  // A bad name is skipped with a line; the rest stands.
  {
    Overrides o;
    const std::vector<std::string> p = ParseOverrides(Group::kRace, "handbrake=Mouse4;camera=WheelUp", &o);
    for (const std::string& line : p) std::printf("  (log) %s\n", line.c_str());
    Check(p.size() == 1 && !o.at(Group::kRace, size_t(FindAction(Group::kRace, "handbrake"))) &&
              o.at(Group::kRace, size_t(FindAction(Group::kRace, "camera"))),
          "mouse extras: an unknown name skipped, one log line");
  }
  // A notch through the mapper: the wheel key down for its reads presses the control, up again lets it go.
  {
    Mapper m;
    Keys k;
    Options o;
    o.bindings = &s;
    m.Update(In(k, race, 0), o, Tuning());
    k.Press({key::kWheelUp});
    const Pad down = m.Update(In(k, race, 1.0 / 60), o, Tuning());
    k.Release({key::kWheelUp});
    const Pad up = m.Update(In(k, race, 1.0 / 60), o, Tuning());
    Check((down.buttons & effects[key::kWheelUp].buttons) == effects[key::kWheelUp].buttons &&
              !(up.buttons & effects[key::kWheelUp].buttons),
          "mouse extras: a notch is a press and a release");
  }

  // The press timing (SDK patch 0192, rex/input/mnk/wheel_presses.h).
  const double f60 = 1.0 / 60.0, f30 = 1.0 / 30.0, f144 = 1.0 / 144.0;
  {
    const auto r = RunWheel({{0.005, 120}}, f60, 1.0);
    Check(r[0].presses == 1 && r[0].fewest >= 2 && r[1].presses == 0 && !r[0].down_at_end,
          "wheel: one notch, one press of at least two frames at 60 Hz, let go");
  }
  {
    const auto r = RunWheel({{0.005, 5 * 120}}, f60, 1.5);
    Check(r[0].presses == 5 && r[0].fewest >= 2 && !r[0].down_at_end, "wheel: five notches at once, five presses");
  }
  {
    // Five notches 8 ms apart (a fast spin), each its own press; at 30 Hz each still seen.
    std::vector<std::pair<double, int32_t>> spin;
    for (int i = 0; i < 5; ++i) spin.push_back({0.003 + 0.008 * i, 120});
    const auto a = RunWheel(spin, f60, 1.5), b = RunWheel(spin, f30, 1.5), c = RunWheel(spin, f60, 1.5, f144);
    Check(a[0].presses == 5 && b[0].presses == 5 && b[0].fewest >= 1 && c[0].presses == 5 && c[0].fewest >= 2,
          "wheel: a fast spin, every notch a press (60 Hz, 30 Hz, with a second reader)");
  }
  {
    const auto r = RunWheel({{0.005, 25 * 120}}, f60, 3.0);
    Check(r[0].presses == WheelPresses::kMaxQueued && !r[0].down_at_end,
          "wheel: a long spin, at most kMaxQueued presses, then let go");
  }
  {
    const auto r = RunWheel({{0.005, 3 * 120}, {0.020, -2 * 120}}, f60, 1.5);
    Check(r[0].presses == 3 && r[1].presses == 2 && !r[0].down_at_end && !r[1].down_at_end,
          "wheel: turned back, each way its own presses");
  }
  {
    // Smooth wheels: fractions add up; a turn the other way starts over.
    const auto r = RunWheel({{0.005, 30}, {0.010, 30}, {0.015, 30}, {0.020, 30}, {0.030, 60}, {0.035, -60},
                             {0.040, 60}},
                            f60, 1.0);
    Check(r[0].presses == 1 && r[1].presses == 0, "wheel: four quarter notches, one press; halves both ways, none");
  }
  {
    // Nothing reads for a second: the press is let go unseen and its queue dropped; nothing acts late.
    WheelPresses w;
    w.Scroll(3 * 120, 0.0);
    Check(w.Down(WheelPresses::kUp), "wheel: a notch presses at once");
    w.Advance(1.0);
    Check(!w.Down(WheelPresses::kUp) && w.Queued(WheelPresses::kUp) == 0, "wheel: unseen, let go, queue dropped");
    w.Advance(1.1);
    Check(!w.Down(WheelPresses::kUp), "wheel: no press after");
    // A queue left waiting past kExpire is dropped too.
    WheelPresses q;
    q.Scroll(2 * 120, 0.0);
    q.Seen();
    q.Advance(0.05);  // let go, seen up next
    q.Seen();
    q.Advance(WheelPresses::kExpire + 0.1);
    Check(!q.Down(WheelPresses::kUp) && q.Queued(WheelPresses::kUp) == 0, "wheel: an old queue expires");
    // Clear (the window lost the focus): all up.
    w.Scroll(120, 2.0);
    w.Clear();
    Check(!w.Down(WheelPresses::kUp) && !w.Down(WheelPresses::kDown), "wheel: cleared");
  }
}

}  // namespace

// The race keys under the CONTROLLER page's layouts.
namespace layouts {

namespace d = drive;
namespace c = control;
constexpr uint8_t __ = d::kNone, G = d::kGas, Br = d::kBrake, Hb = d::kHandbrake, Su = d::kShiftUp,
                  Sd = d::kShiftDown, Cl = d::kClutch, LF = d::kLookForward, LB = d::kLookBack, LL = d::kLookLeft,
                  LR = d::kLookRight, LSB = d::kLookStraightBack, Te = d::kTelemetry, HD = d::kHeatDamage,
                  Rw = d::kRewind;

// The game database's ControllerLayouts (Media\db\gamedb.slt; the title update's database patches leave it alone),
// each cell's action, in sub_824098E0's column order (the table at 0x8200ED28) with the control each column binds.
constexpr uint8_t kColumnControls[20] = {c::kLeftUp,    c::kLeftDown, c::kLeftThumb, c::kRightUp,  c::kRightDown,
                                         c::kRightLeft, c::kRightRight, c::kRightThumb, c::kDpadUp, c::kDpadDown,
                                         c::kDpadLeft,  c::kDpadRight, c::kA,         c::kB,        c::kX,
                                         c::kY,         c::kLb,        c::kRb,        c::kLt,       c::kRt};
constexpr uint8_t kLayouts[13][20] = {
    // LS up, down, press; RS up, down, left, right, press; D-pad up, down, left, right; A B X Y; LB RB; LT RT
    { __,  __,  __,  LF,  LB,  LL,  LR,  HD,  Te,  Te,  __,  __,  Hb,  Su,  Sd,  Rw,  Cl, LSB,  Br,   G},  // 0
    { __,  __,  __,  LF,  LB,  LL,  LR,  HD,  Te,  Te,  __,  __,  Sd,  Hb,  Su,  Rw,  Cl, LSB,  Br,   G},  // 1
    { __,  __,  __,  LF,  LB,  LL,  LR,  HD,  Te,  Te,  __,  __,  Sd,  Su,  Hb,  Rw,  Cl, LSB,  Br,   G},  // 2
    { __,  __,  __,  LF,  LB,  LL,  LR,  HD,  Te,  Te,  __,  __,  Hb,  Rw,  Sd,  Su,  Cl, LSB,  Br,   G},  // 3
    { __,  __,  __,  LF,  LB,  LL,  LR,  HD,  Te,  Te,  __,  __,  Hb,  Sd,  Rw,  Su,  Cl, LSB,  Br,   G},  // 4
    { __,  __,  __,  LF,  LB,  LL,  LR,  HD,  Te,  Te,  __,  __,  Cl,  Hb,  Rw, LSB,  Sd,  Su,  Br,   G},  // 5
    { __,  __,  __,  LF,  LB,  LL,  LR,  HD,  Te,  Te,  __,  __, LSB,  Hb,  Rw,  Cl,  Sd,  Su,  Br,   G},  // 6
    { __,  __,  __,  LF,  LB,  LL,  LR,  HD,  Te,  Te,  __,  __,   G,  Hb,  Br,  Rw,  Cl, LSB,  Sd,  Su},  // 7
    { __,  __,  __,  LF,  LB,  LL,  LR,  HD,  Te,  Te,  __,  __,   G,  Br,  Hb,  Rw,  Sd,  Su,  Cl, LSB},  // 8
    { __,  __,  __,  Cl,  Hb,  __,  __,  HD,  Te,  Te,  __,  __,  LB,  LR,  LL,  Rw,  Sd,  Su,  Br,   G},  // 9
    { __,  __,  __,  Sd,  Su,  __,  __,  HD,  Te,  Te,  __,  __,  LB,  LR,  LL,  Rw,  Cl,  Hb,  Br,   G},  // 10
    { __,  __,  __,   G,  Br,  __,  __,  HD,  Te,  Te,  __,  __,  LB,  LR,  LL,  Rw,  Sd,  Su,  Cl,  Hb},  // 11
    { __,  __,  __,  LF,  LB,  LL,  LR,  HD,  Te,  Te,  __,  __,  Hb,  Su,  Sd,  Rw, LSB,  Cl,   G,  Br},  // 12
};

// The CONTROLLER page's swaps, as bits (the order of sub_824347D0's five bytes).
constexpr int kDpad = 1, kGears = 2, kHandbrakeClutch = 4, kCameraLookBack = 8, kRewindOnBack = 16;

// What sub_824098E0 binds in context 0 for a controller (then sub_823E6388's steering), with the two flags it reads
// from another object (+3248: Back left unbound; +1307: no D-pad steering) clear, as in play.
std::vector<DriveBind> GameBinds(int layout, int swaps) {
  std::vector<DriveBind> binds;
  for (int col = 0; col < 20; ++col) {
    if ((swaps & kDpad) && col >= 8 && col <= 11) continue;
    uint8_t a = kLayouts[layout][col];
    if (a == __) continue;
    auto swap = [&a](uint8_t x, uint8_t y) { a = a == x ? y : a == y ? x : a; };
    if (swaps & kGears) swap(d::kShiftUp, d::kShiftDown);
    if (swaps & kHandbrakeClutch) swap(d::kHandbrake, d::kClutch);
    if (swaps & kCameraLookBack) swap(d::kLookStraightBack, d::kCamera);
    if (swaps & kRewindOnBack) {
      if (swaps & kCameraLookBack) {
        swap(d::kLookStraightBack, d::kRewind);
      } else {
        swap(d::kRewind, d::kCamera);
      }
    }
    binds.push_back({a, kColumnControls[col]});
    if (a == d::kShiftDown) binds.push_back({d::kWithShiftDown, kColumnControls[col]});
  }
  const uint8_t back = (swaps & kRewindOnBack) ? d::kRewind : (swaps & kCameraLookBack) ? d::kLookStraightBack : d::kCamera;
  binds.push_back({back, c::kBack});
  if (swaps & kDpad) binds.push_back({d::kSteer, c::kDpadX});
  binds.push_back({d::kSteer, c::kLeftX});  // sub_823E6388
  return binds;
}

size_t Race(const char* id) { return size_t(FindAction(Group::kRace, id)); }

// The slots a pad drives, with their values (0..1).
std::vector<std::pair<Slot, float>> Driven(const Pad& pad) {
  std::vector<std::pair<Slot, float>> out;
  for (size_t s = size_t(Slot::kDpadUp); s <= size_t(Slot::kY); ++s) {
    Effect e;
    for (uint16_t bit = 1; bit; bit <<= 1) {
      e.buttons = bit;
      if (SlotOf(e) == Slot(s) && (pad.buttons & bit)) out.push_back({Slot(s), 1.0f});
    }
  }
  if (pad.left_trigger) out.push_back({Slot::kLeftTrigger, pad.left_trigger / 255.0f});
  if (pad.right_trigger) out.push_back({Slot::kRightTrigger, pad.right_trigger / 255.0f});
  auto half = [&out](int16_t v, Slot minus, Slot plus) {
    if (v > 0) out.push_back({plus, v / 32767.0f});
    if (v < 0) out.push_back({minus, -v / 32767.0f});
  };
  half(pad.lx, Slot::kLeftLeft, Slot::kLeftRight);
  half(pad.ly, Slot::kLeftDown, Slot::kLeftUp);
  half(pad.rx, Slot::kRightLeft, Slot::kRightRight);
  half(pad.ry, Slot::kRightDown, Slot::kRightUp);
  return out;
}

bool SamePad(const Pad& a, const Pad& b) {
  return a.buttons == b.buttons && a.left_trigger == b.left_trigger && a.right_trigger == b.right_trigger &&
         a.lx == b.lx && a.ly == b.ly && a.rx == b.rx && a.ry == b.ry && a.capture_mouse == b.capture_mouse;
}

// Every RACE action on a key of its own (A, B, C ... in the table's order), so one key is one action.
const BindingSet& OneKeyEach() {
  static const BindingSet set = [] {
    std::string text;
    const std::span<const Action> actions = Actions(Group::kRace);
    for (size_t i = 0; i < actions.size(); ++i) {
      text += std::string(i ? ";" : "") + actions[i].id + "=" + char('A' + i);
    }
    Overrides o;
    ParseOverrides(Group::kRace, text, &o);
    return BindingSet(std::move(o));
  }();
  return set;
}

// The pad after holding `key` in a race for `seconds` (read at 60 Hz) under `remap`.
Pad Hold(uint8_t key, const RaceRemap* remap, double seconds, const BindingSet& set = OneKeyEach()) {
  Mapper m;
  Options o;
  o.bindings = &set;
  o.race_remap = remap;
  Keys k;
  Pad pad = m.Update(In(k, Context::kRace, 0), o, Tuning());
  k.Press({key});
  const int reads = std::max(1, int(seconds * 60.0 + 0.5));
  for (int i = 0; i < reads; ++i) pad = m.Update(In(k, Context::kRace, 1.0 / 60), o, Tuning());
  return pad;
}

}  // namespace layouts

void TestControllerLayouts() {
  using namespace layouts;
  const std::span<const Action> actions = Actions(Group::kRace);

  // The default layout: no control moves, so the keys do exactly what they did.
  const RaceLayout plain = BuildRaceLayout(GameBinds(0, 0));
  Check(plain.remap.identity, "layout 1 (the default): every race control stays");
  for (size_t i = 0; i < actions.size(); ++i) Check(plain.fate[i] == Fate::kSame, "layout 1: each action the same");
  Check(DescribeRaceLayout(plain) == "as the default layout", "layout 1: the log says so");
  // Key by key (both keyboard layouts, all 256 keys, held for a moment), and random held-key sets: with the default
  // layout's remap the pad is the one without it, also when the remap is applied rather than skipped.
  int keys_same = 0, keys_total = 0;
  for (Layout kl : {Layout::kNumpad, Layout::kNoNumpad}) {
    for (int key = 0; key < 256; ++key) {
      for (double t : {1.0 / 60, 0.1, 0.4}) {
        Mapper a, b;
        Options oa, ob;
        oa.layout = ob.layout = kl;
        ob.race_remap = &plain.remap;
        Keys k;
        a.Update(In(k, Context::kRace, 0), oa, Tuning());
        b.Update(In(k, Context::kRace, 0), ob, Tuning());
        k.Press({uint8_t(key)});
        Pad pa, pb;
        for (int i = 0; i < int(t * 60 + 0.5); ++i) {
          pa = a.Update(In(k, Context::kRace, 1.0 / 60), oa, Tuning());
          pb = b.Update(In(k, Context::kRace, 1.0 / 60), ob, Tuning());
        }
        ++keys_total;
        if (SamePad(pa, pb) && SamePad(RemapRacePad(plain.remap, pa, pa.right_trigger > 0, pa.left_trigger > 0), pa)) {
          ++keys_same;
        }
      }
    }
  }
  std::printf("controller layouts: the default layout, %d of %d key holds the same as before (applied too)\n",
              keys_same, keys_total);
  Check(keys_same == keys_total, "the default layout: every key as before");
  {
    std::mt19937 rng(3);
    std::vector<uint8_t> pool;
    for (Layout kl : {Layout::kNumpad, Layout::kNoNumpad}) {
      for (const Binding& b : BindingSet::Defaults().Table(Context::kRace, kl)) pool.push_back(b.key);
    }
    int differ = 0;
    for (int round = 0; round < 5000; ++round) {
      const Layout kl = Layout(rng() % 2);
      Mapper a, b;
      Options oa, ob;
      oa.layout = ob.layout = kl;
      ob.race_remap = &plain.remap;
      Keys k;
      a.Update(In(k, Context::kRace, 0), oa, Tuning());
      b.Update(In(k, Context::kRace, 0), ob, Tuning());
      for (int i = 0, n = 1 + int(rng() % 5); i < n; ++i) k.Press({pool[rng() % pool.size()]});
      for (int i = 0, n = 1 + int(rng() % 20); i < n; ++i) {
        const Pad pa = a.Update(In(k, Context::kRace, 1.0 / 60), oa, Tuning());
        const Pad pb = b.Update(In(k, Context::kRace, 1.0 / 60), ob, Tuning());
        if (!SamePad(pa, pb) || !SamePad(RemapRacePad(plain.remap, pa, true, true), pa)) ++differ;
      }
    }
    Check(differ == 0, "the default layout: random held keys as before");
  }

  // Every layout, every combination of the page's swaps, every RACE action: its key drives exactly the control the
  // game binds its action to (its default one when that is among them), or - the layout giving the action none - its
  // default control when no driving action has it, else nothing.
  int checked = 0, moved = 0, kept = 0, none = 0;
  for (int layout = 0; layout < 13; ++layout) {
    for (int swaps = 0; swaps < 32; ++swaps) {
      const std::vector<DriveBind> binds = GameBinds(layout, swaps);
      const RaceLayout rl = BuildRaceLayout(binds);
      for (size_t i = 0; i < actions.size(); ++i) {
        const Slot own = SlotOf(actions[i].effect);
        const uint8_t action = DriveActionOf(i);
        const int direction = actions[i].effect.direction < 0 ? -1 : 1;
        std::vector<Slot> bound;  // the controls the game gives the action
        bool own_taken = false;   // a driving action has the default control
        for (const DriveBind& b : binds) {
          const Slot s = SlotOfControl(b.control, direction);
          if (b.action == action) bound.push_back(s);
          if (s == own || SlotOfControl(b.control, -direction) == own) own_taken = true;
        }
        Slot want = Slot::kNone;
        if (action == drive::kNone) {
          want = own;
        } else if (std::find(bound.begin(), bound.end(), own) != bound.end()) {
          want = own;
        } else if (!bound.empty()) {
          want = bound.front();
        } else if (!own_taken) {
          want = own;
        }
        ++checked;
        if (rl.target[i] != want) {
          std::printf("FAILED: layout %d swaps %d: %s drives %s, the layout says %s\n", layout + 1, swaps,
                      actions[i].label, SlotName(rl.target[i]), SlotName(want));
          ++g_failed;
          continue;
        }
        moved += rl.fate[i] == Fate::kMoved;
        kept += rl.fate[i] == Fate::kKept;
        none += rl.fate[i] == Fate::kNone;
        // The key itself, held 0.4 s (the pedals full): that control fully, nothing else.
        const Pad pad = Hold(uint8_t('A' + i), &rl.remap, 0.4);
        const auto driven = Driven(pad);
        const bool ok = want == Slot::kNone ? driven.empty()
                                            : driven.size() == 1 && driven[0].first == want && driven[0].second > 0.999f;
        if (!ok) {
          std::printf("FAILED: layout %d swaps %d: %s's key drives %zu control(s)%s%s, wanted %s\n", layout + 1, swaps,
                      actions[i].label, driven.size(), driven.empty() ? "" : ", the first ",
                      driven.empty() ? "" : SlotName(driven[0].first), SlotName(want));
          ++g_failed;
        }
      }
      // Steering is the left stick in every layout, pause Start.
      Check(rl.target[Race("steer_left")] == Slot::kLeftLeft && rl.target[Race("steer_right")] == Slot::kLeftRight,
            "steering on the left stick in every layout");
      Check(rl.target[Race("pause")] == Slot::kStart, "pause Start in every layout");
      // No two actions on one control.
      std::set<Slot> used;
      size_t targets = 0;
      for (Slot s : rl.target) {
        if (s == Slot::kNone) continue;
        used.insert(s);
        ++targets;
      }
      Check(used.size() == targets, "one control per action");
    }
  }
  std::printf("controller layouts: %d action checks (13 layouts x 32 swap sets x 19 actions): %d moved, %d kept on a "
              "free control, %d with no control\n",
              checked, moved, kept, none);

  // Spot checks, read off the table by hand.
  auto target = [](const RaceLayout& rl, const char* id) { return rl.target[Race(id)]; };
  const RaceLayout l2 = BuildRaceLayout(GameBinds(1, 0));
  Check(target(l2, "handbrake") == Slot::kB && target(l2, "shift_up") == Slot::kX && target(l2, "shift_down") == Slot::kA,
        "layout 2: handbrake B, shift up X, shift down A");
  Check(target(l2, "accelerate") == Slot::kRightTrigger && target(l2, "clutch") == Slot::kLeftShoulder,
        "layout 2: the rest as the default");
  const RaceLayout l6 = BuildRaceLayout(GameBinds(5, 0));
  Check(target(l6, "clutch") == Slot::kA && target(l6, "handbrake") == Slot::kB && target(l6, "rewind") == Slot::kX &&
            target(l6, "look_straight_back") == Slot::kY && target(l6, "shift_down") == Slot::kLeftShoulder &&
            target(l6, "shift_up") == Slot::kRightShoulder,
        "layout 6: gears on the shoulders");
  const RaceLayout l8 = BuildRaceLayout(GameBinds(7, 0));
  Check(target(l8, "accelerate") == Slot::kA && target(l8, "brake") == Slot::kX &&
            target(l8, "shift_down") == Slot::kLeftTrigger && target(l8, "shift_up") == Slot::kRightTrigger,
        "layout 8: gas and brake on A and X, gears on the triggers");
  {
    // Gas on a button: pressed from the first read and let go at once (not after the pedal's ramp).
    Mapper m;
    Options o;
    o.bindings = &OneKeyEach();
    o.race_remap = &l8.remap;
    Keys k;
    m.Update(In(k, Context::kRace, 0), o, Tuning());
    k.Press({uint8_t('A' + Race("accelerate"))});
    Check((m.Update(In(k, Context::kRace, 1.0 / 60), o, Tuning()).buttons & kA) != 0, "layout 8: gas presses A at once");
    k.Release({uint8_t('A' + Race("accelerate"))});
    const Pad up = m.Update(In(k, Context::kRace, 1.0 / 60), o, Tuning());
    Check(up.buttons == 0 && !up.right_trigger, "layout 8: and lets it go at once");
  }
  const RaceLayout l12 = BuildRaceLayout(GameBinds(11, 0));
  Check(target(l12, "accelerate") == Slot::kRightUp && target(l12, "brake") == Slot::kRightDown &&
            target(l12, "clutch") == Slot::kLeftTrigger && target(l12, "handbrake") == Slot::kRightTrigger &&
            target(l12, "look_back") == Slot::kA && target(l12, "look_left") == Slot::kX &&
            target(l12, "look_right") == Slot::kB,
        "layout 12: gas and brake on the right stick");
  Check(target(l12, "look_forward") == Slot::kNone && target(l12, "look_straight_back") == Slot::kNone,
        "layout 12: no look forward, no look straight back");
  {
    // The gas ramps on the stick as on the trigger: half after 0.1 s.
    const Pad half = Hold(uint8_t('A' + Race("accelerate")), &l12.remap, 0.1);
    Check(Near(half.ry / 32767.0, 0.5, 0.02) && !half.right_trigger, "layout 12: the gas ramps up the right stick");
    const Pad brake = Hold(uint8_t('A' + Race("brake")), &l12.remap, 0.4);
    Check(brake.ry == -32767 && !brake.left_trigger, "layout 12: the brake is the right stick down");
  }
  const RaceLayout l13 = BuildRaceLayout(GameBinds(12, 0));
  Check(target(l13, "accelerate") == Slot::kLeftTrigger && target(l13, "brake") == Slot::kRightTrigger &&
            target(l13, "look_straight_back") == Slot::kLeftShoulder && target(l13, "clutch") == Slot::kRightShoulder,
        "layout 13: the triggers the other way round");
  const RaceLayout l10 = BuildRaceLayout(GameBinds(9, 0));
  Check(target(l10, "clutch") == Slot::kRightUp && target(l10, "handbrake") == Slot::kRightDown,
        "layout 10: clutch and handbrake on the right stick");
  // The page's swaps on the default layout.
  Check(target(BuildRaceLayout(GameBinds(0, kGears)), "shift_up") == Slot::kX &&
            target(BuildRaceLayout(GameBinds(0, kGears)), "shift_down") == Slot::kB,
        "gears swapped: shift up X, down B");
  Check(target(BuildRaceLayout(GameBinds(0, kHandbrakeClutch)), "handbrake") == Slot::kLeftShoulder &&
            target(BuildRaceLayout(GameBinds(0, kHandbrakeClutch)), "clutch") == Slot::kA,
        "handbrake and clutch swapped");
  Check(target(BuildRaceLayout(GameBinds(0, kCameraLookBack)), "camera") == Slot::kRightShoulder &&
            target(BuildRaceLayout(GameBinds(0, kCameraLookBack)), "look_straight_back") == Slot::kBack,
        "camera and look back swapped");
  Check(target(BuildRaceLayout(GameBinds(0, kRewindOnBack)), "camera") == Slot::kY &&
            target(BuildRaceLayout(GameBinds(0, kRewindOnBack)), "rewind") == Slot::kBack,
        "rewind on Back: camera Y");
  const RaceLayout dpad = BuildRaceLayout(GameBinds(0, kDpad));
  Check(dpad.fate[Race("telemetry_up")] == Fate::kKept && target(dpad, "telemetry_up") == Slot::kDpadUp &&
            target(dpad, "telemetry_down") == Slot::kDpadDown,
        "D-pad steering: telemetry has no control; its keys keep the D-pad's up / down, free there");
  const RaceLayout l10cam = BuildRaceLayout(GameBinds(9, kCameraLookBack));
  Check(target(l10cam, "camera") == Slot::kNone && target(l10cam, "look_straight_back") == Slot::kBack,
        "layout 10 with camera / look back: no camera control, look back on Back");
  // A pad layout read before the game's first build (no remap) is the default.
  Check(SamePad(Hold(uint8_t('A' + Race("handbrake")), nullptr, 0.1), Hold(uint8_t('A' + Race("handbrake")), &plain.remap, 0.1)),
        "no layout yet: the default");
  // Menus and free cameras ignore the layout.
  {
    Mapper m;
    Options o;
    o.race_remap = &l2.remap;
    Keys k;
    m.Update(In(k, Context::kMenu, 0), o, Tuning());
    k.Press({key::kEnter});
    Check(m.Update(In(k, Context::kMenu, 0.016), o, Tuning()).buttons == kA, "the menus: Enter still A");
  }
}

// ----, GitHub issue 81: the race's mouse camera ----------------------------------------------------------

bool SamePadNoCamera(const Pad& a, const Pad& b) {
  return a.buttons == b.buttons && a.left_trigger == b.left_trigger && a.right_trigger == b.right_trigger &&
         a.lx == b.lx && a.ly == b.ly && a.rx == b.rx && a.ry == b.ry && a.capture_mouse == b.capture_mouse;
}

void TestRaceMouseCamera() {
  using key::Letter;
  constexpr double kPi = 3.14159265358979323846;
  const BindingSet& d = BindingSet::Defaults();

  // The action: RACE's last, the right mouse button in both layouts, no pad control (so no race table entry), and the
  // menus' right button still B.
  Check(FindAction(Group::kRace, "mouse_camera") == int(kRaceMouseCamera), "mouse camera: the RACE action's index");
  Check(std::string(Actions(Group::kRace)[kRaceMouseCamera].label) == "MOUSE CAMERA (HOLD)", "mouse camera: its label");
  Check(Actions(Group::kRace).size() == 20, "RACE: 20 actions");
  for (Layout l : {Layout::kNumpad, Layout::kNoNumpad}) {
    const KeyList& k = d.Keys(Group::kRace, l, kRaceMouseCamera);
    Check(k.count == 1 && k.keys[0] == key::kRightMouse, "mouse camera: the right mouse button by default");
    Check(!d.Binds(Context::kRace, l, key::kRightMouse), "mouse camera: no entry in the race's pad table");
    Check(Is(Context::kMenu, l, key::kRightMouse, kB), "the menus' right button is still B");
    Check(d.IsDefault(l), "the templates are their own default");
  }

  // Rebound: to X1 (written back as read), and the right button taken by HANDBRAKE leaves it without a key.
  {
    Overrides o;
    const auto problems = ParseOverrides(Group::kRace, "mouse_camera=X1", &o);
    Check(problems.empty(), "mouse_camera=X1 reads");
    const BindingSet set(o);
    const KeyList& k = set.Keys(Group::kRace, Layout::kNumpad, kRaceMouseCamera);
    Check(k.count == 1 && k.keys[0] == key::kMouseBack, "mouse_camera=X1: the side button");
    Check(FormatOverrides(Group::kRace, o) == "mouse_camera=X1", "mouse_camera=X1 written back");
    Check(!set.Binds(Context::kRace, Layout::kNumpad, key::kMouseBack), "X1 as the mouse camera: no pad entry");
  }
  {
    Overrides o;
    ParseOverrides(Group::kRace, "handbrake=RMB", &o);
    const BindingSet set(o);
    Check(set.Keys(Group::kRace, Layout::kNumpad, kRaceMouseCamera).count == 0,
          "handbrake=RMB: the mouse camera left without a key");
    Check(Does(set, Context::kRace, Layout::kNumpad, key::kRightMouse, kA), "handbrake=RMB: the right button is A");
  }

  // The angle: an angle per count, wrapped.
  Check(Near(TurnYaw(0.0, 900, 0.1, 1.0), kPi / 2, 1e-9), "900 counts at 0.1 degrees: a quarter turn right");
  Check(Near(TurnYaw(0.0, -900, 0.1, 1.0), -kPi / 2, 1e-9), "-900 counts: a quarter turn left");
  Check(Near(TurnYaw(0.0, 450, 0.1, 2.0), kPi / 2, 1e-9), "sensitivity 2: half the counts");
  Check(Near(TurnYaw(0.0, 1900, 0.1, 1.0), -170.0 * kPi / 180.0, 1e-9), "190 degrees is -170");
  Check(Near(TurnYaw(0.0, 3600, 0.1, 1.0), 0.0, 1e-9), "once round: behind again");
  Check(Near(TurnYaw(0.0, 1800, 0.1, 1.0), kPi, 1e-9), "half round: pi, not -pi");
  {
    double yaw = 0.0;
    std::mt19937 rng(426);
    std::uniform_real_distribution<double> step(-500.0, 500.0);
    double sum = 0.0;
    bool inside = true;
    for (int i = 0; i < 100000; ++i) {
      const double dx = step(rng);
      sum += dx;
      yaw = TurnYaw(yaw, dx, 0.1, 1.0);
      inside = inside && yaw > -kPi && yaw <= kPi;
    }
    Check(inside, "100000 random moves: always in (-pi, pi]");
    Check(Near(std::remainder(yaw - sum * 0.1 * kPi / 180.0, 2.0 * kPi), 0.0, 1e-6),
          "100000 random moves: the sum of the moves, wrapped");
  }

  const Tuning t;
  Options o;
  Keys none, rmb;
  rmb.Press({key::kRightMouse});
  auto read = [](const Keys& keys, Context c, double seconds, float dx, bool captured = true) {
    Input in = In(keys, c, seconds);
    in.mouse_dx = dx;
    in.mouse_captured = captured;
    return in;
  };

  // Held: the pointer is held and the angle follows the mouse, the same however the motion falls into reads and
  // whatever their times (no speed, no dead zone, no ramp).
  {
    Mapper m;
    m.Update(read(none, Context::kRace, 1.0 / 60, 0), o, t);
    Pad p = m.Update(read(rmb, Context::kRace, 1.0 / 60, 0), o, t);
    Check(p.camera_held && p.capture_mouse && p.camera_yaw == 0.0f, "held: the pointer is held, the camera behind");
    p = m.Update(read(rmb, Context::kRace, 1.0 / 60, 900), o, t);
    Check(Near(p.camera_yaw, kPi / 2, 1e-5), "900 counts in one read: a quarter turn");
    Mapper slow;
    slow.Update(read(none, Context::kRace, 1.0 / 60, 0), o, t);
    for (int i = 0; i < 90; ++i) p = slow.Update(read(rmb, Context::kRace, i % 2 ? 1.0 / 240 : 1.0 / 30, 10), o, t);
    Check(Near(p.camera_yaw, kPi / 2, 1e-5), "900 counts in 90 reads of mixed times: the same quarter turn");
    Mapper tiny;
    tiny.Update(read(none, Context::kRace, 1.0 / 60, 0), o, t);
    p = tiny.Update(read(rmb, Context::kRace, 1.0 / 60, 1), o, t);
    Check(Near(p.camera_yaw, 0.1 * kPi / 180.0, 1e-7), "one count: 0.1 degrees (no dead zone)");
    // Not yet held by the window: the motion is the cursor's, not taken.
    p = m.Update(read(rmb, Context::kRace, 1.0 / 60, 300, false), o, t);
    Check(Near(p.camera_yaw, kPi / 2, 1e-5), "the pointer not held yet: the motion is not taken");
    // Let go: no angle (the game's look recentres); held again: from behind the car.
    p = m.Update(read(none, Context::kRace, 1.0 / 60, 200), o, t);
    Check(!p.camera_held && p.camera_yaw == 0.0f && !p.capture_mouse, "let go: no camera, the pointer free");
    p = m.Update(read(rmb, Context::kRace, 1.0 / 60, 0), o, t);
    Check(p.camera_held && p.camera_yaw == 0.0f, "held again: from behind the car");
    p = m.Update(read(rmb, Context::kRace, 1.0 / 60, -450), o, t);
    Check(Near(p.camera_yaw, -kPi / 4, 1e-5), "then -450 counts: 45 degrees left");
    // Never recentred while held, however long.
    for (int i = 0; i < 600; ++i) p = m.Update(read(rmb, Context::kRace, 1.0 / 60, 0), o, t);
    Check(Near(p.camera_yaw, -kPi / 4, 1e-5), "held ten seconds still: the angle stays");
    // MOUSE SENSITIVITY scales it.
    Options fast = o;
    fast.mouse_sensitivity = 2.0;
    Mapper f;
    f.Update(read(none, Context::kRace, 1.0 / 60, 0), fast, t);
    p = f.Update(read(rmb, Context::kRace, 1.0 / 60, 450), fast, t);
    Check(Near(p.camera_yaw, kPi / 2, 1e-5), "MOUSE SENSITIVITY 2: twice the angle");
  }

  // The pad is the same as without the feature: what the right button does in a race (nothing) and every other
  // control, held or not; and the camera off (MOUSE LOOK OFF): no camera and no pointer.
  {
    Keys w = rmb;
    w.Press({Letter('W'), Letter('A'), key::Numpad(9)});
    Keys w_only;
    w_only.Press({Letter('W'), Letter('A'), key::Numpad(9)});
    Mapper a, b, off;
    Options camera_off = o;
    camera_off.mouse_camera = false;
    bool same = true, same_off = true, never = true;
    for (int i = 0; i < 120; ++i) {
      const float dx = float((i * 37) % 91) - 45.0f;
      const Pad pa = a.Update(read(w, Context::kRace, 1.0 / 60, dx), o, t);
      const Pad pb = b.Update(read(w_only, Context::kRace, 1.0 / 60, dx), o, t);
      const Pad pc = off.Update(read(w, Context::kRace, 1.0 / 60, dx), camera_off, t);
      Pad pa_free = pa;
      pa_free.capture_mouse = false;
      same = same && SamePadNoCamera(pa_free, pb);
      same_off = same_off && SamePadNoCamera(pc, pb);
      never = never && !pc.camera_held && !pb.camera_held;
    }
    Check(same, "held in a race: every pad control as without the right button");
    Check(same_off, "MOUSE LOOK OFF: the right button does nothing in a race, as before");
    Check(never, "no camera without the key, or with it off");
  }

  // MOUSE STEERING: while the camera is held the mouse turns it, not the wheel (the wheel's spring goes on); let go,
  // the mouse steers again.
  {
    Options s = o;
    s.mouse_steering = true;
    s.speed_sensitivity = 0;
    Mapper m;
    m.Update(read(none, Context::kRace, 0.0, 250), s, t);
    Check(Near(m.steer(), 0.5f), "mouse steering: 250 counts half lock");
    Pad p = m.Update(read(rmb, Context::kRace, 0.0, 400), s, t);
    Check(Near(m.steer(), 0.5f) && Near(p.camera_yaw, 40.0 * kPi / 180.0, 1e-5),
          "held: 400 counts turn the camera, not the wheel");
    for (int i = 0; i < 4; ++i) p = m.Update(read(rmb, Context::kRace, 0.3466 / 4, 0), s, t);  // the spring halves it
    Check(Near(m.steer(), 0.25f, 0.01), "held: the wheel's spring goes on");
    p = m.Update(read(none, Context::kRace, 0.0, 250), s, t);
    Check(!p.camera_held && p.capture_mouse && Near(m.steer(), 0.75f, 0.01), "let go: the mouse steers again");
  }

  // Only in a race: the right button is B in the menus, a free camera and the car view, and no camera there; held as
  // the race starts it waits to be let go (the keys' rule for a screen change).
  {
    Mapper m;
    m.Update(read(none, Context::kMenu, 1.0 / 60, 0), o, t);
    Pad p = m.Update(read(rmb, Context::kMenu, 1.0 / 60, 300), o, t);
    Check(!p.camera_held && (p.buttons & kB), "menus: the right button is B, no camera");
    p = m.Update(read(rmb, Context::kRace, 1.0 / 60, 300), o, t);
    Check(!p.camera_held, "held from the menus into the race: nothing until let go");
    m.Update(read(none, Context::kRace, 1.0 / 60, 0), o, t);
    p = m.Update(read(rmb, Context::kRace, 1.0 / 60, 300), o, t);
    Check(p.camera_held && Near(p.camera_yaw, 30.0 * kPi / 180.0, 1e-5), "pressed in the race: the camera");
    p = m.Update(read(rmb, Context::kMenu, 1.0 / 60, 300), o, t);
    Check(!p.camera_held && !(p.buttons & kB), "paused while held: no camera, and not B until let go");
    Mapper fc;
    fc.Update(read(none, Context::kFreeCamera, 1.0 / 60, 0), o, t);
    p = fc.Update(read(rmb, Context::kFreeCamera, 1.0 / 60, 0), o, t);
    Check(!p.camera_held && (p.buttons & kB), "a free camera: B, no race camera");
  }

  // A rebound key: G holds the camera, the right button then does nothing in a race.
  {
    Overrides ov;
    ParseOverrides(Group::kRace, "mouse_camera=G", &ov);
    const BindingSet set(ov);
    Options g = o;
    g.bindings = &set;
    Keys gk;
    gk.Press({Letter('G')});
    Mapper m;
    m.Update(read(none, Context::kRace, 1.0 / 60, 0), g, t);
    Pad p = m.Update(read(gk, Context::kRace, 1.0 / 60, 900), g, t);
    Check(p.camera_held && Near(p.camera_yaw, kPi / 2, 1e-5), "mouse_camera=G: G holds the camera");
    p = m.Update(read(rmb, Context::kRace, 1.0 / 60, 900), g, t);
    Check(!p.camera_held, "mouse_camera=G: the right button does not");
  }
}

int main() {
  TestControllerLayouts();
  TestHostPages();
  TestImGuiKeys();
  TestSameAsBefore();
  TestOverrides();
  TestSaveFormat();
  TestMalformed();
  TestLockOut();
  TestRandomPresses();
  TestBindings();
  TestRamps();
  TestSteeringKeys();
  TestModifiers();
  TestContexts();
  TestMouse();
  TestMouseSteering();
  TestMouseExtras();
  TestRaceMouseCamera();
  if (g_failed) {
    std::printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  std::printf("keyboard pad: every check passed\n");
  return 0;
}
