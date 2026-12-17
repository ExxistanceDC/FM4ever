// Unit test of the small-rim rules (game\small_rim_rules.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_small_rim_test
//   out\fm4\fm4_small_rim_test.exe          (exit code 0 = every case passed)
#include <cmath>
#include <cstdio>

#include "game/small_rim_rules.h"

using namespace fm4::small_rim;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    ++g_failed;
  }
}

bool Near(std::optional<float> v, float want) { return v && std::fabs(*v - want) < 1e-4f; }

}  // namespace

int main() {
  Check(ShopRimFitted("AUS_MiniCooperS_65", "BUD_P1_Racing_QF"), "a shop rim");
  Check(!ShopRimFitted("AUS_MiniCooperS_65", "AUS_MiniCooperS_65"), "the stock wheel");
  Check(!ShopRimFitted("AUS_MiniCooperS_65", "aus_minicoopers_65"), "the stock wheel, other case");
  Check(!ShopRimFitted("", "BBS_RE"), "no car name");
  Check(!ShopRimFitted("FIA_595_68", ""), "no wheel name");
  {
    const auto m = ParseSmallRim(
        "<?xml version=\"1.0\"?>\r\n<SmallRim>\r\n  <Rim Name=\"BUD_P1_Racing_QF\" Depth=\"0.8778\"/>\r\n"
        "  <Rim Name=\"OZ_SuperturismoGT\" Depth=\"0.9641\"/>\r\n  <Rim Name=\"Bad\" Depth=\"1.2\"/>\r\n"
        "  <Rim Name=\"Bad2\" Depth=\"x\"/>\r\n  <Rim Depth=\"0.9\"/>\r\n</SmallRim>\r\n");
    Check(m && m->size() == 2, "two good rims read");
    Check(m && m->count("bud_p1_racing_qf") && std::fabs(m->at("bud_p1_racing_qf") - 0.8778f) < 1e-6f, "a factor");
    Check(m && !m->count("bad") && !m->count("bad2"), "out-of-range and unreadable factors left out");
    Check(!ParseSmallRim("<RimPaint Source=\"body\"/>"), "not a SmallRim file");
    const auto empty = ParseSmallRim("<SmallRim>\r\n</SmallRim>");
    Check(empty && empty->empty(), "a car with no rim standing out");
  }
  {
    const Block b = WithDepth({1.12194f, 0.215f, 0.0032f}, 0.88f);
    Check(std::fabs(b.x_scale - 1.12194f * 0.88f) < 1e-6f, "the wheel narrower");
    Check(std::fabs(b.x_scale * b.tyre_width - 1.12194f * 0.215f) < 1e-6f, "the tyre's width kept");
    Check(std::fabs(b.tyre_offset / b.tyre_width - 0.0032f / 0.215f) < 1e-6f, "the tyre's offset kept");
  }
  Check(Near(WeightBelow14(10 * 0.0254f), -0.4f), "10 inches: -0.4");
  Check(Near(WeightBelow14(12 * 0.0254f), -0.2f), "12 inches: -0.2");
  Check(!WeightBelow14(14 * 0.0254f + 1e-6f), "14 inches: FM4's own value stays");
  Check(!WeightBelow14(18 * 0.0254f), "18 inches: FM4's own value stays");
  Check(Near(WeightBelow14(0.01f), -1.0f), "a tiny rim: held at -1");
  Check(!WeightBelow14(0.0f) && !WeightBelow14(-1.0f) && !WeightBelow14(NAN), "no diameter");
  const uint32_t model = 0x40120000;
  Check(BlockOfModel(model + 0x3570, model), "wheel 0's block");
  Check(BlockOfModel(model + 0x3570 + 3 * 0x60, model), "wheel 3's block");
  Check(!BlockOfModel(model + 0x3570 + 4 * 0x60, model), "past the four blocks");
  Check(!BlockOfModel(model + 0x3570 + 0x10, model), "not at a block's start");
  Check(!BlockOfModel(model + 0x3560, model), "before the blocks");
  Check(!BlockOfModel(0x00001000, model), "another address");
  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all cases passed\n");
  return 0;
}
