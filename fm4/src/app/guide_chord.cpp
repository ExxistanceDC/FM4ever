// The guide's BACK + START chord; see guide_chord.h.
#include "app/guide_chord.h"

namespace fm4::guide_chord {

uint16_t Filter::Apply(uint16_t buttons, int64_t now_ms, bool* fired) {
  *fired = false;
  const uint16_t pair = buttons & kPair;
  const uint16_t pressed = pair & uint16_t(~previous_);
  previous_ = pair;
  uint16_t out = buttons;

  // The chord's buttons stay hidden until each is let go.
  swallow_ &= pair;
  if (swallow_) {
    pending_ = 0;
    out &= uint16_t(~swallow_);
  } else if (pending_) {
    const uint16_t other = kPair & uint16_t(~pending_);
    if ((pair & other) && now_ms - since_ <= kHoldMs) {
      // The second came in time: the chord.
      *fired = true;
      swallow_ = pair;
      pending_ = 0;
      out &= uint16_t(~kPair);
    } else if (!(pair & pending_)) {
      // Let go before the other came: the press reaches the game late, as a short one.
      late_ = pending_;
      late_until_ = now_ms + kTapMs;
      pending_ = 0;
    } else if (now_ms - since_ >= kHoldMs || (pair & other)) {
      // Held on its own (or the other came too late): from now on the game reads it as it is.
      pending_ = 0;
    } else {
      out &= uint16_t(~pending_);
    }
  } else if (pressed == kPair) {
    // Both in the same read.
    *fired = true;
    swallow_ = kPair;
    out &= uint16_t(~kPair);
  } else if (pressed && !(pair & uint16_t(~pressed))) {
    // One of the two, the other not held: held back.
    pending_ = pressed;
    since_ = now_ms;
    out &= uint16_t(~pending_);
  }

  if (late_) {
    if (now_ms < late_until_) {
      out |= late_;
    } else {
      late_ = 0;
    }
  }
  return out;
}

void Filter::Reset() {
  pending_ = 0;
  late_ = 0;
  swallow_ = previous_;
}

}  // namespace fm4::guide_chord
