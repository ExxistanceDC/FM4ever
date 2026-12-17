// Keyboard and mouse as FM4's pad: which key does what on
// which screen, and the analogue feel of keys (steering, throttle and brake ramp by the clock), mouse look by the
// mouse's speed and mouse steering. Pure logic, no SDK or game state: app\keyboard_input.cpp feeds it the keys, the
// mouse and what is on the screen from the SDK's keyboard driver (SDK patch 129, MnkPadMapper), and
// keyboard_pad_test.cpp checks it.
//
// The layouts are FM2023's own two keyboard presets (its default "WASD and NumPad" and "WASD No NumPad"), its key
// to action mapping only, matched to FM4's actions; H (heat / damage) and T (telemetry) are FM4ever's. They are
// templates of the binding table (app\key_bindings.h), which the player's rebound keys go on top of.
#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace fm4::keyboard_pad {

// XInput's button masks (the SDK's X_INPUT_GAMEPAD_* values).
enum Button : uint16_t {
  kDpadUp = 0x0001,
  kDpadDown = 0x0002,
  kDpadLeft = 0x0004,
  kDpadRight = 0x0008,
  kStart = 0x0010,
  kBack = 0x0020,
  kLeftThumb = 0x0040,
  kRightThumb = 0x0080,
  kLeftShoulder = 0x0100,
  kRightShoulder = 0x0200,
  kA = 0x1000,
  kB = 0x2000,
  kX = 0x4000,
  kY = 0x8000,
};

// Keys by their Windows virtual-key numbers (rex::ui::VirtualKey's; the mouse buttons too).
namespace key {
constexpr uint8_t kLeftMouse = 0x01, kRightMouse = 0x02, kMiddleMouse = 0x04;
// The side buttons (X1 "back", X2 "forward") and the wheel's notches as momentary presses (SDK patch 0192: the
// wheel keys are the SDK's own numbers, 0x0A / 0x0B being reserved among Windows' virtual keys).
constexpr uint8_t kMouseBack = 0x05, kMouseForward = 0x06, kWheelUp = 0x0A, kWheelDown = 0x0B;
constexpr uint8_t kBackspace = 0x08, kTab = 0x09, kEnter = 0x0D, kShift = 0x10, kCtrl = 0x11, kAlt = 0x12;
constexpr uint8_t kEscape = 0x1B, kSpace = 0x20, kPageUp = 0x21, kPageDown = 0x22, kEnd = 0x23, kHome = 0x24;
constexpr uint8_t kLeft = 0x25, kUp = 0x26, kRight = 0x27, kDown = 0x28;
constexpr uint8_t kNumpad0 = 0x60;  // to kNumpad0 + 9
constexpr uint8_t kNumpadAdd = 0x6B, kNumpadSubtract = 0x6D;
constexpr uint8_t kSemicolon = 0xBA, kEquals = 0xBB, kMinus = 0xBD, kLeftBracket = 0xDB, kRightBracket = 0xDD;
constexpr uint8_t kQuote = 0xDE;
constexpr uint8_t Letter(char c) { return uint8_t(c); }  // 'A'..'Z', '0'..'9'
constexpr uint8_t Numpad(int digit) { return uint8_t(kNumpad0 + digit); }
}  // namespace key

// What is on the screen, which decides what the keys do.
enum class Context : uint8_t {
  kMenu,        // menus, the pre-race and results scenes, replays, pause
  kRace,        // the player driving
  kFreeCamera,  // a camera the right stick flies: photo mode, the Extreme Camera, Autovista
  kCarLook,     // the dealership's and garage's car view in its FREE LOOK: the right stick turns round the car
};

// The keyboard layouts (KEYBOARD + MOUSE > KEYBOARD LAYOUT): FM2023's default and its no-numpad preset.
enum class Layout : uint8_t { kNumpad, kNoNumpad };

// What a key moves besides buttons.
enum class Axis : uint8_t { kNone, kLeftX, kLeftY, kRightX, kRightY, kLeftTrigger, kRightTrigger };

struct Binding {
  uint8_t key;
  uint16_t buttons;          // Button masks
  Axis axis = Axis::kNone;   // and / or an axis, pushed fully in `direction`
  int8_t direction = 0;      // +1 / -1 (triggers +1)
};

// The keys of a context with no key rebound (the layout's template; app\key_bindings.h makes the tables, with the
// player's overrides too). In a race the steering (left X) and the pedals (the triggers) ramp; elsewhere every key
// is all or nothing. (On the warning and title screens A's first key, Enter on the templates, is START as well as A:
// Mapper adds it.)
std::span<const Binding> Bindings(Context context, Layout layout);

class BindingSet;  // app\key_bindings.h
struct RaceRemap;  // app\drive_layout.h

// Speed-sensitive steering (KEYBOARD + MOUSE > SPEED-SENSITIVE STEERING): the keys' (and the mouse's) steering lock at
// speed. 0 OFF, 1 LOW, 2 MEDIUM, 3 HIGH.
float SteeringLock(int sensitivity, float speed_kmh);

// Moves `x` towards `target` over `seconds`: away from the centre (0) at `out_rate` per second, back towards it
// at `back_rate`; a target on the other side is reached through the centre, at back_rate to it, then out_rate.
float StepAxis(float x, float target, float out_rate, float back_rate, float seconds);

// The mouse's speed, in pixels a second, from its motion and the clock: the motion of every read is gathered and
// divided by the time it took, once at least kMinWindow has passed, so several reads in a frame (the game's and
// the host's) see the same speed and the frame rate does not change it.
class MouseSpeed {
 public:
  static constexpr double kMinWindow = 1.0 / 120.0;  // seconds
  void Add(float dx, float dy, double seconds);
  void Reset();
  double x() const { return vx_; }
  double y() const { return vy_; }

 private:
  double acc_x_ = 0, acc_y_ = 0, acc_t_ = 0;
  double vx_ = 0, vy_ = 0;
};

// A stick value from a mouse speed: speed * sensitivity / full_speed, shaped for FM4's look cameras, which square
// the stick (keeping its sign) past a dead zone - so the square root, lifted by `lift` past the dead zone. 0 stays 0.
float LookStick(double speed, double sensitivity, double full_speed, double lift);

// The race's mouse camera (GitHub issue 81): the camera's angle round the car after the mouse moved `dx`
// counts, in radians, + turning the view to the right as the right stick's LOOK RIGHT does; wrapped to (-pi, pi], so
// the camera can go round and round. Each count turns it by `degrees_per_count` x `sensitivity`: an angle, not a
// speed, so the frame rate and how the reads fall play no part.
double TurnYaw(double yaw, double dx, double degrees_per_count, double sensitivity);

struct Tuning {
  float steer_speed = 4.0f;    // per second, out towards full lock (a quarter second)
  float steer_return = 8.0f;   // per second, back to the centre
  float pedal_rise = 5.0f;     // per second (a fifth of a second to full)
  float pedal_fall = 10.0f;    // per second
  double look_full_speed = 1500.0;  // mouse pixels a second for a full stick at sensitivity 1
  double look_lift = 0.2;           // LookStick's lift
  float steer_pixels = 500.0f;      // mouse pixels from the centre to full lock
  float steer_centring = 2.0f;      // the mouse wheel's spring, per second (exponential)
  double camera_degrees = 0.1;      // the race's mouse camera: degrees a mouse count at sensitivity 1
};

struct Options {
  Layout layout = Layout::kNumpad;
  const BindingSet* bindings = nullptr;  // the keys in force (none: the layouts' templates, BindingSet::Defaults)
  // In a race, where the RACE actions' controls go under the CONTROLLER page's layout (none:
  // the default layout's controls, as the bindings name them).
  const RaceRemap* race_remap = nullptr;
  int speed_sensitivity = 1;  // LOW
  bool mouse_look = true;
  double mouse_sensitivity = 1.0;  // mouse look's and the race's mouse camera's
  bool mouse_steering = false;
  // The race's mouse camera: while MOUSE CAMERA (HOLD)'s key is held in a race, the mouse turns the camera round the
  // car (and does not steer).
  bool mouse_camera = true;
};

struct Input {
  const bool* keys = nullptr;  // 256, by key number
  double seconds = 0.0;        // since the previous read
  float mouse_dx = 0, mouse_dy = 0;
  bool mouse_captured = false;  // the motion is the mouse's own (pointer held), not the cursor's
  Context context = Context::kMenu;
  bool start_screens = false;  // the warning and title screens: A's first key (Enter) is START too
  float speed_kmh = 0.0f;      // the player's car, in a race
};

struct Pad {
  uint16_t buttons = 0;
  uint8_t left_trigger = 0, right_trigger = 0;
  int16_t lx = 0, ly = 0, rx = 0, ry = 0;
  bool capture_mouse = false;  // the pointer is to be held: mouse look or mouse steering is in use here
  // The race's mouse camera: held now, and the camera's angle round the car (TurnYaw's; 0 = behind the car as the
  // hold began). Not held: the game's own look (and its recentring) has the camera.
  bool camera_held = false;
  float camera_yaw = 0.0f;
};

// The keyboard's pad over time. One per device; every read of the device goes through Update.
class Mapper {
 public:
  Pad Update(const Input& in, const Options& options, const Tuning& tuning);

  // For the tests and the log.
  float steer() const { return steer_; }
  float throttle() const { return throttle_; }
  float brake() const { return brake_; }
  Context context() const { return context_; }
  bool camera_held() const { return camera_held_; }
  double camera_yaw() const { return camera_yaw_; }

 private:
  Context context_ = Context::kMenu;
  bool first_ = true;
  std::array<bool, 256> suppressed_{};  // held when the screen changed: ignored until let go
  std::array<bool, 256> previous_{};
  int8_t last_steer_key_ = 0;           // the steering key pressed last (-1 left, +1 right)
  bool steer_by_mouse_ = false;         // the wheel was last moved by the mouse (its spring returns it)
  float steer_ = 0, throttle_ = 0, brake_ = 0;
  bool camera_held_ = false;  // the race's mouse camera
  double camera_yaw_ = 0.0;
  MouseSpeed mouse_;
};

}  // namespace fm4::keyboard_pad
