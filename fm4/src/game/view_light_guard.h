// The render view's lighting row behind vertex constant c40
// (game\view_light_guard.cpp): the test that tells a broken row from a real one.
//
// What a real row holds (the c40 the draws of 18 captures read): L0 (x) = 3 sqrt(pi) = 5.31736 in every
// menu room, 2.65868 or 3.05748 in races; L1 (y, z, w) exact zeros in the menus, up to about +-1.5 in races. The
// broken row of the F10 13078 (after a paint-shop visit) held integer bookkeeping read as floats:
// 0x000001D0, 0x000001E0, 0x80024C1C, 0x8002C817 - all four nonzero denormals (exponent bits 0), effectively 0, so
// the chrome reflected nothing.
//
// Junk: L0 a nonzero denormal (no light value is that small: under 1.2e-38), or any component not finite or of
// magnitude 2^20 (about 1e6) or more (no light is that bright). A dark room is never junk: exact zeros and small
// normal values pass. Denormals in the L1 parts alone are left (a shadow pass's c40 in capture 1750 reads
// (0, 0, -1e-45, 4e-45): another constant there, but a row like it is not called junk). Bookkeeping that happens to
// read as an ordinary float (a pointer such as 0x40DB3160 = 6.85) cannot be told from light and passes too.
#pragma once

#include <cstdint>

namespace fm4::view_light {

// One component's float bits (host order): not finite, or |value| >= 2^20 (1,048,576).
constexpr bool OutOfRange(uint32_t bits) {
  const uint32_t exponent = (bits >> 23) & 0xFF;
  return exponent == 0xFF || exponent >= 127 + 20;
}

// One component's float bits: a nonzero denormal (zero itself, +0 or -0, is not).
constexpr bool Denormal(uint32_t bits) { return ((bits >> 23) & 0xFF) == 0 && (bits & 0x7FFFFF) != 0; }

// The row's four components (float bits, host order; [0] the L0 term).
constexpr bool JunkRow(const uint32_t bits[4]) {
  return Denormal(bits[0]) || OutOfRange(bits[0]) || OutOfRange(bits[1]) || OutOfRange(bits[2]) ||
         OutOfRange(bits[3]);
}

// A row sure enough to stand in for a junk one: L0 positive from 1/1024 up (every real row read: 2.66 to 5.32), no
// component out of range or denormal. Rows that are neither junk nor trusted (a dark room's 0, or the leftover memory a
// view holds for a few frames while a scene sets it up, e.g. (1.7e-34, 6.8e-36, 6.25, 26.4) in a boot to the
// opening race) are drawn as the game has them and never used as a stand-in.
constexpr bool TrustedRow(const uint32_t bits[4]) {
  for (int i = 0; i < 4; ++i) {
    if (OutOfRange(bits[i]) || Denormal(bits[i])) return false;
  }
  return !(bits[0] & 0x80000000u) && ((bits[0] >> 23) & 0xFF) >= 127 - 10;  // L0 >= 2^-10
}

// Render frames in a row a view's row must be junk before it is stood in for: the game's own set-up of a view reads
// leftover memory for a few frames (14 in a boot to the opening race), which stays as the game draws it;
// the paint-shop junk lasted for good (until mode select).
constexpr uint32_t kJunkFrames = 40;

}  // namespace fm4::view_light
