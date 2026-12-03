// The two unlock codes for the arcade cars, read on the title screen: a button
// sequence fed one frame of the merged controller state at a time (host_input::ReadPads, so any
// pad, and the keyboard through the SDK's keyboard pad). the design:
//   Up, Down, Left, Right, then LB + RB together  -> the Scud Race cars
//   Up, Down, Left, Right, then LT + RT together  -> the Daytona USA cars
// Directions from the D-pad or the left stick. Up to kGapSeconds between two steps; a wrong press
// starts the sequence again (a wrong Up counts as its first step). A, B and Start are not part of
// either code: on the title A starts the game and B quits.
// No SDK or game dependency: the unit test (arcade_code_test.cpp) drives it with made-up frames.
#pragma once

#include <cstdint>

namespace fm4::arcade_code {

enum class Code { kNone, kScud, kDaytona };

// One frame of input: X_INPUT_GAMEPAD_* buttons, triggers 0-255, the left stick -32768..32767
// (up positive).
struct Input {
  uint16_t buttons = 0;
  uint8_t left_trigger = 0, right_trigger = 0;
  int16_t left_x = 0, left_y = 0;
};

// The XInput button masks (as rex/input/input.h; repeated so the reader needs no SDK header).
enum : uint16_t {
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

// The most time between two steps of a code.
inline constexpr double kGapSeconds = 2.0;

class Reader {
 public:
  // The frame's input at `seconds` (any steady clock); the code this frame completes, if any.
  Code Feed(double seconds, const Input& input);
  // Forget the sequence and what is held (the next frame's held buttons are not new presses).
  void Reset();
  // Steps of the sequence done (0-4; 4 = waiting for the two buttons together).
  int step() const { return step_; }

 private:
  // The inputs the reader tells apart, as bits.
  enum : uint32_t {
    kUp = 1u << 0,
    kDown = 1u << 1,
    kLeft = 1u << 2,
    kRight = 1u << 3,
    kLB = 1u << 4,
    kRB = 1u << 5,
    kLT = 1u << 6,
    kRT = 1u << 7,
    kOther = 1u << 8,  // any other button
    kDirections = kUp | kDown | kLeft | kRight,
    kPairs = kLB | kRB | kLT | kRT,
  };
  uint32_t Held(const Input& input);
  void Restart(uint32_t pressed);

  bool primed_ = false;  // a frame was seen since Reset (held buttons then are not presses)
  uint32_t held_ = 0;    // last frame's inputs
  int stick_ = 0;        // the left stick's direction bit last frame (0 = centred)
  int step_ = 0;
  double last_step_ = 0.0;
};

}  // namespace fm4::arcade_code
