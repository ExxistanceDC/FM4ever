// Unit test of the keyboard and mouse pad (app\keyboard_pad.h) and of the SDK keyboard driver's
// modifier rule (SDK patch 129, rex/input/mnk/bind_modifiers.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_keyboard_pad_test
//   out\fm4\fm4_keyboard_pad_test.exe        (exit code 0 = every case passed)
#include <array>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <set>

#include <rex/input/mnk/bind_modifiers.h>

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
  Check(Bindings(menu, np).data() == Bindings(menu, nn).data(), "menu: the same in both layouts");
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

}  // namespace

int main() {
  TestBindings();
  TestRamps();
  TestSteeringKeys();
  TestModifiers();
  TestContexts();
  TestMouse();
  TestMouseSteering();
  if (g_failed) {
    std::printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  std::printf("keyboard pad: every check passed\n");
  return 0;
}
