// What FM4ever's own game-side features read of the controllers (host_input::ReadPads, ConsumeButtonPress) while
// one of its pages owns the controller (the in-game guide, QUIT GAME?, ...; host_input::BlockGuest): nothing, as
// the game itself reads nothing then (the SDK's UI blocker). When the page closes, what is still held stays hidden
// until let go - buttons and the triggers - so the press that closed the page (its B) is not a fresh press in the
// game. Pure logic (the guide's Y also moved the showroom's free camera behind it); guide_chord_test.cpp
// checks it. A feature that only hides the controller from the game (HideGame, the Extreme Camera) is no page: it
// reads the controller through this gate itself, so it must not close it (the camera blocked its own
// sticks and its Y / B, and stood still until the game was closed).
#pragma once

#include <cstdint>

#include "app/host_input.h"

namespace fm4::input_gate {

class Gate {
 public:
  static constexpr uint8_t kTriggerHeld = 30;  // a trigger at or past this is held

  // A page took the controller (calls nest).
  void Block() { ++blocks_; }
  // A page let it go; `held` is what the controllers held then.
  void Unblock(const host_input::PadState& held) {
    if (blocks_ > 0 && --blocks_ == 0) Hold(held);
  }
  bool blocked() const { return blocks_ > 0; }

  // A game-side feature hides the controller from the game alone (the Extreme Camera flies on it):
  // nothing changes here while it does - the feature itself must go on reading it, and a page over it still blocks
  // it - and when the last one ends, what is still held (its Y or B) is hidden until let go, as after a page.
  void HideGame() { ++hides_; }
  void ShowGame(const host_input::PadState& held) {
    if (hides_ > 0 && --hides_ == 0) Hold(held);
  }
  bool game_hidden() const { return hides_ > 0; }

  // What the game-side features read from the controllers' state `raw`.
  host_input::PadState Filter(const host_input::PadState& raw) {
    if (blocks_ > 0) return {};
    host_input::PadState out = raw;
    buttons_ &= raw.buttons;  // each leaves the mask once let go
    out.buttons = uint16_t(raw.buttons & ~buttons_);
    if (left_ && raw.left_trigger < kTriggerHeld) left_ = false;
    if (right_ && raw.right_trigger < kTriggerHeld) right_ = false;
    if (left_) out.left_trigger = 0;
    if (right_) out.right_trigger = 0;
    return out;
  }

 private:
  void Hold(const host_input::PadState& held) {
    buttons_ |= held.buttons;
    left_ = left_ || held.left_trigger >= kTriggerHeld;
    right_ = right_ || held.right_trigger >= kTriggerHeld;
  }

  int blocks_ = 0, hides_ = 0;
  uint16_t buttons_ = 0;  // held when the last page closed, not yet let go
  bool left_ = false, right_ = false;
};

}  // namespace fm4::input_gate
