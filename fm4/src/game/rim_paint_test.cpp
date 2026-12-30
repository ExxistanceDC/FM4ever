// Unit test of the rim-paint rules (game\rim_paint_rules.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_rim_paint_test
//   out\fm4\fm4_rim_paint_test.exe          (exit code 0 = every case passed)
#include <cstdio>

#include "game/rim_paint_rules.h"

using namespace fm4::rim_paint;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    ++g_failed;
  }
}

std::optional<Colour> For(const Ask& ask, int r, int g, int b, float off = 0.0f) {
  return RimFor(ask, (float(r) + off) / 255.0f, (float(g) + off) / 255.0f, (float(b) + off) / 255.0f);
}

bool Is(const std::optional<Colour>& c, int r, int g, int b) { return c && c->r == r && c->g == g && c->b == b; }

}  // namespace

int main() {
  {
    const auto a = ParseRimPaint("<RimPaint Source=\"body\"/>\r\n");
    Check(a && a->body && a->pairs.empty(), "the body paint asked for");
    Check(a && !For(*a, 9, 9, 9), "the body paint: no colour of its own");
  }
  const auto a = ParseRimPaint(
      "<?xml version=\"1.0\"?>\r\n<RimPaint>\r\n  <Paint Body=\"102030\" Rim=\"444444\"/>\r\n"
      "  <Paint Body=\"c0a03f\" Rim=\"0A0B0C\"/>\r\n  <Paint Body=\"12345\" Rim=\"444444\"/>\r\n"
      "  <Paint Body=\"12345G\" Rim=\"444444\"/>\r\n  <Paint Rim=\"444444\"/>\r\n  <Paint Body=\"010203\"/>\r\n"
      "  <Paint OtherBody=\"010203\" Rim=\"444444\"/>\r\n</RimPaint>\r\n");
  Check(a && !a->body && a->pairs.size() == 2, "two good lines read, five bad ones left out");
  if (a) {
    Check(Is(For(*a, 0x10, 0x20, 0x30), 0x44, 0x44, 0x44), "the first colour");
    Check(Is(For(*a, 0xC0, 0xA0, 0x3F), 0x0A, 0x0B, 0x0C), "the second colour, small letters");
    Check(!For(*a, 0x11, 0x20, 0x30) && !For(*a, 0x10, 0x1F, 0x30) && !For(*a, 0x10, 0x20, 0x31), "one step off in a channel");
    Check(!For(*a, 0x10, 0x20, 0x30, 0.2f) && !For(*a, 0x10, 0x20, 0x30, -0.2f), "between two steps");
    Check(Is(For(*a, 0x10, 0x20, 0x30, 0.001f), 0x44, 0x44, 0x44), "a float's rounding");
    Check(!For(*a, 0xF0, 0xF0, 0xF0), "another paint");
  }
  bool every = true;          // every byte / 255 finds itself and nothing beside it
  for (int v = 0; v < 256; ++v) {
    const Ask one{false, {{Colour{uint8_t(v), uint8_t(255 - v), uint8_t(v)}, Colour{1, 2, 3}}}};
    every = every && Is(For(one, v, 255 - v, v), 1, 2, 3) && !For(one, v, 255 - v, v + 1) && !For(one, v, 255 - v, v - 1);
  }
  Check(every, "all 256 steps");
  Check(!ParseRimPaint(""), "an empty file");
  Check(!ParseRimPaint("<SmallRim/>"), "another file");
  Check(!ParseRimPaint("<RimPaint></RimPaint>"), "nothing asked for");
  Check(!ParseRimPaint("<RimPaint><Paint Body=\"102030\" Rim=\"444444\""), "a cut-off file");
  std::printf(g_failed ? "%d case(s) failed\n" : "rim paint rules: all passed\n", g_failed);
  return g_failed ? 1 : 0;
}
