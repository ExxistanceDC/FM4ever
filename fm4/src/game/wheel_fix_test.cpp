// Unit test of the wheel-in-arch fix's rules (game\wheel_fix_rules.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_wheel_fix_test
//   out\fm4\fm4_wheel_fix_test.exe          (exit code 0 = every case passed)
#include <cmath>
#include <cstdio>

#include "game/wheel_fix_rules.h"

using namespace fm4::wheel_fix;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    ++g_failed;
  }
}

bool Near(float a, float b) { return std::fabs(a - b) < 1e-5f; }
bool NearVec(const std::optional<Vec>& v, float x, float y, float z) {
  return v && Near(v->x, x) && Near(v->y, y) && Near(v->z, z);
}

}  // namespace

int main() {
  // The table: the eight cars, any case; nothing else.
  auto front_only = [](const char* m) { const Entry* e = Find(m); return e && e->front_back_m != 0 && e->rear_back_m == 0; };
  auto rear_only = [](const char* m) { const Entry* e = Find(m); return e && e->front_back_m == 0 && e->rear_back_m != 0; };
  Check(front_only("VW_GolfR32_03"), "the Golf R32, front");
  Check(Find("vw_golfr32_03") != nullptr, "any case");
  Check(front_only("SEA_LeonCupraR_03"), "the Leon, front");
  Check(rear_only("HYU_TuscaniElisa_03"), "the Tuscani, rear");
  Check(rear_only("SCI_tC_05"), "the tC, rear");
  Check(rear_only("SUZ_Liana_02"), "the Liana, rear");
  Check(rear_only("TOY_YarisS_08"), "the Yaris, rear");
  {
    const Entry* bora = Find("VW_BoraVR6_03");
    Check(bora && Near(bora->front_back_m, 0.009f) && Near(bora->rear_back_m, -0.009f), "the Bora, toward each other");
  }
  {
    const Entry* dbs = Find("AST_DBS_09");
    Check(dbs && Near(dbs->front_back_m, -0.015f) && Near(dbs->rear_back_m, -0.013f), "the DBS, both axles forward");
  }
  Check(!Find("VW_GolfR32_0"), "a shorter name");
  Check(!Find(""), "no name");
  Check(std::size(kEntries) == 8, "eight cars");
  Check(Describe(*Find("VW_GolfR32_03")) == "front drawn 20 mm back", "the Golf's log words");
  Check(Describe(*Find("AST_DBS_09")) == "front drawn 15 mm forward, rear drawn 13 mm forward", "the DBS's log words");
  Check(Describe(*Find("HYU_TuscaniElisa_03")) == "rear drawn 23 mm forward", "the Tuscani's log words");
  Check(Describe(*Find("TOY_YarisS_08")) == "rear drawn 12 mm forward", "the Yaris's log words");
  Check(Describe(*Find("VW_BoraVR6_03")) == "front drawn 9 mm back, rear drawn 9 mm forward", "the Bora's log words");

  // The offsets. A car at the world origin, unturned: its model z axis is world z, the front at -z.
  const Entry& golf = *Find("VW_GolfR32_03");
  const Vec origin{0, 0, 0}, z{0, 0, 1};
  // The Golf's wheels in its model space (the physics centers, z negated): front z -1.216, rear z +1.302.
  Check(NearVec(Offset(golf, origin, z, {-0.743f, 0.174f, -1.216f}), 0, 0, 0.020f), "the Golf's left front: 20 mm to +z");
  Check(NearVec(Offset(golf, origin, z, {0.743f, 0.174f, -1.216f}), 0, 0, 0.020f), "the right front the same");
  Check(!Offset(golf, origin, z, {-0.743f, 0.174f, 1.302f}), "the Golf's rear stays");
  const Entry& tuscani = *Find("HYU_TuscaniElisa_03");
  Check(NearVec(Offset(tuscani, origin, z, {-0.741f, 0.094f, 1.3395f}), 0, 0, -0.023f), "the Tuscani's rear: 23 mm to -z");
  Check(!Offset(tuscani, origin, z, {-0.741f, 0.094f, -1.1895f}), "the Tuscani's front stays");

  // A car elsewhere, turned 90 degrees about y (its model z axis along world +x) and scaled 2 in its matrix: the offset
  // follows the body's axis and keeps its length.
  {
    const Vec o{100, 5, -40}, zx{2, 0, 0};
    // its front wheel 1.216 m ahead: along -x of the world
    Check(NearVec(Offset(golf, o, zx, {100 - 1.216f, 5.17f, -40.74f}), 0.020f, 0, 0), "turned: along the body's axis");
    Check(!Offset(golf, o, zx, {100 + 1.302f, 5.17f, -40.74f}), "turned: the rear stays");
  }
  // A body tilted 10 degrees nose down (pitch): the offset tilts with it.
  {
    const float a = 10.0f * 3.14159265f / 180.0f;
    const Vec zt{0, std::sin(a), std::cos(a)};
    const auto off = Offset(golf, origin, zt, {-0.743f, -1.216f * std::sin(a), -1.216f * std::cos(a)});
    Check(NearVec(off, 0, 0.020f * std::sin(a), 0.020f * std::cos(a)), "tilted: along the tilted axis");
  }
  // The DBS: both axles move, each by its own distance (physics centers +-1.370 m).
  {
    const Entry& dbs = *Find("AST_DBS_09");
    Check(NearVec(Offset(dbs, origin, z, {-0.797f, 0.175f, -1.370f}), 0, 0, -0.015f), "the DBS's front: 15 mm to -z");
    Check(NearVec(Offset(dbs, origin, z, {0.797f, 0.175f, 1.370f}), 0, 0, -0.013f), "the DBS's rear: 13 mm to -z");
  }
  // The Bora: the axles move toward each other (physics centers 2.512 m apart).
  {
    const Entry& bora = *Find("VW_BoraVR6_03");
    Check(NearVec(Offset(bora, origin, z, {-0.745f, 0.1f, -1.256f}), 0, 0, 0.009f), "the Bora's front: 9 mm to +z");
    Check(NearVec(Offset(bora, origin, z, {0.745f, 0.1f, 1.256f}), 0, 0, -0.009f), "the Bora's rear: 9 mm to -z");
  }
  // Nonsense refused: no axis, a wheel at the origin, a wheel 10 m away.
  Check(!Offset(golf, origin, {0, 0, 0}, {-0.743f, 0.174f, -1.216f}), "no body axis");
  Check(!Offset(golf, origin, z, {0, 0, 0}), "a wheel at the body's origin");
  Check(!Offset(golf, origin, z, {0, 0, -10}), "a wheel far from the body");

  if (g_failed == 0) std::printf("wheel_fix: all cases passed\n");
  return g_failed == 0 ? 0 : 1;
}
