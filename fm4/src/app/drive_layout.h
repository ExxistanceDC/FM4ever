// The keyboard's race keys under the CONTROLLER page's layout. A key is a pad control, and FM4
// maps pad controls to driving actions through the profile's controller layout (13 layouts, and
// the page's swaps). So each RACE action's keys press whichever control the layout in force gives
// that action - the layout's inverse - and the RACE rows mean their action under any layout: GAS
// is the gas whether the layout has it on the right trigger, the A button or the right stick.
//
// The game's side (default.xex 0.0.4.8, FM4ever's own analysis): the input map's context 0 is driving. sub_824347D0
// (per guest user; this+0x1C the user) reads the profile's <Controller|Wheel|Bristol>Options/Layout and five swaps
// (DPad, InvertGearUpDown, InvertHandbrakeClutch, InvertCameraLookBack, RewindOnBack) and has sub_824098E0 bind the
// layout's row of the database (ControllerLayouts / WheelLayouts / BristolLayouts) through sub_828D3B88(map, context,
// action, control, ...), then copies the map to the user's. game\controller_layout.cpp keeps those binds as the game
// makes them; this file turns them into where each key goes. Pure logic, no SDK or game state; keyboard_pad_test.cpp
// checks it against all 13 layouts and every swap.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "app/key_bindings.h"
#include "app/keyboard_pad.h"

namespace fm4::keyboard_pad {

// FM4's driving actions: the action ids of the input map's context 0 (the cell names of the layout tables, looked up
// in the name / id table at 0x8200EDC8 by sub_826857F8; steering is bound by sub_823E6388).
namespace drive {
constexpr uint8_t kGas = 0, kBrake = 1, kSteer = 2, kHandbrake = 3, kShiftUp = 4, kShiftDown = 5, kClutch = 6,
                  kShifter = 7 /* a wheel's H-pattern gate, sThumbRX */, kWithShiftDown = 8 /* bound with ShiftDown */,
                  kLookForward = 9, kLookBack = 10, kLookLeft = 11, kLookRight = 12, kLookStraightBack = 13,
                  kTelemetry = 14, kHeatDamage = 16, kCamera = 17 /* SwitchCamera */, kRewind = 19;
constexpr uint8_t kNone = 0xFF;  // a RACE action outside context 0 (PAUSE: Start, the menus' context 8)
}  // namespace drive

// FM4's pad controls: the control ids of the input map (the name / id table at 0x82D5CD68; the axes from
// sub_828CF3A0, the D-pad's axes from sub_822B3FF0).
namespace control {
constexpr uint8_t kDpadUp = 0, kDpadDown = 1, kDpadLeft = 2, kDpadRight = 3, kStart = 4, kBack = 5, kLeftThumb = 6,
                  kRightThumb = 7, kLb = 8, kRb = 9, kLt = 10, kRt = 11, kA = 12, kB = 13, kX = 14, kY = 15,
                  kLeftX = 17, kLeftY = 18, kLeftUp = 19, kLeftDown = 20, kLeftLeft = 21, kLeftRight = 22,
                  kRightX = 24, kRightY = 25, kRightUp = 26, kRightDown = 27, kRightLeft = 28, kRightRight = 29,
                  kDpadX = 31, kDpadY = 32;
}  // namespace control

// One driving bind as the game makes it: context 0, `action` on `control`.
struct DriveBind {
  uint8_t action;
  uint8_t control;
};

// One control of the keyboard's pad: a button, a trigger, or one half of a stick.
enum class Slot : uint8_t {
  kNone,
  kDpadUp, kDpadDown, kDpadLeft, kDpadRight, kStart, kBack, kLeftThumb, kRightThumb, kLeftShoulder, kRightShoulder,
  kA, kB, kX, kY,
  kLeftTrigger, kRightTrigger,
  kLeftUp, kLeftDown, kLeftLeft, kLeftRight, kRightUp, kRightDown, kRightLeft, kRightRight,
  kCount
};
constexpr size_t kSlotCount = size_t(Slot::kCount);

// The slot an action's effect drives (kNone for none, or for more than one control).
Slot SlotOf(const Effect& effect);
// The slot a game control is, for an action pushing it in `direction` (-1 / +1; a whole axis is the half that way).
Slot SlotOfControl(uint8_t control, int direction);
// The pad's words for it, for the log: "A", "RB", "RT", "RIGHT STICK UP", ...
const char* SlotName(Slot slot);
// The game's driving action of a RACE action (by its index in Actions(Group::kRace)), drive::kNone for PAUSE.
uint8_t DriveActionOf(size_t race_action);

// Where the keyboard's race controls go: by the slot each drives in the default layout, the slot to drive instead.
struct RaceRemap {
  std::array<Slot, kSlotCount> to{};
  bool identity = true;  // every slot to itself (the default layout): the mapper leaves the pad alone
  RaceRemap();
};

// What became of a RACE action under a layout.
enum class Fate : uint8_t {
  kSame,   // its default control (the default layout's)
  kMoved,  // another control: the one the layout gives its action
  kKept,   // the layout gives its action no control; its default control, which the layout leaves free, as before
  kNone,   // the layout gives its action no control and its default control another action: its keys do nothing
};

struct RaceLayout {
  RaceRemap remap;
  std::vector<Slot> target;  // per RACE action: the slot its keys drive (kNone: nothing)
  std::vector<Fate> fate;    // per RACE action
};

// From the game's driving binds: each RACE action drives the control the layout binds its action to (its default
// control when that is one of them, else the first); an action the layout leaves without a control keeps its default
// control if no driving action has that control, else drives nothing. PAUSE is Start in every layout.
RaceLayout BuildRaceLayout(std::span<const DriveBind> binds);
// The changes from the default layout, for the log: "HANDBRAKE: B, SHIFT DOWN: A; LOOK FORWARD: no control in this
// layout, its keys do nothing in a race" ("as the default layout" when there are none).
std::string DescribeRaceLayout(const RaceLayout& layout);

// The keyboard's race pad (the default layout's controls) with every control moved as `remap` says: a button lands
// on its new control as pressed or not; a trigger or a stick half carries its value (a button's 1), onto a button
// as pressed when its key is held (`gas_held` / `brake_held` for the triggers, which ramp after the key). Two values
// on one stick axis add up; on one trigger the larger counts.
Pad RemapRacePad(const RaceRemap& remap, const Pad& pad, bool gas_held, bool brake_held);

}  // namespace fm4::keyboard_pad
