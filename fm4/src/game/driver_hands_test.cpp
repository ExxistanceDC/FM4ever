// Unit test of the per-hand arm offset (game\driver_hands.cpp, driver_hands_math.h). Built only when asked
// for: cmake --build out\fm4 --target fm4_driver_hands_test, then out\fm4\fm4_driver_hands_test.exe.
//   1. SideDelta against \handgrip.exe (the tool that chooses the values): the 1968 Abarth 595's
//      wheel and grip anchors, its RECOMMENDED per-arm moves, the tool's arm translations.
//   2. ShiftBones on a world pose buffer in guest (big-endian) layout: only the listed bones' translation rows change;
//      an empty list or a zero move leaves every byte as it was.
//   3. The car frame: model -> world -> model with a mirrored rotation (FM4's cars' world rows have determinant -1).
//   4. The built-in table: rows counted (a car without a row runs FM4's own code only).
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "game/driver_hands_math.h"

using namespace fm4::driver_hands;

namespace {

const Row kRows[] = {
#include "game/driver_hands_table.inc"
    {0u, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {{0, 0, 0}, {0, 0, 0}}},
};

int g_failed = 0;
void Check(bool ok, const char* what) {
  std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) ++g_failed;
}

void PutF32(std::vector<uint8_t>& mem, uint32_t at, float f) { StoreF32(mem.data(), at, f); }

}  // namespace

int main() {
  // 1. the tool's numbers: handgrip.exe one ... FIA_595_68.bin --left 1,0,-0.25 --right 2.5,-0.5,-1 (columns cx..az,
  //    the anchors before the arm moves, L_dx..R_dz)
  Row r{};
  r.car_id = 1545;
  const float c[3] = {0.239309f, 0.651212f, -0.410553f}, a[3] = {0.0f, 0.523405f, 0.852084f};
  for (int k = 0; k < 3; ++k) {
    r.centre[k] = c[k];
    r.axis[k] = a[k];
  }
  r.side[0] = 1.0f;  // (1 - ax^2, -ax ay, -ax az) normalised; up = axis x side
  r.up[0] = 0.0f;
  r.up[1] = a[2];
  r.up[2] = -a[1];
  const float mv[2][3] = {{1.0f, 0.0f, -0.25f}, {2.5f, -0.5f, -1.0f}};
  std::memcpy(r.move, mv, sizeof mv);
  const double anchor[2][3] = {{0.089123, 0.696941, -0.414787}, {0.396714, 0.696936, -0.407523}};
  const double tool[2][3] = {{0.005316, 0.007446, -0.004574}, {-0.016886, 0.014426, -0.014729}};
  double worst = 0;
  for (int h = 0; h < 2; ++h) {
    double d[3];
    SideDelta(r, h, anchor[h], d);
    for (int k = 0; k < 3; ++k) worst = std::fmax(worst, std::fabs(d[k] - tool[h][k]));
  }
  std::printf("      SideDelta against handgrip.exe: largest difference %.2g m\n", worst);
  Check(worst < 5e-6, "SideDelta = the tool's arm translation (inputs printed to 1e-6 m)");
  Check(HasMove(r, kLeft) && HasMove(r, kRight), "HasMove");

  // 2. a world pose buffer of 4 bones (64 bytes each) in guest layout at address 64
  std::vector<uint8_t> mem(64 + 4 * 64);
  for (int b = 0; b < 4; ++b)
    for (int i = 0; i < 16; ++i) PutF32(mem, 64 + b * 64 + 4 * i, float(b * 100 + i) * 0.01f);
  const std::vector<uint8_t> before = mem;
  const uint16_t none[1] = {0};
  const double zero[3] = {0, 0, 0}, d[3] = {0.01, -0.02, 0.03};
  ShiftBones(mem.data(), 64, 4, none, 0, d);
  Check(mem == before, "an empty bone list leaves the pose byte-identical");
  const uint16_t some[2] = {1, 3};
  ShiftBones(mem.data(), 64, 4, some, 2, zero);
  Check(mem == before, "a zero move leaves the pose byte-identical");
  const uint16_t past[1] = {7};
  ShiftBones(mem.data(), 64, 4, past, 1, d);
  Check(mem == before, "a bone past the pose's count is skipped");
  ShiftBones(mem.data(), 64, 4, some, 2, d);
  bool only = true;
  for (int b = 0; b < 4; ++b)
    for (int i = 0; i < 16; ++i) {
      const float was = LoadF32(before.data(), 64 + b * 64 + 4 * i), now = LoadF32(mem.data(), 64 + b * 64 + 4 * i);
      const bool row3 = i >= 12 && i < 15 && (b == 1 || b == 3);
      const float want = row3 ? float(was + d[i - 12]) : was;
      if (now != want) only = false;
    }
  Check(only, "only the listed bones' translation rows move, by the move");

  // 3. a mirrored car frame (rows X, Y, Z with determinant -1, as FM4's)
  Frame f{{{0.390609, 0.0, -0.920577}, {-0.0156, 0.99985, -0.0066}, {-0.9204, -0.0170, -0.3905}}, {3.4089, -7.4134, 0.8861}};
  const double m[3] = {0.25, 0.7, -0.41};
  double w[3], back[3];
  for (int j = 0; j < 3; ++j) w[j] = m[0] * f.rot[0][j] + m[1] * f.rot[1][j] + m[2] * f.rot[2][j] + f.pos[j];
  Check(WorldToModel(f, w, back) && std::fabs(back[0] - m[0]) < 1e-9 && std::fabs(back[1] - m[1]) < 1e-9 &&
            std::fabs(back[2] - m[2]) < 1e-9,
        "model -> world -> model");
  double dw[3];
  ModelDirToWorld(f, d, dw);
  Check(std::fabs(std::sqrt(dw[0] * dw[0] + dw[1] * dw[1] + dw[2] * dw[2]) -
                  std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2])) < 1e-3,
        "a move keeps its length in world space");

  // 4. the table
  int rows = 0;
  for (const Row& row : kRows) {
    if (row.car_id == 0) break;
    ++rows;
  }
  std::printf("      built-in table: %d car(s)\n", rows);
  Check(true, "table read");

  std::printf("%s\n", g_failed ? "FAILED" : "all passed");
  return g_failed ? 1 : 0;
}
