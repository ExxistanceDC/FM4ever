// Unit test of the lighting-row junk test (game\view_light_guard.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_view_light_guard_test
//   out\fm4\fm4_view_light_guard_test.exe            (exit code 0 = every case passed)
//   out\fm4\fm4_view_light_guard_test.exe <rows.txt> (each line "<label> <x> <y> <z> <w>", the float bits in hex:
//                                                     prints the verdict per line, as the offline proof's scan)
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include "game/view_light_guard.h"

using fm4::view_light::Denormal;
using fm4::view_light::JunkRow;
using fm4::view_light::OutOfRange;
using fm4::view_light::TrustedRow;

namespace {

int g_failed = 0;

uint32_t Bits(float f) {
  uint32_t b;
  std::memcpy(&b, &f, 4);
  return b;
}

void Expect(const char* what, uint32_t x, uint32_t y, uint32_t z, uint32_t w, bool want_junk) {
  const uint32_t row[4] = {x, y, z, w};
  if (JunkRow(row) == want_junk) return;
  ++g_failed;
  std::printf("FAIL %s: %08X %08X %08X %08X should be %s\n", what, x, y, z, w, want_junk ? "junk" : "kept");
}

int Scan(const char* path) {
  std::ifstream in(path);
  if (!in) {
    std::printf("cannot read %s\n", path);
    return 2;
  }
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream s(line);
    std::string label;
    uint32_t row[4];
    if (!(s >> label >> std::hex >> row[0] >> row[1] >> row[2] >> row[3])) continue;
    std::printf("%s %08X %08X %08X %08X %s\n", label.c_str(), row[0], row[1], row[2], row[3],
                JunkRow(row) ? "junk" : TrustedRow(row) ? "kept trusted" : "kept");
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1) return Scan(argv[1]);

  // the F10 13078 (after the paint shop): the four c40 rows as the draws got them.
  Expect("13078 body", 0x000001D0, 0x000001E0, 0x80024C1C, 0x8002C817, true);
  Expect("13078 wheel a", 0x000001D0, 0x800001DD, 0x80033220, 0x8001AC7F, true);
  Expect("13078 wheel b", 0x000001D0, 0x0000059D, 0x00033220, 0x0001AC77, true);
  Expect("13078 wheel c", 0x000001D0, 0x000001E0, 0x00024C1C, 0x0002C817, true);
  // A denormal L0 is enough; denormals in the L1 parts alone are left (capture 1750's shadow-pass c40).
  Expect("L0 denormal", 0x00000001, 0, 0, 0, true);
  Expect("L0 -denormal", 0x807FFFFF, Bits(0.5f), 0, 0, true);
  Expect("L1 denormal only", Bits(5.31736f), 0, 0, 0x00000001, false);
  Expect("1750 shadow pass", 0x00000000, 0x00000000, 0x80000001, 0x00000003, false);

  // Healthy rows of every capture read: menus (3 sqrt(pi)), races, with +0 / -0 L1 parts.
  const float menu = 3.0f * std::sqrt(3.14159265f);
  Expect("menu", Bits(menu), 0, 0, 0, false);
  Expect("menu, -0", Bits(menu), 0x80000000, 0, 0x80000000, false);
  Expect("race 3000", Bits(2.65868f), 0, 0, 0, false);
  Expect("race 11/28", Bits(3.05748f), 0x80000000, 0, 0, false);

  // Dark rooms are never junk: zeros, tiny and negative normal values, the smallest normal float.
  Expect("all zero", 0, 0, 0, 0, false);
  Expect("all -0", 0x80000000, 0x80000000, 0x80000000, 0x80000000, false);
  Expect("very dark", Bits(1e-6f), Bits(-1e-7f), Bits(3e-8f), 0, false);
  Expect("smallest normal", 0x00800000, 0x80800000, 0, 0, false);
  Expect("L1 parts", Bits(0.2f), Bits(-0.15f), Bits(0.05f), Bits(-0.01f), false);
  Expect("bright", Bits(1000.0f), Bits(-500.0f), 0, 0, false);
  Expect("just under 2^20", Bits(1048575.0f), 0, 0, 0, false);

  // Never light: not finite, or absurdly large.
  Expect("NaN", 0x7FC00000, 0, 0, 0, true);
  Expect("+inf", Bits(menu), 0x7F800000, 0, 0, true);
  Expect("-inf", Bits(menu), 0, 0xFF800000, 0, true);
  Expect("2^20", Bits(1048576.0f), 0, 0, 0, true);
  Expect("-1e30", Bits(-1e30f), 0, 0, 0, true);

  // A race row (capture 3000, L1 up to about 1.5) and a far-out L1 part.
  Expect("race 3000 L1", 0x402A27D4, 0xBFC17AFE, 0xBC1A046D, 0xBE88C060, false);
  Expect("L1 out of range", Bits(menu), Bits(2e6f), 0, 0, true);

  // A boot to the opening race: the leftover memory a view held while the race set it up.
  Expect("boot 1719", 0xD4202797, 0xE388F53D, 0x34020F00, 0x0000000C, true);
  Expect("boot 1720", 0xFC9B2474, 0xB0E825FB, 0x901CDF08, 0xBA43288B, true);
  Expect("boot 1723", 0x15294578, 0x42E6AF61, 0x2CE45D70, 0x6BE1FB84, true);
  Expect("boot 1733 (passes: neither junk nor trusted)", 0x075F0023, 0x05101D00, 0x40C80338, 0x41D30008, false);

  // Trusted stand-ins: every real row; not a dark 0, not the boot's leftover, not junk.
  auto Trusted = [](const char* what, uint32_t x, uint32_t y, uint32_t z, uint32_t w, bool want) {
    const uint32_t row[4] = {x, y, z, w};
    if (TrustedRow(row) == want) return;
    ++g_failed;
    std::printf("FAIL trusted %s: %08X %08X %08X %08X should be %s\n", what, x, y, z, w, want ? "trusted" : "not");
  };
  Trusted("menu", Bits(menu), 0x80000000, 0, 0, true);
  Trusted("race 3000", 0x402A27D4, 0xBFC17AFE, 0xBC1A046D, 0xBE88C060, true);
  Trusted("race 11/28", 0x4043ADCD, 0xBFA70062, 0xBC523DF5, 0xBBC714B3, true);
  Trusted("dark 0", 0, 0, 0, 0, false);
  Trusted("negative L0", Bits(-2.0f), 0, 0, 0, false);
  Trusted("tiny L0", Bits(1e-4f), 0, 0, 0, false);
  Trusted("boot 1733", 0x075F0023, 0x05101D00, 0x40C80338, 0x41D30008, false);
  Trusted("L1 denormal", Bits(menu), 0, 0x00000001, 0, false);
  Trusted("13078", 0x000001D0, 0x000001E0, 0x80024C1C, 0x8002C817, false);
  // A view being set up stays as the game draws it: longer than the boot's 14 frames of leftover memory.
  if (fm4::view_light::kJunkFrames <= 14) {
    ++g_failed;
    std::printf("FAIL kJunkFrames %u within the boot's 14 frames of set-up\n", fm4::view_light::kJunkFrames);
  }

  // Single components.
  if (Denormal(0) || Denormal(0x80000000) || !Denormal(1) || !Denormal(0x807FFFFF) || Denormal(0x00800000) ||
      OutOfRange(Bits(1048575.0f)) || !OutOfRange(Bits(1048576.0f)) || !OutOfRange(0x7FC00000)) {
    ++g_failed;
    std::printf("FAIL single components\n");
  }

  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all cases passed\n");
  return 0;
}
