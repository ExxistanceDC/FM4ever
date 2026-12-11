#include "app/scripted_input.h"
#include "app/dev_tools.h"

#include "app/host_input.h"
#include "app/keyboard_input.h"
#if FM4EVER_DEV_TOOLS
#include "app/pad_check.h"
#endif
#include "game/benchmark.h"
#include "game/loop_rate.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include <rex/cvar.h>
#include <rex/input/input_driver.h>
#include <rex/input/input_system.h>
#include <rex/logging.h>

FM4_DEV_CVAR_STRING(fm4_input_script, "", "FM4",
                    "Scripted controller presses for test runs: 'seconds:BUTTON[+BUTTON][~hold "
                    "seconds] ...' (buttons: A B X Y START BACK LB RB LS RS "
                    "DPAD_UP/DOWN/LEFT/RIGHT, the triggers LT RT fully pressed, and the sticks "
                    "fully pushed: LS_UP/DOWN/LEFT/RIGHT, RS_UP/DOWN/LEFT/RIGHT)");
FM4_DEV_CVAR_INT32(fm4_input_hold_ms, 150, "FM4",
                   "How long each scripted press is held when it has no ~seconds");
REXCVAR_DEFINE_BOOL(fm4_pad_rawinput, true, "FM4",
                    "Xbox controllers through Windows' RawInput / Windows.Gaming.Input "
                    "(SDL's SDL_JOYSTICK_RAWINPUT), which reaches an Xbox One / Series "
                    "controller's trigger motors on a cable or the Xbox Wireless Adapter; "
                    "false = through XInput, as before, should a controller misbehave");
#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_STRING(fm4_debug_input_script_pad2, "", "FM4",
                      "Development: presses as fm4_input_script has them, on a pad of their "
                      "own that connects as a controller after an idle one - never the "
                      "first controller by connection order");
#endif

using rex::X_RESULT;  // the X_ERROR_* / X_STATUS_* macros cast to the unqualified names
using rex::X_STATUS;

namespace fm4 {
namespace {

using namespace rex::input;
using Clock = std::chrono::steady_clock;

struct Press {
  double at_seconds;
  double hold_seconds;  // < 0: fm4_input_hold_ms
  uint16_t buttons;
  uint8_t left_trigger, right_trigger;
  std::string text;
  int16_t sticks[4] = {};  // LX, LY, RX, RY
};

// "LS_UP" -> stick axis 1 (LY) at +32767; -1 when the name is not a stick direction.
int StickFromName(std::string_view name, int16_t* value) {
  struct Entry {
    std::string_view name;
    int axis;  // LX, LY, RX, RY
    int16_t value;
  };
  static constexpr Entry kSticks[] = {
      {"LS_LEFT", 0, -32768}, {"LS_RIGHT", 0, 32767}, {"LS_DOWN", 1, -32768}, {"LS_UP", 1, 32767},
      {"RS_LEFT", 2, -32768}, {"RS_RIGHT", 2, 32767}, {"RS_DOWN", 3, -32768}, {"RS_UP", 3, 32767},
  };
  for (const Entry& e : kSticks) {
    if (e.name == name) {
      *value = e.value;
      return e.axis;
    }
  }
  return -1;
}

uint16_t ButtonFromName(std::string_view name) {
  struct Entry {
    std::string_view name;
    uint16_t mask;
  };
  static constexpr Entry kButtons[] = {
      {"A", X_INPUT_GAMEPAD_A},
      {"B", X_INPUT_GAMEPAD_B},
      {"X", X_INPUT_GAMEPAD_X},
      {"Y", X_INPUT_GAMEPAD_Y},
      {"START", X_INPUT_GAMEPAD_START},
      {"BACK", X_INPUT_GAMEPAD_BACK},
      {"LB", X_INPUT_GAMEPAD_LEFT_SHOULDER},
      {"RB", X_INPUT_GAMEPAD_RIGHT_SHOULDER},
      {"LS", X_INPUT_GAMEPAD_LEFT_THUMB},
      {"RS", X_INPUT_GAMEPAD_RIGHT_THUMB},
      {"DPAD_UP", X_INPUT_GAMEPAD_DPAD_UP},
      {"DPAD_DOWN", X_INPUT_GAMEPAD_DPAD_DOWN},
      {"DPAD_LEFT", X_INPUT_GAMEPAD_DPAD_LEFT},
      {"DPAD_RIGHT", X_INPUT_GAMEPAD_DPAD_RIGHT},
  };
  for (const auto& e : kButtons) {
    if (e.name == name) return e.mask;
  }
  return 0;
}

std::vector<Press> ParseScript(const std::string& script) {
  std::vector<Press> presses;
  size_t pos = 0;
  while (pos < script.size()) {
    size_t end = script.find_first_of(" ,;", pos);
    if (end == std::string::npos) end = script.size();
    std::string token = script.substr(pos, end - pos);
    pos = end + 1;
    if (token.empty()) continue;
    size_t colon = token.find(':');
    if (colon == std::string::npos) {
      REXLOG_WARN("[fm4] input script: ignoring '{}' (expected seconds:BUTTON)", token);
      continue;
    }
    Press p{std::strtod(token.c_str(), nullptr), -1.0, 0, 0, 0, token};
    std::string_view names(token);
    names.remove_prefix(colon + 1);
    if (size_t tilde = names.find('~'); tilde != std::string_view::npos) {
      p.hold_seconds = std::strtod(token.c_str() + colon + 1 + tilde + 1, nullptr);
      names = names.substr(0, tilde);
    }
    while (!names.empty()) {
      size_t plus = names.find('+');
      std::string_view name = names.substr(0, plus);
      int16_t stick_value = 0;
      if (name == "LT") {
        p.left_trigger = 255;
      } else if (name == "RT") {
        p.right_trigger = 255;
      } else if (const int stick = StickFromName(name, &stick_value); stick >= 0) {
        p.sticks[stick] = stick_value;
      } else if (uint16_t mask = ButtonFromName(name)) {
        p.buttons |= mask;
      } else {
        REXLOG_WARN("[fm4] input script: unknown button '{}' in '{}'", name, token);
      }
      if (plus == std::string_view::npos) break;
      names.remove_prefix(plus + 1);
    }
    if (p.buttons || p.left_trigger || p.right_trigger || p.sticks[0] || p.sticks[1] || p.sticks[2] ||
        p.sticks[3]) {
      presses.push_back(std::move(p));
    }
  }
  std::sort(presses.begin(), presses.end(),
            [](const Press& a, const Press& b) { return a.at_seconds < b.at_seconds; });
  return presses;
}

// One synthetic pad that replays the script. Ignores window focus on purpose: test runs usually
// happen with the window in the background. As a second pad (fm4_debug_input_script_pad2), two
// devices that count as physical pads: an idle one, then the scripted one.
class ScriptedInputDriver final : public InputDriver {
 public:
  ScriptedInputDriver(std::vector<Press> presses, bool second_pad = false)
      : InputDriver(nullptr, 0),
        presses_(std::move(presses)),
        second_pad_(second_pad),
        device_(second_pad ? kPadDevice : kDevice) {}

  X_STATUS Setup() override {
    start_ = Clock::now();
    REXLOG_INFO("[fm4] scripted input{}: {} presses scheduled", second_pad_ ? " (second pad)" : "",
                presses_.size());
    return X_STATUS_SUCCESS;
  }

  void EnumerateDevices(std::vector<DeviceInfo>& out) override {
    DeviceInfo info;
    if (second_pad_) {
      info.id = kIdleDevice;
      info.name = "FM4 idle pad";
      info.guid = "fm4-idle-pad";
      out.push_back(info);
      info.id = kPadDevice;
      info.name = "FM4 scripted pad";
      info.guid = "fm4-scripted-pad";
      out.push_back(info);
      return;
    }
    info.id = kDevice;
    info.name = "FM4 scripted input";
    info.guid = "fm4-scripted";
    info.synthetic = true;
    out.push_back(info);
  }

  X_RESULT GetDeviceState(DeviceId id, X_INPUT_STATE* out_state) override {
    if (second_pad_ && id == kIdleDevice) {
      *out_state = {};
      return X_ERROR_SUCCESS;
    }
    if (id != device_) return X_ERROR_DEVICE_NOT_CONNECTED;
    const double now = std::chrono::duration<double>(Clock::now() - start_).count();
    const double default_hold = REXCVAR_GET(fm4_input_hold_ms) / 1000.0;
    uint16_t buttons = 0;
    uint8_t left_trigger = 0, right_trigger = 0;
    int16_t sticks[4] = {};
    for (size_t i = 0; i < presses_.size(); ++i) {
      const Press& p = presses_[i];
      const double hold = p.hold_seconds >= 0 ? p.hold_seconds : default_hold;
      if (now >= p.at_seconds && now < p.at_seconds + hold) {
        buttons |= p.buttons;
        left_trigger = std::max(left_trigger, p.left_trigger);
        right_trigger = std::max(right_trigger, p.right_trigger);
        for (int s = 0; s < 4; ++s) {
          if (p.sticks[s]) sticks[s] = p.sticks[s];
        }
        if (i >= logged_) {
          logged_ = i + 1;
          REXLOG_INFO("[fm4] scripted input{}: {} at {:.1f}s", second_pad_ ? " (second pad)" : "",
                      p.text, now);
          fm4::game::OnScriptedPress(p.at_seconds);  // The screenshot bursts
        }
      }
    }
    *out_state = {};
    out_state->packet_number = ++packet_;
    out_state->gamepad.buttons = buttons;
    out_state->gamepad.left_trigger = left_trigger;
    out_state->gamepad.right_trigger = right_trigger;
    out_state->gamepad.thumb_lx = sticks[0];
    out_state->gamepad.thumb_ly = sticks[1];
    out_state->gamepad.thumb_rx = sticks[2];
    out_state->gamepad.thumb_ry = sticks[3];
    return X_ERROR_SUCCESS;
  }

  X_RESULT GetDeviceCapabilities(DeviceId id, uint32_t, X_INPUT_CAPABILITIES* out_caps) override {
    if (!Owns(id)) return X_ERROR_DEVICE_NOT_CONNECTED;
    *out_caps = {};
    out_caps->type = 0x01;     // XINPUT_DEVTYPE_GAMEPAD
    out_caps->sub_type = 0x01;  // XINPUT_DEVSUBTYPE_GAMEPAD
    return X_ERROR_SUCCESS;
  }

  X_RESULT SetDeviceVibration(DeviceId id, X_INPUT_VIBRATION*) override {
    return Owns(id) ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
  }

  X_RESULT GetDeviceKeystroke(DeviceId id, uint32_t, X_INPUT_KEYSTROKE*) override {
    return Owns(id) ? X_ERROR_EMPTY : X_ERROR_DEVICE_NOT_CONNECTED;
  }

 private:
  bool Owns(DeviceId id) const { return id == device_ || (second_pad_ && id == kIdleDevice); }

  static constexpr DeviceId kDevice = DeviceId{0xF4F4F4F4};
  static constexpr DeviceId kIdleDevice = DeviceId{0xF4F4F4A0};
  static constexpr DeviceId kPadDevice = DeviceId{0xF4F4F4A2};
  std::vector<Press> presses_;
  bool second_pad_ = false;
  DeviceId device_;
  Clock::time_point start_;
  size_t logged_ = 0;
  uint32_t packet_ = 0;
};

// The benchmark's pad (game\benchmark.cpp): connected only while a run drives, holding
// what the run asks for (the throttle, then the presses that leave the race).
class BenchmarkPadDriver final : public InputDriver {
 public:
  BenchmarkPadDriver() : InputDriver(nullptr, 0) {}

  X_STATUS Setup() override { return X_STATUS_SUCCESS; }

  void EnumerateDevices(std::vector<DeviceInfo>& out) override {
    uint16_t buttons;
    uint8_t trigger;
    if (!fm4::benchmark::PadState(&buttons, &trigger)) return;
    DeviceInfo info;
    info.id = kDevice;
    info.name = "FM4 benchmark";
    info.guid = "fm4-benchmark";
    info.synthetic = true;
    out.push_back(info);
  }

  X_RESULT GetDeviceState(DeviceId id, X_INPUT_STATE* out_state) override {
    uint16_t buttons = 0;
    uint8_t trigger = 0;
    if (id != kDevice || !fm4::benchmark::PadState(&buttons, &trigger)) {
      return X_ERROR_DEVICE_NOT_CONNECTED;
    }
    *out_state = {};
    out_state->packet_number = ++packet_;
    out_state->gamepad.buttons = buttons;
    out_state->gamepad.right_trigger = trigger;
    return X_ERROR_SUCCESS;
  }

  X_RESULT GetDeviceCapabilities(DeviceId id, uint32_t, X_INPUT_CAPABILITIES* out_caps) override {
    if (id != kDevice) return X_ERROR_DEVICE_NOT_CONNECTED;
    *out_caps = {};
    out_caps->type = 0x01;      // XINPUT_DEVTYPE_GAMEPAD
    out_caps->sub_type = 0x01;  // XINPUT_DEVSUBTYPE_GAMEPAD
    return X_ERROR_SUCCESS;
  }

  X_RESULT SetDeviceVibration(DeviceId id, X_INPUT_VIBRATION*) override {
    return id == kDevice ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
  }

  X_RESULT GetDeviceKeystroke(DeviceId, uint32_t, X_INPUT_KEYSTROKE*) override {
    return X_ERROR_EMPTY;
  }

 private:
  static constexpr DeviceId kDevice = DeviceId{0xF4F4B083};
  uint32_t packet_ = 0;
};

}  // namespace

std::unique_ptr<rex::system::IInputSystem> CreateInputSystem(bool tool_mode) {
  // SDL's RawInput route, set before SDL's gamepads start: Xbox One / Series pads
  // on a cable or the Xbox Wireless Adapter come in through Windows.Gaming.Input,
  // which reaches their trigger motors (the XInput route does not; the player's
  // Elite Series 2 on the adapter). Other pads: a 360-type pad comes in through
  // RawInput too, a DualSense stays on SDL's HIDAPI driver.
  if (!tool_mode) {
    if (REXCVAR_GET(fm4_pad_rawinput)) {
      rex::input::SetSdlInputHint("SDL_JOYSTICK_RAWINPUT", "1");
    } else {
      REXLOG_INFO("[fm4] input: SDL's RawInput route off (fm4_pad_rawinput = false)");
    }
  }
  // The pads' Home / Xbox button reaches FM4ever wherever the PC hands it on (Windows' Game Bar button off, not under
  // Steam): it opens the in-game guide and never reaches the game (app\guide.cpp keeps it). A config can
  // still turn it off.
  if (!tool_mode && rex::cvar::GetFlagSource("guide_button") == rex::cvar::Source::kDefault) {
    rex::cvar::SetFlagByName("guide_button", "true");
  }
  auto system = rex::input::CreateDefaultInputSystem(tool_mode);
  const std::string script = REXCVAR_GET(fm4_input_script);
  auto presses = ParseScript(script);
  REXLOG_INFO("[fm4] input system: script '{}' -> {} presses", script, presses.size());
  if (!tool_mode && system && !presses.empty()) {
    // InputSystem::Setup does not set drivers up; CreateDefaultInputSystem calls Setup on each
    // driver before AddDriver, so do the same. The synthetic device feeds guest user 0.
    auto driver = std::make_unique<ScriptedInputDriver>(std::move(presses));
    if (driver->Setup() == X_STATUS_SUCCESS) system->AddDriver(std::move(driver));
  }
#if FM4EVER_DEV_TOOLS
  auto pad2 = ParseScript(REXCVAR_GET(fm4_debug_input_script_pad2));
  if (!tool_mode && system && !pad2.empty()) {
    auto driver = std::make_unique<ScriptedInputDriver>(std::move(pad2), true);
    if (driver->Setup() == X_STATUS_SUCCESS) system->AddDriver(std::move(driver));
  }
#endif
  if (!tool_mode && system) system->AddDriver(std::make_unique<BenchmarkPadDriver>());
  if (!tool_mode) host_input::SetInputSystem(system.get());
  if (!tool_mode) keyboard_input::Install();  // The keyboard and mouse as a controller
#if FM4EVER_DEV_TOOLS
  if (!tool_mode) pad_check::Start(system.get());  // The pad log and the F8 test
#endif
  return system;
}

}  // namespace fm4
