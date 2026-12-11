// The in-game guide's pad chord: BACK + START together open it. The
// first of the two is held back from the game for kHoldMs, so a chord does not also change the race camera (BACK) or
// pause (START); when the second does not come in time the first is passed on late: still held, from then on as it
// is; let go already, as a press kTapMs long. Pure logic over the buttons the game would read and a clock in
// milliseconds (app\guide.cpp feeds it from the SDK's guest button filter; guide_chord_test.cpp checks it).
#pragma once

#include <cstdint>

namespace fm4::guide_chord {

inline constexpr uint16_t kBack = 0x0020, kStart = 0x0010;  // XInput's BACK and START
inline constexpr uint16_t kPair = kBack | kStart;
// How long the first button waits for the second. 250 ms (the player's BACK + START on the mode select came
// further apart than that, so BACK reached the game first and opened its OPTIONS shortcut). A lone tap is not
// held this long: let go, it reaches the game at once (kTapMs), so a tap waits only as long as it is held.
inline constexpr int64_t kHoldMs = 250;
inline constexpr int64_t kTapMs = 60;    // a press let go while held back reaches the game this long

class Filter {
 public:
  // The buttons the game reads now, from the buttons it would read. `fired` is set when the chord is completed (the
  // two buttons then stay hidden from the game until each is let go).
  uint16_t Apply(uint16_t buttons, int64_t now_ms, bool* fired);
  // Forgets any held-back press (the guide opened by another way, the game's pad given back).
  void Reset();

 private:
  uint16_t previous_ = 0;  // BACK / START as last given
  uint16_t pending_ = 0;   // the button held back, waiting for the other
  int64_t since_ = 0;
  uint16_t late_ = 0;      // a held-back press let go: shown to the game until late_until_
  int64_t late_until_ = 0;
  uint16_t swallow_ = 0;   // the chord's buttons, hidden until let go
};

}  // namespace fm4::guide_chord
