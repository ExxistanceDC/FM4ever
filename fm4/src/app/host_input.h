// Host-side controller queries for game hooks (independent of what the guest polls).
#pragma once

#include <cstdint>
#include <string>

namespace rex::input {
class InputSystem;
struct DeviceInfo;
struct PadEffects;
}

namespace fm4::host_input {

// Called once by the input-system factory.
void SetInputSystem(rex::input::InputSystem* input_system);

// True once per new press of any button in `mask` on any controller (edge-triggered; the
// previous state is tracked per mask). When it returns true the press is consumed: the guest
// does not see those buttons again until they are released, so the press that triggered a host
// feature does not also act in the game.
bool ConsumeButtonPress(uint16_t mask);

// Every controller's state merged, for host UI drawn while the guest's input is blocked: the
// buttons OR'd (X_INPUT_GAMEPAD_* masks), each trigger and stick axis from the controller pushing it
// furthest. False when no controller answers.
struct PadState {
  uint16_t buttons = 0;
  uint8_t left_trigger = 0, right_trigger = 0;
  int16_t left_x = 0, left_y = 0;
  int16_t right_x = 0, right_y = 0;
};
bool ReadPads(PadState* state);

// While a host page owns the controller (the benchmark results): the guest reads an idle
// pad; on unblocking, what is still held stays hidden from it until released. Calls nest.
void BlockGuest();
void UnblockGuest();

// While the recomp drives the game itself (the benchmark's walks and replay): the guest
// reads only the device with this guid (the benchmark's pad, app\scripted_input.cpp); the player's
// pads, keyboard and mouse stay connected but do nothing in the game, and ReadPads still reads
// them. GuestReadsAll gives the game every device back (what is held then stays hidden from it
// until released).
void GuestReadsOnly(const std::string& guid);
void GuestReadsAll();

// The controller in use: the device that last produced real input for the guest user who
// last pressed a button (before any press, that user's first device). False when there is none.
bool ActiveDevice(rex::input::DeviceInfo* device);

// A DualSense's trigger effects and light bar (SDK patch 94). False when the device has
// none or is gone.
bool SetPadEffects(const rex::input::DeviceInfo& device, const rex::input::PadEffects& effects);

// An Xbox One / Series pad's trigger motors (SDK patch 103): `left` / `right` 0-65535
// for `duration_ms` (zeros stop them). False when the device has none or is gone.
bool SetTriggerRumble(const rex::input::DeviceInfo& device, uint16_t left, uint16_t right,
                      uint32_t duration_ms);
// The device has trigger motors the game can reach: an Xbox One / Series pad whose route reports
// them (SDL's trigger-rumble capability; on the XInput route it does not).
bool HasTriggerRumble(const rex::input::DeviceInfo& device);
// The controller in use (ActiveDevice) has them: the CONTROLLER page's TRIGGER RUMBLE row shows.
bool ActivePadHasTriggerRumble();
// The controller in use is a DualSense the game reads itself (game\pad_effects.cpp's test, and a
// real vendor id): the CONTROLLER page's DUALSENSE rows show.
bool ActivePadIsDualSense();
// The game's window is the one in front (Windows; elsewhere always true).
bool GameWindowFocused();

// While the title screen waits for a press (SDK patch 96): the controller that presses a
// button becomes the game's controller 1, the one the signed-in profile plays with, whatever order
// the pads connected in; the other pads read idle to the game until the title is left.
void FirstPadFollowsPress(bool follow);

}  // namespace fm4::host_input
