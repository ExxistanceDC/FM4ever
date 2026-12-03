#include "app/host_input.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>

#include <rex/cvar.h>
#include <rex/input/input_system.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "app/pad_style.h"

using rex::X_RESULT;  // X_ERROR_* macros cast to the unqualified name

#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_BOOL(fm4_debug_title_any_pad, true, "FM4",
                    "Development: the controller that presses a button on the title screen "
                    "becomes controller 1; false keeps the connection order, as before the fix "
                    "(a press on a second controller then asks for a second profile)");
#endif

namespace fm4::host_input {
namespace {
std::atomic<rex::input::InputSystem*> g_input_system{nullptr};
std::mutex g_mutex;
std::unordered_map<uint16_t, bool> g_was_down;  // per queried mask
}  // namespace

void SetInputSystem(rex::input::InputSystem* input_system) {
  g_input_system = input_system;
  pad_style::Install(input_system);
}

bool ActiveDevice(rex::input::DeviceInfo* device) {
  auto* input = g_input_system.load();
  return input && input->ActiveDevice(input->GetLastUsedUser(), device);
}

bool SetPadEffects(const rex::input::DeviceInfo& device, const rex::input::PadEffects& effects) {
  auto* input = g_input_system.load();
  return input && input->SetPadEffects(device.id, effects) == X_ERROR_SUCCESS;
}

bool SetTriggerRumble(const rex::input::DeviceInfo& device, uint16_t left, uint16_t right,
                      uint32_t duration_ms) {
  auto* input = g_input_system.load();
  return input && input->SetTriggerRumble(device.id, left, right, duration_ms) == X_ERROR_SUCCESS;
}

bool HasTriggerRumble(const rex::input::DeviceInfo& device) {
  // SDL's Windows.Gaming.Input backend reports the capability for every pad (a FIXME in
  // SDL_windows_gaming_input.c), so the pad's type must say Xbox One / Series too.
  return !device.synthetic && device.trigger_rumble &&
         device.pad_type == rex::input::PadType::kXboxOne;
}

bool ActivePadHasTriggerRumble() {
  rex::input::DeviceInfo device;
  return ActiveDevice(&device) && HasTriggerRumble(device);
}

bool ActivePadIsDualSense() {
  rex::input::DeviceInfo device;
  return ActiveDevice(&device) && !device.synthetic && device.vendor != 0 &&
         device.pad_type == rex::input::PadType::kPS5;
}

bool GameWindowFocused() {
#ifdef _WIN32
  DWORD pid = 0;
  GetWindowThreadProcessId(GetForegroundWindow(), &pid);
  return pid == GetCurrentProcessId();
#else
  return true;
#endif
}

void FirstPadFollowsPress(bool follow) {
#if FM4EVER_DEV_TOOLS
  if (!REXCVAR_GET(fm4_debug_title_any_pad)) follow = false;
#endif
  if (auto* input = g_input_system.load()) input->SetFirstUserFollowsPress(follow);
}

bool ConsumeButtonPress(uint16_t mask) {
  auto* input = g_input_system.load();
  if (!input) return false;

  bool down = false;
  for (uint32_t user = 0; user < rex::input::kMaxGuestUsers; ++user) {
    rex::input::X_INPUT_STATE state = {};
    if (input->GetStateForUI(user, &state) == X_ERROR_SUCCESS &&
        (static_cast<uint16_t>(state.gamepad.buttons) & mask)) {
      down = true;
    }
  }

  std::lock_guard lock(g_mutex);
  bool& was_down = g_was_down[mask];
  const bool pressed = down && !was_down;
  was_down = down;
  if (pressed) {
    // Releasing a UI blocker masks every held button from the guest until it is let go.
    input->AddUIInputBlocker();
    input->RemoveUIInputBlocker();
  }
  return pressed;
}

bool ReadPads(PadState* state) {
  *state = {};
  auto* input = g_input_system.load();
  if (!input) return false;
  bool any = false;
  auto further = [](int16_t a, int16_t b) { return std::abs(int(b)) > std::abs(int(a)) ? b : a; };
  for (uint32_t user = 0; user < rex::input::kMaxGuestUsers; ++user) {
    rex::input::X_INPUT_STATE pad = {};
    if (input->GetStateForUI(user, &pad) != X_ERROR_SUCCESS) continue;
    any = true;
    state->buttons |= static_cast<uint16_t>(pad.gamepad.buttons);
    state->left_trigger = std::max(state->left_trigger, pad.gamepad.left_trigger);
    state->right_trigger = std::max(state->right_trigger, pad.gamepad.right_trigger);
    state->left_x = further(state->left_x, static_cast<int16_t>(pad.gamepad.thumb_lx));
    state->left_y = further(state->left_y, static_cast<int16_t>(pad.gamepad.thumb_ly));
    state->right_x = further(state->right_x, static_cast<int16_t>(pad.gamepad.thumb_rx));
    state->right_y = further(state->right_y, static_cast<int16_t>(pad.gamepad.thumb_ry));
  }
  return any;
}

void BlockGuest() {
  if (auto* input = g_input_system.load()) input->AddUIInputBlocker();
}

void UnblockGuest() {
  if (auto* input = g_input_system.load()) input->RemoveUIInputBlocker();
}

void GuestReadsOnly(const std::string& guid) {
  auto* input = g_input_system.load();
  if (!input) return;
  input->SetGuestDeviceFilter(
      [guid](const rex::input::DeviceInfo& device) { return device.guid == guid; });
}

void GuestReadsAll() {
  if (auto* input = g_input_system.load()) input->SetGuestDeviceFilter({});
}

}  // namespace fm4::host_input
