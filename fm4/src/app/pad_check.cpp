// The pad connection check. Development
// build only (fm4\CMakeLists.txt adds this file with FM4EVER_DEV_TOOLS).
#include "app/pad_check.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/input/input_system.h>
#include <rex/logging.h>
#include <rex/ui/keybinds.h>

using rex::X_RESULT;  // X_ERROR_* macros cast to the unqualified name

REXCVAR_DECLARE(bool, fm4_pad_rawinput);  // app\scripted_input.cpp

REXCVAR_DEFINE_BOOL(fm4_debug_fake_wheel, false, "FM4",
                    "Development: the pad reads as a force-feedback wheel, so the game runs "
                    "its wheel path without one; its force turns the left / right motor");

namespace fm4::pad_check {
namespace {

using rex::input::Connection;
using rex::input::DeviceId;
using rex::input::DeviceInfo;
using rex::input::PadType;

constexpr const char* kHint = "SDL_JOYSTICK_RAWINPUT";
constexpr auto kPollInterval = std::chrono::milliseconds(500);

std::atomic<rex::input::InputSystem*> g_input{nullptr};
std::mutex g_mutex;  // the threads below
std::condition_variable g_wake;
bool g_stop = false;
std::thread g_watcher;
std::thread g_test;
std::atomic<bool> g_test_running{false};

const char* ConnectionName(Connection c) {
  switch (c) {
    case Connection::kWired:
      return "wired";
    case Connection::kWireless:
      return "wireless";
    case Connection::kBluetooth:
      return "Bluetooth";
    default:
      return "unknown";
  }
}

const char* PadTypeName(PadType t) {
  switch (t) {
    case PadType::kStandard:
      return "standard";
    case PadType::kXbox360:
      return "Xbox 360";
    case PadType::kXboxOne:
      return "Xbox One/Series";
    case PadType::kPS3:
      return "PS3";
    case PadType::kPS4:
      return "PS4";
    case PadType::kPS5:
      return "PS5";
    case PadType::kSwitchPro:
      return "Switch Pro";
    case PadType::kSwitchJoyConLeft:
    case PadType::kSwitchJoyConRight:
    case PadType::kSwitchJoyConPair:
      return "Joy-Con";
    case PadType::kGameCube:
      return "GameCube";
    default:
      return "unknown";
  }
}

std::string EnvHint() {
  const char* value = std::getenv(kHint);
  return value ? value : "";
}

// The SDL pads (the SDL driver fills `backend`; the keyboard, the scripted and benchmark pads and
// the stand-in leave it empty).
bool IsSdlPad(const DeviceInfo& d) { return !d.backend.empty(); }

void LogPad(const char* what, const DeviceInfo& d) {
  REXLOG_INFO(
      "[padcheck] {}: \"{}\" {:04X}:{:04X}, SDL backend {}, connection {}, rumble {}, TRIGGER "
      "RUMBLE {}, type {}, controller {}, path \"{}\", GUID {}",
      what, d.name, d.vendor, d.product, d.backend, ConnectionName(d.connection),
      d.rumble ? "yes" : "no", d.trigger_rumble ? "YES" : "no", PadTypeName(d.pad_type),
      d.ordinal + 1, d.path, d.guid);
  if (d.pad_type == PadType::kXboxOne && d.backend == "XInput") {
    REXLOG_INFO(
        "[padcheck] \"{}\" came in through XInput, which has no trigger motors; RawInput "
        "(fm4_pad_rawinput = true, the default, or {}=1) reaches them through "
        "Windows.Gaming.Input",
        d.name, kHint);
  }
}

// Every pad that connects or goes, logged once (polled: the guest's own queries keep the device
// list current).
void Watch() {
  std::vector<DeviceInfo> known;
  std::unique_lock lock(g_mutex);
  while (!g_stop) {
    lock.unlock();
    std::vector<DeviceInfo> now;
    if (auto* input = g_input.load()) {
      for (DeviceInfo& d : input->Devices()) {
        if (IsSdlPad(d)) now.push_back(std::move(d));
      }
    }
    auto has = [](const std::vector<DeviceInfo>& list, DeviceId id) {
      return std::any_of(list.begin(), list.end(), [id](const DeviceInfo& d) { return d.id == id; });
    };
    for (const DeviceInfo& d : now) {
      if (!has(known, d.id)) LogPad("pad connected", d);
    }
    for (const DeviceInfo& d : known) {
      if (!has(now, d.id)) {
        REXLOG_INFO("[padcheck] pad gone: \"{}\" {:04X}:{:04X} ({})", d.name, d.vendor, d.product,
                    d.backend);
      }
    }
    known = std::move(now);
    lock.lock();
    g_wake.wait_for(lock, kPollInterval, [] { return g_stop; });
  }
}

bool Stopping() {
  std::lock_guard lock(g_mutex);
  return g_stop;
}

void Sleep(int ms) {
  std::unique_lock lock(g_mutex);
  g_wake.wait_for(lock, std::chrono::milliseconds(ms), [] { return g_stop; });
}

// The test: left trigger 0.5 s, pause, right trigger 0.5 s, pause, then the left trigger pulsing
// at 10 Hz (50 ms on, 50 ms off) for 1 s; full strength. On the pad in use, or on every SDL pad
// when the last input came from elsewhere (the keyboard).
void RunTest() {
  auto* input = g_input.load();
  if (!input) return;
  std::vector<DeviceInfo> targets;
  DeviceInfo active;
  if (input->ActiveDevice(input->GetLastUsedUser(), &active) && IsSdlPad(active)) {
    targets.push_back(active);
  } else {
    for (DeviceInfo& d : input->Devices()) {
      if (IsSdlPad(d)) targets.push_back(std::move(d));
    }
  }
  if (targets.empty()) {
    REXLOG_INFO("[padcheck] trigger test: no pad connected");
    return;
  }

  struct Step {
    uint16_t left, right;
    int ms;
    const char* what;
  };
  std::vector<Step> steps = {{0xFFFF, 0, 500, "left 0.5 s"},
                             {0, 0, 500, "pause"},
                             {0, 0xFFFF, 500, "right 0.5 s"},
                             {0, 0, 500, "pause"}};
  for (int i = 0; i < 10; ++i) {
    steps.push_back({0xFFFF, 0, 50, "left 10 Hz pulse"});
    steps.push_back({0, 0, 50, "left 10 Hz gap"});
  }
  steps.push_back({0, 0, 0, "stop"});

  struct Result {
    int taken = 0;
    bool refused = false;
    X_RESULT code = X_ERROR_SUCCESS;
    const char* at = "";
  };
  std::vector<Result> results(targets.size());
  for (const DeviceInfo& d : targets) {
    REXLOG_INFO(
        "[padcheck] trigger test on \"{}\" ({}, {}, TRIGGER RUMBLE {}): left 0.5 s, pause, right "
        "0.5 s, pause, left pulsing 10 Hz for 1 s",
        d.name, d.backend, ConnectionName(d.connection), d.trigger_rumble ? "YES" : "no");
  }
  for (const Step& step : steps) {
    if (Stopping()) break;
    for (size_t i = 0; i < targets.size(); ++i) {
      Result& r = results[i];
      if (r.refused) continue;
      // The motors stop by themselves after the step's time; the following step sets them anyway.
      const X_RESULT code = input->SetTriggerRumble(targets[i].id, step.left, step.right,
                                                    static_cast<uint32_t>(step.ms));
      if (code == X_ERROR_SUCCESS) {
        ++r.taken;
      } else {
        r.refused = true;
        r.code = code;
        r.at = step.what;
      }
    }
    if (step.ms) Sleep(step.ms);
  }
  for (size_t i = 0; i < targets.size(); ++i) {
    const Result& r = results[i];
    if (r.refused) {
      REXLOG_INFO(
          "[padcheck] trigger test on \"{}\": SDL did NOT take it (at \"{}\", result 0x{:08X}, "
          "after {} calls taken; the reason is in the \"SDL trigger rumble\" line above)",
          targets[i].name, r.at, static_cast<uint32_t>(r.code), r.taken);
    } else {
      REXLOG_INFO("[padcheck] trigger test on \"{}\": SDL took all {} calls", targets[i].name,
                  r.taken);
    }
  }
}

void StartTest() {
  bool expected = false;
  if (!g_test_running.compare_exchange_strong(expected, true)) return;  // one at a time
  std::lock_guard lock(g_mutex);
  if (g_stop) {
    g_test_running = false;
    return;
  }
  if (g_test.joinable()) g_test.join();  // the previous test, finished
  g_test = std::thread([] {
    RunTest();
    g_test_running = false;
  });
}

}  // namespace

void Start(rex::input::InputSystem* input_system) {
  if (!input_system) return;
  const std::string env = EnvHint();
  if (!env.empty()) {
    REXLOG_INFO("[padcheck] SDL RawInput joystick backend: {} (environment {}={})",
                env == "0" ? "off" : "ON", kHint, env);
  } else {
    REXLOG_INFO("[padcheck] SDL RawInput joystick backend: {} (fm4_pad_rawinput)",
                REXCVAR_GET(fm4_pad_rawinput) ? "ON" : "off");
  }
  if (REXCVAR_GET(fm4_debug_fake_wheel)) {
    input_system->SetFakeWheel(true);
    REXLOG_INFO("[padcheck] the pad reads as a force-feedback wheel (fm4_debug_fake_wheel)");
  }
  g_input = input_system;
  {
    std::lock_guard lock(g_mutex);
    g_stop = false;
    if (!g_watcher.joinable()) g_watcher = std::thread(Watch);
  }
  rex::ui::RegisterBind("bind_trigger_rumble_test", "F8",
                        "Development: a trigger-motor test on the controller in use "
                        "(log: [padcheck])",
                        [] { StartTest(); });
  REXLOG_INFO("[padcheck] trigger test key: F8 (bind_trigger_rumble_test)");
}

void Stop() {
  {
    std::lock_guard lock(g_mutex);
    g_stop = true;
  }
  g_wake.notify_all();
  if (g_watcher.joinable()) g_watcher.join();
  if (g_test.joinable()) g_test.join();
  // A test cut short leaves its last value only until that step's time runs out.
  g_input = nullptr;
}

}  // namespace fm4::pad_check
