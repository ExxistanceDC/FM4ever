// Keyboard and mouse as a controller (see keyboard_input.h).
//
// What is on the screen, read without touching input (the mapper runs inside the SDK's pad read):
//   - a race: the world's mode is 2 (live driving; gpu\render_rate.h) and the player's car is being driven, not
//     paused, not a replay (game\pad_effects.h PlayerDriving) - so the pre-race scene (mode 0), the intro (1), the
//     results (3), the pause menu and rewind are menus;
//   - a free camera: photo mode in a race or replay (mode 5), the garage's photo mode (its camera ran within
//     250 ms), the Extreme Camera on, or Autovista with the controller (game\extreme_camera.h);
//   - the dealership's and garage's car view in its FREE LOOK (game\extreme_camera.h CarViewFreeLook): the arrows
//     and W A S D too turn round the car, and the mouse;
//   - otherwise the menus. The warning and title screens (game\quit_game.h StartScreens) make Enter START too.
#include "app/keyboard_input.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

#include <rex/cvar.h>
#include <rex/input/mnk/mnk_input_driver.h>
#include <rex/logging.h>

#include "app/guide.h"
#include "app/keyboard_pad.h"
#include "game/extreme_camera.h"
#include "game/pad_effects.h"
#include "game/quit_game.h"
#include "gpu/render_rate.h"

// KEYBOARD + MOUSE rows (app\user_settings.cpp).
REXCVAR_DEFINE_INT32(fm4_keyboard_layout, 0, "FM4",
                     "Keyboard + Mouse > KEYBOARD LAYOUT: 0 FM2023's default (W A S D, the numpad for the "
                     "handbrake, gears, clutch and looking round), 1 its no-numpad layout (Space handbrake, "
                     "Page Down / Page Up gears, Shift clutch, the arrows look)")
    .range(0, 1);
REXCVAR_DEFINE_INT32(fm4_speed_steering, 1, "FM4",
                     "Keyboard + Mouse > SPEED-SENSITIVE STEERING: the keys' and the mouse's steering lock "
                     "shrinks with speed - 0 off, 1 low, 2 medium, 3 high")
    .range(0, 3);
REXCVAR_DEFINE_BOOL(fm4_mouse_look, true, "FM4",
                    "Keyboard + Mouse > MOUSE LOOK: the mouse turns the photo camera, the Extreme Camera and "
                    "Autovista's camera; the pointer is held only there");
REXCVAR_DEFINE_DOUBLE(fm4_mouse_sensitivity, 1.0, "FM4",
                      "Keyboard + Mouse > MOUSE SENSITIVITY: mouse look's speed")
    .range(0.1, 5.0);
REXCVAR_DEFINE_BOOL(fm4_mouse_steering, false, "FM4",
                    "Keyboard + Mouse > MOUSE STEERING: in a race the mouse steers (a wheel that springs back "
                    "to the centre; the steering keys win while held), the pointer held");
// The feel, hidden: tuned with the player.
REXCVAR_DEFINE_DOUBLE(fm4_keyboard_steer_speed, 4.0, "FM4",
                      "Keyboard steering: how fast the wheel turns towards full lock, per second")
    .range(0.5, 50.0);
REXCVAR_DEFINE_DOUBLE(fm4_keyboard_steer_return, 8.0, "FM4",
                      "Keyboard steering: how fast the wheel comes back to the centre, per second")
    .range(0.5, 50.0);
REXCVAR_DEFINE_DOUBLE(fm4_keyboard_pedal_rise, 5.0, "FM4",
                      "Keyboard throttle and brake: how fast a pedal goes down, per second")
    .range(0.5, 100.0);
REXCVAR_DEFINE_DOUBLE(fm4_keyboard_pedal_fall, 10.0, "FM4",
                      "Keyboard throttle and brake: how fast a pedal comes up, per second")
    .range(0.5, 100.0);
REXCVAR_DEFINE_DOUBLE(fm4_mouse_look_full_speed, 1500.0, "FM4",
                      "Mouse look: the mouse speed, in pixels a second, that turns the camera at its "
                      "fastest (MOUSE SENSITIVITY divides it)")
    .range(50.0, 50000.0);
REXCVAR_DEFINE_DOUBLE(fm4_mouse_look_lift, 0.2, "FM4",
                      "Mouse look: the least stick a moving mouse gives, past the cameras' dead "
                      "zone")
    .range(0.0, 0.9);
REXCVAR_DEFINE_DOUBLE(fm4_mouse_steer_pixels, 500.0, "FM4",
                      "Mouse steering: mouse pixels from the centre to full lock")
    .range(20.0, 20000.0);
REXCVAR_DEFINE_DOUBLE(fm4_mouse_steer_centring, 2.0, "FM4",
                      "Mouse steering: the wheel's spring back to the centre, per second (0: none)")
    .range(0.0, 50.0);
#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_BOOL(fm4_debug_keyboard_log, false, "FM4",
                    "Test aid: log the keyboard pad (what the keys and mouse give the game) four times a "
                    "second while it is not at rest, and what is on the screen (race, menus, free "
                    "camera) as it changes");
#endif

namespace fm4::keyboard_input {
namespace {

namespace kp = fm4::keyboard_pad;

kp::Mapper g_mapper;  // under the SDK driver's lock (one keyboard device)
bool g_logged_capture = false;
#if FM4EVER_DEV_TOOLS
int64_t g_next_log_ms = 0;

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
#endif

const char* NameOf(kp::Context c) {
  switch (c) {
    case kp::Context::kRace:
      return "race";
    case kp::Context::kFreeCamera:
      return "free camera";
    case kp::Context::kCarLook:
      return "car view free look";
    default:
      return "menus";
  }
}

kp::Context CurrentContext(float* speed_kmh) {
  // The in-game guide is a menu over whatever is under it: Esc closes it, also in a race.
  if (fm4::guide::Showing()) return kp::Context::kMenu;
  if (fm4::extreme_camera::CarViewFreeLook()) return kp::Context::kCarLook;
  const int32_t mode = fm4::gpu::GameWorldMode();
  if (mode == 5 || fm4::gpu::GaragePhotoCameraRan(250) || fm4::extreme_camera::On() ||
      fm4::extreme_camera::AutovistaHasInput()) {
    return kp::Context::kFreeCamera;
  }
  if (mode == 2 && fm4::pad_effects::PlayerDriving(speed_kmh)) return kp::Context::kRace;
  return kp::Context::kMenu;
}

rex::input::mnk::MnkPad Map(const rex::input::mnk::MnkFrame& frame) {
  kp::Options options;
  options.layout = REXCVAR_GET(fm4_keyboard_layout) == 1 ? kp::Layout::kNoNumpad : kp::Layout::kNumpad;
  options.speed_sensitivity = std::clamp(REXCVAR_GET(fm4_speed_steering), 0, 3);
  options.mouse_look = REXCVAR_GET(fm4_mouse_look);
  options.mouse_sensitivity = REXCVAR_GET(fm4_mouse_sensitivity);
  options.mouse_steering = REXCVAR_GET(fm4_mouse_steering);
  kp::Tuning tuning;
  tuning.steer_speed = float(REXCVAR_GET(fm4_keyboard_steer_speed));
  tuning.steer_return = float(REXCVAR_GET(fm4_keyboard_steer_return));
  tuning.pedal_rise = float(REXCVAR_GET(fm4_keyboard_pedal_rise));
  tuning.pedal_fall = float(REXCVAR_GET(fm4_keyboard_pedal_fall));
  tuning.look_full_speed = REXCVAR_GET(fm4_mouse_look_full_speed);
  tuning.look_lift = REXCVAR_GET(fm4_mouse_look_lift);
  tuning.steer_pixels = float(REXCVAR_GET(fm4_mouse_steer_pixels));
  tuning.steer_centring = float(REXCVAR_GET(fm4_mouse_steer_centring));

  kp::Input in;
  in.keys = frame.key_down;
  in.seconds = frame.seconds;
  in.mouse_dx = frame.mouse_dx;
  in.mouse_dy = frame.mouse_dy;
  in.mouse_captured = frame.mouse_captured;
  in.context = CurrentContext(&in.speed_kmh);
  in.start_screens = in.context == kp::Context::kMenu && fm4::quit_game::StartScreens();

  const kp::Context before = g_mapper.context();
  const kp::Pad pad = g_mapper.Update(in, options, tuning);
  if (g_mapper.context() != before) {
    REXLOG_INFO("[keyboard] {} (keys: {} layout{})", NameOf(g_mapper.context()),
                options.layout == kp::Layout::kNoNumpad ? "no-numpad" : "numpad",
                pad.capture_mouse ? "; the mouse is held" : "");
  }
  if (pad.capture_mouse != g_logged_capture && frame.mouse_captured == pad.capture_mouse) {
    g_logged_capture = pad.capture_mouse;
    REXLOG_INFO("[keyboard] mouse {}", pad.capture_mouse ? "held (mouse look or steering)" : "free");
  }
#if FM4EVER_DEV_TOOLS
  if (REXCVAR_GET(fm4_debug_keyboard_log)) {
    const bool rest = !pad.buttons && !pad.left_trigger && !pad.right_trigger && !pad.lx && !pad.ly && !pad.rx &&
                      !pad.ry;
    const int64_t now = NowMs();
    if (!rest && now >= g_next_log_ms) {
      g_next_log_ms = now + 250;
      REXLOG_INFO("[keyboard] {}: buttons {:04X} LT {} RT {} L {} {} R {} {} (steer {:.2f} throttle {:.2f} brake "
                  "{:.2f}, {:.0f} km/h, mouse {:.0f} {:.0f}{})",
                  NameOf(g_mapper.context()), pad.buttons, pad.left_trigger, pad.right_trigger, pad.lx, pad.ly,
                  pad.rx, pad.ry, g_mapper.steer(), g_mapper.throttle(), g_mapper.brake(), in.speed_kmh,
                  frame.mouse_dx, frame.mouse_dy, frame.mouse_captured ? " held" : "");
    }
  }
#endif

  rex::input::mnk::MnkPad out;
  out.buttons = pad.buttons;
  out.left_trigger = pad.left_trigger;
  out.right_trigger = pad.right_trigger;
  out.thumb_lx = pad.lx;
  out.thumb_ly = pad.ly;
  out.thumb_rx = pad.rx;
  out.thumb_ry = pad.ry;
  out.capture_mouse = pad.capture_mouse;
  return out;
}

}  // namespace

int PromptSet() {
  float speed = 0.0f;
  switch (CurrentContext(&speed)) {
    case kp::Context::kRace:
      return REXCVAR_GET(fm4_keyboard_layout) == 1 ? 2 : 1;
    case kp::Context::kFreeCamera:
    case kp::Context::kCarLook:
      return 3;
    default:
      return 0;
  }
}

void Install() {
  // The keyboard and mouse are a controller unless a config says otherwise.
  if (rex::cvar::GetFlagSource("mnk_mode") == rex::cvar::Source::kDefault) {
    rex::cvar::SetFlagByName("mnk_mode", "true");
  }
  rex::input::mnk::SetPadMapper(Map);
#if FM4EVER_DEV_TOOLS
  // The test aid also follows what is on the screen without the keyboard being read (a test run's window is
  // not in front, and the driver reads nothing then): each change, ten times a second at most.
  if (REXCVAR_GET(fm4_debug_keyboard_log)) {
    std::thread([] {
      kp::Context last = kp::Context::kMenu;
      bool start_screens = true;
      for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        float speed = 0.0f;
        const kp::Context now = CurrentContext(&speed);
        const bool start = fm4::quit_game::StartScreens();
        if (now == last && start == start_screens) continue;
        REXLOG_INFO("[keyboard] screen: {}{} (world mode {}, {:.0f} km/h)", NameOf(now),
                    start ? ", the warning or title screens" : "", fm4::gpu::GameWorldMode(), speed);
        last = now;
        start_screens = start;
      }
    }).detach();
  }
#endif
  REXLOG_INFO("[keyboard] keyboard and mouse {}: {} layout, speed-sensitive steering {}, mouse look {}, mouse "
              "steering {}",
              rex::cvar::GetFlagByName("mnk_mode") == "true" ? "on" : "off",
              REXCVAR_GET(fm4_keyboard_layout) == 1 ? "no-numpad" : "numpad", REXCVAR_GET(fm4_speed_steering),
              REXCVAR_GET(fm4_mouse_look) ? "on" : "off", REXCVAR_GET(fm4_mouse_steering) ? "on" : "off");
}

}  // namespace fm4::keyboard_input
