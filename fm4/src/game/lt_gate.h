// LT opening a host dialog over a game screen (the LAPS dialog, the paint room ROOM list): LT opens it
// only on a press made after LT was let go since the dialog closed. When a dialog closes, the game's pad comes
// back with what is held hidden until released - but the triggers are not hidden (host_input's unblock masks
// buttons only), so an LT still held reads to the game as a new press and would open the dialog again at once
// (the player on the Deck, the screen blinks when LT is held through A). Header-only for the unit
// test (quick_race_laps_test.cpp).
#pragma once

#include <cstdint>

namespace fm4 {

// Host LT counts as held above this (XINPUT_GAMEPAD_TRIGGER_THRESHOLD).
inline constexpr uint8_t kLtGateHeld = 30;

struct LtGate {
  bool armed = true;
  // The dialog has closed: LT must be seen up before it opens it again.
  void Closed() { armed = false; }
  // Each frame the screen has the controller: `held` LT down on the host's pads (the keyboard's LT key
  // included), `pressed` the game's LT press this frame. True: open the dialog.
  bool Update(bool held, bool pressed) {
    if (!armed) {
      if (!held) armed = true;
      return false;
    }
    return pressed;
  }
};

}  // namespace fm4
