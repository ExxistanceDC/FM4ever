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

#include "app/input_gate.h"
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
std::atomic<bool> g_one_device{false};          // GuestReadsOnly in force
input_gate::Gate g_gate;                        // under g_mutex: the game-side features' view (input_gate.h)
std::atomic<bool> g_page_owns{false};           // g_gate.blocked(), readable without g_mutex (PageOwnsController)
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
  PadState raw;
  ReadPadsForUI(&raw);

  std::lock_guard lock(g_mutex);
  bool& was_down = g_was_down[mask];
  // While a page owns the controller nothing is a press here; what is held then is not one after it either.
  if (g_gate.blocked()) {
    was_down = (raw.buttons & mask) != 0;
    return false;
  }
  const bool down = (g_gate.Filter(raw).buttons & mask) != 0;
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
  PadState raw;
  const bool any = ReadPadsForUI(&raw);
  std::lock_guard lock(g_mutex);
  *state = g_gate.Filter(raw);
  return any;
}

bool GuestBlocked() {
  std::lock_guard lock(g_mutex);
  return g_gate.blocked();
}

bool PageOwnsController() { return g_page_owns.load(std::memory_order_relaxed); }

bool ReadPadsForUI(PadState* state) {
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
  {
    std::lock_guard lock(g_mutex);
    g_gate.Block();
    g_page_owns = g_gate.blocked();
  }
  if (auto* input = g_input_system.load()) input->AddUIInputBlocker();
}

void UnblockGuest() {
  PadState held;
  ReadPadsForUI(&held);
  {
    std::lock_guard lock(g_mutex);
    g_gate.Unblock(held);
    g_page_owns = g_gate.blocked();
  }
  if (auto* input = g_input_system.load()) input->RemoveUIInputBlocker();
}

void HideFromGame() {
  {
    std::lock_guard lock(g_mutex);
    g_gate.HideGame();
  }
  if (auto* input = g_input_system.load()) input->AddUIInputBlocker();
}

void ShowToGame() {
  PadState held;
  ReadPadsForUI(&held);
  {
    std::lock_guard lock(g_mutex);
    g_gate.ShowGame(held);
  }
  if (auto* input = g_input_system.load()) input->RemoveUIInputBlocker();
}

void GuestReadsOnly(const std::string& guid) {
  auto* input = g_input_system.load();
  if (!input) return;
  g_one_device = true;
  input->SetGuestDeviceFilter(
      [guid](const rex::input::DeviceInfo& device) { return device.guid == guid; });
}

void GuestReadsAll() {
  g_one_device = false;
  if (auto* input = g_input_system.load()) input->SetGuestDeviceFilter({});
}

bool GuestReadsOneDevice() { return g_one_device.load(); }

void SetGuestButtonFilter(std::function<uint16_t(uint32_t user, uint16_t buttons)> filter) {
  if (auto* input = g_input_system.load()) input->SetGuestButtonFilter(std::move(filter));
}

}  // namespace fm4::host_input
