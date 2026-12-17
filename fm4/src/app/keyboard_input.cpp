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
//   - otherwise the menus. The warning and title screens (game\quit_game.h StartScreens) make A's first key (Enter)
//     START too.
// FM4ever's own pages (the guide, a page that owns the controller, a MenuKeysPage) make it the menus whatever is
// under them: they read the keyboard as the pad.
#include "app/keyboard_input.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/input/mnk/mnk_input_driver.h>
#include <rex/logging.h>

#include "app/drive_layout.h"
#include "app/guide.h"
#include "app/host_input.h"
#include "app/key_bindings.h"
#include "app/key_prompt_art.h"
#include "app/keyboard_pad.h"
#include "game/controller_layout.h"
#include "game/extreme_camera.h"
#include "game/pad_effects.h"
#include "game/quit_game.h"
#include "game/race_mouse_camera.h"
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
                    "Autovista's camera, and in a race the camera round the car while MOUSE CAMERA (HOLD)'s "
                    "key is held (the right mouse button); the pointer is held only then");
REXCVAR_DEFINE_DOUBLE(fm4_mouse_sensitivity, 1.0, "FM4",
                      "Keyboard + Mouse > MOUSE SENSITIVITY: mouse look's speed, and how far the race's "
                      "mouse camera turns for a move of the mouse")
    .range(0.1, 5.0);
REXCVAR_DEFINE_BOOL(fm4_mouse_steering, false, "FM4",
                    "Keyboard + Mouse > MOUSE STEERING: in a race the mouse steers (a wheel that springs back "
                    "to the centre; the steering keys win while held), the pointer held");
// The rebound keys (app\key_bindings.h): what differs from the KEYBOARD LAYOUT, per context.
REXCVAR_DEFINE_STRING(fm4_keys_menu, "", "FM4",
                      "Keyboard + Mouse > KEY BINDINGS, the menus: the actions whose keys differ from the keyboard "
                      "layout's, as action=Key,Key;... (up to 3 keys; e.g. \"a=Return,Space,G;x=F\"; "
                      "\"x=\" leaves X without a key); empty: the layout's own");
REXCVAR_DEFINE_STRING(fm4_keys_race, "", "FM4",
                      "Keyboard + Mouse > KEY BINDINGS, driving: as fm4_keys_menu (e.g. "
                      "\"accelerate=W,Up;handbrake=Space\")");
REXCVAR_DEFINE_STRING(fm4_keys_camera, "", "FM4",
                      "Keyboard + Mouse > KEY BINDINGS, photo mode, the Extreme Camera and Autovista (the "
                      "menu keys act there too): as fm4_keys_menu (e.g. \"zoom_in=Z;roll_left=Q\")");
REXCVAR_DECLARE(bool, mnk_mode);
REXCVAR_DECLARE(bool, mnk_passthrough);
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
REXCVAR_DEFINE_DOUBLE(fm4_mouse_camera_degrees, 0.1, "FM4",
                      "The race's mouse camera: degrees the camera turns round the car per mouse count at "
                      "MOUSE SENSITIVITY 1.00 (0.1: 3600 counts once round)")
    .range(0.005, 2.0);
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
std::atomic<int> g_menu_pages{0};  // MenuKeysPage's alive

// The keys in force: made from the fm4_keys_* strings by ReloadBindings, replaced whole, read by every
// pad read.
std::mutex g_bindings_mutex;
std::shared_ptr<const kp::BindingSet> g_bindings;

// The KEY BINDINGS screen's "press a key": fed by the pad reads (Map) while it runs, the pad idle
// meanwhile; the keys held when it ends are kept out of the pad until let go (the key just bound, or the Esc that
// cancelled, does not act on the screen too).
std::mutex g_capture_mutex;
kp::KeyCapture g_capture;                    // under g_capture_mutex
kp::KeyCapture::Event g_capture_event;       // the latest, until taken
bool g_capture_mask_pending = false;         // the next read takes the held keys into the mask
std::array<bool, 256> g_capture_mask{};      // keys kept out of the pad until let go

double CaptureClock() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Under g_capture_mutex: one read of the keys while a capture runs.
void UpdateCaptureLocked(const bool* keys) {
  const kp::KeyCapture::Event event = g_capture.Update(keys, CaptureClock());
  if (event.kind != kp::KeyCapture::Kind::kWaiting) g_capture_event = event;
  if (!g_capture.active()) g_capture_mask_pending = true;
}

std::string& KeysCvar(kp::Group group) {
  switch (group) {
    case kp::Group::kRace:
      return REXCVAR_GET(fm4_keys_race);
    case kp::Group::kCameras:
      return REXCVAR_GET(fm4_keys_camera);
    default:
      return REXCVAR_GET(fm4_keys_menu);
  }
}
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
  // The in-game guide is a menu over whatever is under it: Esc closes it, also in a race. So are
  // FM4ever's other pages (they read the keyboard as the pad, by the menus' bindings).
  // (PageOwnsController, not GuestBlocked: this runs inside the input system's locks.)
  if (fm4::guide::Showing() || g_menu_pages.load(std::memory_order_relaxed) > 0 ||
      fm4::host_input::PageOwnsController()) {
    return kp::Context::kMenu;
  }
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
  const std::shared_ptr<const kp::BindingSet> bindings = CurrentBindings();
  // The CONTROLLER page's layout: guest user 0's, the player's (FM4ever plays on user 0, the
  // first-user rule of host_input::FirstPadFollowsPress); a real pad keeps the game's own mapping.
  const std::shared_ptr<const kp::RaceLayout> race = fm4::controller_layout::RaceLayoutFor(0);
  kp::Options options;
  options.layout = REXCVAR_GET(fm4_keyboard_layout) == 1 ? kp::Layout::kNoNumpad : kp::Layout::kNumpad;
  options.bindings = bindings.get();
  options.race_remap = race ? &race->remap : nullptr;
  options.speed_sensitivity = std::clamp(REXCVAR_GET(fm4_speed_steering), 0, 3);
  options.mouse_look = REXCVAR_GET(fm4_mouse_look);
  options.mouse_sensitivity = REXCVAR_GET(fm4_mouse_sensitivity);
  options.mouse_steering = REXCVAR_GET(fm4_mouse_steering);
  // The race's mouse camera goes with MOUSE LOOK: the mouse turns cameras, or does not.
  options.mouse_camera = REXCVAR_GET(fm4_mouse_look);
  kp::Tuning tuning;
  tuning.steer_speed = float(REXCVAR_GET(fm4_keyboard_steer_speed));
  tuning.steer_return = float(REXCVAR_GET(fm4_keyboard_steer_return));
  tuning.pedal_rise = float(REXCVAR_GET(fm4_keyboard_pedal_rise));
  tuning.pedal_fall = float(REXCVAR_GET(fm4_keyboard_pedal_fall));
  tuning.look_full_speed = REXCVAR_GET(fm4_mouse_look_full_speed);
  tuning.look_lift = REXCVAR_GET(fm4_mouse_look_lift);
  tuning.steer_pixels = float(REXCVAR_GET(fm4_mouse_steer_pixels));
  tuning.steer_centring = float(REXCVAR_GET(fm4_mouse_steer_centring));
  tuning.camera_degrees = REXCVAR_GET(fm4_mouse_camera_degrees);

  // "Press a key" (the KEY BINDINGS screen): the keys go to the capture and the pad is idle; after it, what was
  // held then stays out of the pad until let go.
  std::array<bool, 256> keys;
  std::copy(frame.key_down, frame.key_down + 256, keys.begin());
  {
    std::lock_guard lock(g_capture_mutex);
    if (g_capture.active()) {
      UpdateCaptureLocked(frame.key_down);
      if (g_capture.active() || g_capture_mask_pending) {
        if (g_capture_mask_pending) {
          g_capture_mask = keys;
          g_capture_mask_pending = false;
        }
        return {};
      }
    }
    if (g_capture_mask_pending) {
      g_capture_mask = keys;
      g_capture_mask_pending = false;
    }
    for (size_t k = 0; k < keys.size(); ++k) {
      if (g_capture_mask[k] && !keys[k]) g_capture_mask[k] = false;
      keys[k] = keys[k] && !g_capture_mask[k];
    }
  }

  kp::Input in;
  in.keys = keys.data();
  in.seconds = frame.seconds;
  in.mouse_dx = frame.mouse_dx;
  in.mouse_dy = frame.mouse_dy;
  in.mouse_captured = frame.mouse_captured;
  in.context = CurrentContext(&in.speed_kmh);
  in.start_screens = in.context == kp::Context::kMenu && fm4::quit_game::StartScreens();

  const kp::Context before = g_mapper.context();
  const kp::Pad pad = g_mapper.Update(in, options, tuning);
  // The race's mouse camera: the game's camera code takes the angle at its next look read.
  fm4::race_mouse_camera::FromMouse(pad.camera_held, pad.camera_yaw);
  if (g_mapper.context() != before) {
    REXLOG_INFO("[keyboard] {} (keys: {} layout{})", NameOf(g_mapper.context()),
                options.layout == kp::Layout::kNoNumpad ? "no-numpad" : "numpad",
                pad.capture_mouse ? "; the mouse is held" : "");
  }
  // (Not for each hold of the race's mouse camera: race_mouse_camera.cpp logs its first use.)
  const bool capture = pad.capture_mouse && !(pad.camera_held && !options.mouse_steering);
  if (capture != g_logged_capture && frame.mouse_captured == pad.capture_mouse) {
    g_logged_capture = capture;
    REXLOG_INFO("[keyboard] mouse {}", capture ? "held (mouse look or steering)" : "free");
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

void ReloadBindings() {
  kp::Overrides overrides;
  std::vector<std::string> problems;
  std::array<std::string, kp::kGroupCount> texts;
  for (kp::Group g : {kp::Group::kMenus, kp::Group::kRace, kp::Group::kCameras}) {
    texts[size_t(g)] = KeysCvar(g);
    const std::vector<std::string> p = kp::ParseOverrides(g, texts[size_t(g)], &overrides);
    problems.insert(problems.end(), p.begin(), p.end());
  }
  auto set = std::make_shared<const kp::BindingSet>(std::move(overrides), &problems);
  for (const std::string& p : problems) REXLOG_WARN("[keyboard] key bindings: {}", p);
  if (set->overrides().Count() == 0) {
    REXLOG_INFO("[keyboard] key bindings: the keyboard layout's own");
  } else {
    std::string changed;
    for (kp::Group g : {kp::Group::kMenus, kp::Group::kRace, kp::Group::kCameras}) {
      const std::string text = kp::FormatOverrides(g, set->overrides());
      if (!text.empty()) changed += fmt::format("{}{} = \"{}\"", changed.empty() ? "" : "; ", kp::CvarName(g), text);
    }
    REXLOG_INFO("[keyboard] key bindings: {} action(s) rebound: {}", set->overrides().Count(), changed);
  }
  {
    std::lock_guard lock(g_bindings_mutex);
    g_bindings = std::move(set);
  }
  // The prompts and their words follow.
  fm4::key_prompt_art::NoteBindingsChanged();
}

std::shared_ptr<const keyboard_pad::BindingSet> CurrentBindings() {
  std::lock_guard lock(g_bindings_mutex);
  if (!g_bindings) {
    // Before ReloadBindings (Install): the templates.
    return std::shared_ptr<const kp::BindingSet>(std::shared_ptr<const kp::BindingSet>(),
                                                 &kp::BindingSet::Defaults());
  }
  return g_bindings;
}

bool KeyboardIsPad() { return REXCVAR_GET(mnk_mode) && !REXCVAR_GET(mnk_passthrough); }

namespace {
kp::Layout CurrentLayout() {
  return REXCVAR_GET(fm4_keyboard_layout) == 1 ? kp::Layout::kNoNumpad : kp::Layout::kNumpad;
}
}  // namespace

bool MenuKeyFree(uint8_t key) { return !CurrentBindings()->Binds(kp::Context::kMenu, CurrentLayout(), key); }

float FreeWheel(float scroll) {
  if (scroll == 0.0f || !KeyboardIsPad()) return scroll;
  return MenuKeyFree(scroll > 0.0f ? kp::key::kWheelUp : kp::key::kWheelDown) ? scroll : 0.0f;
}

kp::KeyList MenuKeys(std::string_view action) {
  const int index = kp::FindAction(kp::Group::kMenus, action);
  if (index < 0) return {};
  return CurrentBindings()->Keys(kp::Group::kMenus, CurrentLayout(), size_t(index));
}

size_t ChangedCount() { return kp::ChangedCount(*CurrentBindings(), CurrentLayout()); }

void BeginCapture() {
  std::lock_guard lock(g_capture_mutex);
  g_capture.Begin();
  g_capture_event = {};
  g_capture_mask_pending = false;
}

void EndCapture() {
  std::lock_guard lock(g_capture_mutex);
  if (!g_capture.active()) return;
  g_capture.Stop();
  g_capture_mask_pending = true;
}

kp::KeyCapture::Event TakeCaptureEvent() {
  std::lock_guard lock(g_capture_mutex);
  const kp::KeyCapture::Event event = g_capture_event;
  g_capture_event = {};
  return event;
}

float CaptureEscHeld() {
  std::lock_guard lock(g_capture_mutex);
  return g_capture.EscHeld(CaptureClock());
}

void FeedCapture(const bool* keys) {
  std::lock_guard lock(g_capture_mutex);
  if (g_capture.active()) UpdateCaptureLocked(keys);
}

MenuKeysPage::MenuKeysPage() { g_menu_pages.fetch_add(1); }
MenuKeysPage::~MenuKeysPage() { g_menu_pages.fetch_sub(1); }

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
  ReloadBindings();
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
  REXLOG_INFO("[keyboard] keyboard and mouse {}: {} layout, speed-sensitive steering {}, mouse look (and the race's "
              "mouse camera) {}, mouse steering {}",
              rex::cvar::GetFlagByName("mnk_mode") == "true" ? "on" : "off",
              REXCVAR_GET(fm4_keyboard_layout) == 1 ? "no-numpad" : "numpad", REXCVAR_GET(fm4_speed_steering),
              REXCVAR_GET(fm4_mouse_look) ? "on" : "off", REXCVAR_GET(fm4_mouse_steering) ? "on" : "off");
}

}  // namespace fm4::keyboard_input
