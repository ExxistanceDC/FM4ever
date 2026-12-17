// Unit test of the per-hand arm offset (game\driver_hands.cpp, driver_hands_math.h). Built only when asked
// for: cmake --build out\fm4 --target fm4_driver_hands_test, then out\fm4\fm4_driver_hands_test.exe.
//   1. SideDelta against \handgrip.exe (the tool that chooses the values): the 1968 Abarth 595's
//      wheel and grip anchors, its RECOMMENDED per-arm moves, the tool's arm translations.
//   2. ShiftBones on a world pose buffer in guest (big-endian) layout: only the listed bones' translation rows change;
//      an empty list or a zero move leaves every byte as it was.
//   3. The car frame: model -> world -> model with a mirrored rotation (FM4's cars' world rows have determinant -1).
//   4. The grip: OpenGrip on a small hand against the pose rebuilt from turned locals; grip 0 writes nothing.
//   5. The follow: straight ahead nothing; at a turn the anchor on the rim at its place + FM4's path and the
//      twist restored; FollowArm in world space through a mirrored car frame; eased to 0 nothing.
//   6. The built-in table: rows counted (a car without a row runs FM4's own code only).
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "game/driver_hands_math.h"

using namespace fm4::driver_hands;

namespace {

const Row kRows[] = {
#include "game/driver_hands_table.inc"
    {0u, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {{0, 0, 0}, {0, 0, 0}}, {{0, 0}, {0, 0}}, {{0, 0, 0, 0}, {0, 0, 0, 0}}},
};

// a rotation about an axis (row-vector), a scale and a translation
M4 Affine(double ax, double ay, double az, double ang, double scale, double tx, double ty, double tz) {
  const double l = std::sqrt(ax * ax + ay * ay + az * az);
  ax /= l; ay /= l; az /= l;
  const double c = std::cos(ang), s = std::sin(ang), t = 1 - c;
  const double r[3][3] = {{t * ax * ax + c, t * ax * ay + s * az, t * ax * az - s * ay},
                          {t * ax * ay - s * az, t * ay * ay + c, t * ay * az + s * ax},
                          {t * ax * az + s * ay, t * ay * az - s * ax, t * az * az + c}};
  M4 m{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j) m.m[i][j] = r[i][j] * scale;
  m.m[3][0] = tx; m.m[3][1] = ty; m.m[3][2] = tz; m.m[3][3] = 1;
  return m;
}
// the joint's turn, written out here (GripTurn's rows, checked against it below)
M4 Rz(double deg) {
  const double r = -deg / 3.0 * 3.14159265358979323846 / 180.0, c = std::cos(r), s = std::sin(r);
  return M4{{{1, 0, 0, 0}, {0, c, -s, 0}, {0, s, c, 0}, {0, 0, 0, 1}}};
}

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

  // 4. the grip: a hand with a finger of three joints and a tip, and a thumb joint, posed from known
  //    locals with the world pose's scale (Granny's 0.05 x DriverHandsScale) and a car's world matrix; OpenGrip
  //    against the pose rebuilt with each joint's local turned, L' = Rz . L (the tool's world_pose_open)
  {
    M4 local[5] = {Affine(0.2, 1, 0.3, 0.7, 0.05, 3.4, 0.9, -7.4), Affine(0, 0, 1, 0.4, 1, 1.2, 0.1, 0.0),
                   Affine(0.1, 0.2, 1, 0.5, 1, 0.9, 0.0, 0.05), Affine(0, 0.1, 1, 0.3, 1, 0.7, 0.02, 0.0),
                   Affine(1, 0.3, 0.2, -0.6, 1, 0.5, -0.6, 0.4)};
    const int parent[5] = {-1, 0, 1, 2, 0};
    const int8_t kind[5] = {-1, 0, 0, -1, 1};  // the hand, finger 00 / 01, the tip (03), the thumb
    const int16_t slot[5] = {-1, 0, 1, 2, 0};
    const uint16_t list[5] = {0, 1, 2, 3, 4};
    auto pose = [&](const double ang[2], M4 out[5]) {
      for (int j = 0; j < 5; ++j) {
        M4 l = local[j];
        if (kind[j] >= 0 && ang[kind[j]] != 0) l = MulM4(Rz(ang[kind[j]]), l);
        out[j] = parent[j] < 0 ? l : MulM4(l, out[parent[j]]);
      }
    };
    std::vector<uint8_t> g(64 + 5 * 64);
    const double none[2] = {0, 0}, ang[2] = {30.0, -15.0};
    M4 w[5], want[5];
    pose(none, w);
    for (int j = 0; j < 5; ++j) StoreM4(g.data(), 64 + 64 * j, w[j]);
    const std::vector<uint8_t> was = g;
    Check(OpenGrip(g.data(), 64, 5, list, kind, slot, 5, none) == 0 && g == was,
          "grip 0: nothing written, the pose byte-identical");
    pose(ang, want);
    const int written = OpenGrip(g.data(), 64, 5, list, kind, slot, 5, ang);
    double err = 0;
    for (int j = 0; j < 5; ++j) {
      const M4 got = LoadM4(g.data(), 64 + 64 * j);
      for (int a = 0; a < 4; ++a)
        for (int b = 0; b < 3; ++b) err = std::fmax(err, std::fabs(got.m[a][b] - want[j].m[a][b]));
    }
    std::printf("      OpenGrip against the rebuilt pose: %d bones written, largest difference %.2g\n", written, err);
    Check(written == 4 && err < 2e-5, "OpenGrip = the pose rebuilt from turned locals (floats in guest memory)");
    Check(std::memcmp(g.data() + 64, was.data() + 64, 64) == 0, "the hand itself is not written");
    {
      // GripTurn = the tool's turn about the file's local Z, carried into the game's axes (game x = -file z,
      // y = file x, z = -file y)
      const double deg = 21.0, r = -deg / 3.0 * 3.14159265358979323846 / 180.0, c = std::cos(r), s = std::sin(r);
      const M4 file = {{{c, s, 0, 0}, {-s, c, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}};
      const M4 a = {{{0, 1, 0, 0}, {0, 0, -1, 0}, {-1, 0, 0, 0}, {0, 0, 0, 1}}};   // file axis -> game coordinates
      const M4 ai = {{{0, 0, -1, 0}, {1, 0, 0, 0}, {0, -1, 0, 0}, {0, 0, 0, 1}}};
      const M4 game = MulM4(MulM4(ai, file), a), t = GripTurn(deg);
      double e = 0;
      for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) e = std::fmax(e, std::fabs(game.m[i][j] - t.m[i][j]));
      Check(e < 1e-15, "GripTurn = the tool's file-axes turn in the game's axes");
    }
    Check(GripClass("Bone_FingerA_L00") == 0 && GripClass("Bone_FingerD_R02") == 2 && GripClass("Bone_Thumb_R01") == 3 &&
              GripClass("Bone03") == 1 && GripClass("Bone04") == -1 && GripClass("Bone_FingerB_L03") == -1 &&
              GripClass("Bone_HandL") == -1,
          "GripClass = the tool's open_class");
  }

  // 5. the follow
  {
    Row fr{};
    for (int k = 0; k < 3; ++k) {
      fr.centre[k] = c[k];
      fr.axis[k] = a[k];
    }
    fr.side[0] = 1.0f;
    fr.up[1] = a[2];
    fr.up[2] = -a[1];
    double p0[3];
    Fm4Path(kLeft, 0.0, p0);
    double pe[3], pf[3];
    Fm4Path(kRight, 200.0, pe);
    Fm4Path(kRight, kFm4Path[kRight][kPathPoints - 1][0], pf);
    Check(std::fabs(p0[0]) + std::fabs(p0[1]) + std::fabs(p0[2]) < 1e-12 && pe[0] == pf[0] && pe[2] == pf[2],
          "FM4's path: nothing straight ahead, held past its ends");
    // a hand: anchor, wrist, knuckle (model space) on the Abarth's wheel; its straight-ahead place is itself
    const double A[3] = {0.089123, 0.696941, -0.414787}, W[3] = {0.06, 0.65, -0.36}, K[3] = {0.08, 0.70, -0.37};
    double r0, a0, ph0, tw0;
    HandOnWheel(fr, A, W, K, &r0, &a0, &ph0, &tw0);
    fr.follow[kLeft][0] = float(r0); fr.follow[kLeft][1] = float(a0);
    fr.follow[kLeft][2] = float(tw0); fr.follow[kLeft][3] = float(ph0);
    double rot, T[3];
    FollowHand(fr, kLeft, A, W, K, 1.0, &rot, T);
    Check(std::fabs(rot) < 1e-6 && std::fabs(T[0]) + std::fabs(T[1]) + std::fabs(T[2]) < 1e-6,
          "the follow straight ahead is nothing (within the places' float rounding)");
    // the hand turned 40 degrees round the wheel and pushed 3 cm along the column, its wrist bent: the follow puts the
    // anchor at its place + FM4's path and the twist at the straight one + the path's
    const double ang = 40.0 * 3.14159265358979323846 / 180.0;
    const double ax[3] = {a[0], a[1], a[2]}, ctr[3] = {c[0], c[1], c[2]};
    double A1[3], W1[3], K1[3];
    TurnAbout(ax, ctr, ang, A, A1);
    TurnAbout(ax, ctr, ang, W, W1);
    TurnAbout(ax, ctr, ang + 0.2, K, K1);
    for (int k = 0; k < 3; ++k) {
      A1[k] += 0.03 * a[k];
      W1[k] += 0.03 * a[k];
      K1[k] += 0.03 * a[k];
    }
    FollowHand(fr, kLeft, A1, W1, K1, 1.0, &rot, T);
    double A2[3], W2[3], K2[3];
    TurnAbout(ax, W1, rot, A1, A2);
    TurnAbout(ax, W1, rot, K1, K2);
    for (int k = 0; k < 3; ++k) {
      A2[k] += T[k];
      W2[k] = W1[k] + T[k];
      K2[k] += T[k];
    }
    double r2, a2, ph2, tw2, ph1, tmp1, tmp2, tmp3, path[3];
    HandOnWheel(fr, A1, W1, K1, &tmp1, &tmp2, &ph1, &tmp3);
    HandOnWheel(fr, A2, W2, K2, &r2, &a2, &ph2, &tw2);
    Fm4Path(kLeft, WrapPi(ph1 - ph0) * 180.0 / 3.14159265358979323846, path);
    const double er = std::fabs(r2 - (r0 + path[0] / 1000)), ea = std::fabs(a2 - (a0 + path[1] / 1000)),
                 et = std::fabs(WrapPi(tw2 - (tw0 + path[2] * 3.14159265358979323846 / 180))),
                 ep = std::fabs(WrapPi(ph2 - ph1));
    std::printf("      follow at 40 degrees: radius %.2g m, axial %.2g m, twist %.2g rad, angle %.2g rad off\n", er, ea, et, ep);
    Check(er < 1e-5 && ea < 1e-5 && et < 1e-5 && ep < 1e-5,
          "the follow: anchor on the rim at its place + FM4's path, the angle kept, the twist straight + the path's");
    double rh, Th[3];
    FollowHand(fr, kLeft, A1, W1, K1, 0.0, &rh, Th);
    Check(rh == 0.0 && Th[0] == 0.0 && Th[1] == 0.0 && Th[2] == 0.0, "the follow eased to 0: nothing");
    // in a world pose: a mirrored car frame; bones as frames at the model points; the hand bone turns and moves as the
    // model-space follow says, the forearm only moves
    Frame f2{{{0.390609, 0.0, -0.920577}, {-0.0156, 0.99985, -0.0066}, {-0.9204, -0.0170, -0.3905}}, {3.4089, -7.4134, 0.8861}};
    std::vector<uint8_t> g(64 + 2 * 64);
    auto put = [&](int b, const double p[3]) {
      M4 m{};
      for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) m.m[i][j] = f2.rot[i][j];   // the bone's frame = the car's
      for (int j = 0; j < 3; ++j) m.m[3][j] = p[0] * f2.rot[0][j] + p[1] * f2.rot[1][j] + p[2] * f2.rot[2][j] + f2.pos[j];
      m.m[3][3] = 1;
      StoreM4(g.data(), 64 + 64 * b, m);
    };
    const double fore[3] = {W1[0] + 0.02, W1[1] - 0.05, W1[2] + 0.1};
    put(0, fore);
    put(1, K1);
    const uint16_t list[2] = {0, 1};
    const int8_t hand_of[2] = {0, 1};
    FollowArm(g.data(), 64, 2, list, hand_of, 2, f2, ax, rot, W1, T);
    double want0[3], want1[3], got[3], e = 0;
    for (int k = 0; k < 3; ++k) want0[k] = fore[k] + T[k];
    TurnAbout(ax, W1, rot, K1, want1);
    for (int k = 0; k < 3; ++k) want1[k] += T[k];
    const double* want[2] = {want0, want1};
    for (int b = 0; b < 2; ++b) {
      const M4 m = LoadM4(g.data(), 64 + 64 * b);
      const double w[3] = {m.m[3][0], m.m[3][1], m.m[3][2]};
      WorldToModel(f2, w, got);
      for (int k = 0; k < 3; ++k) e = std::fmax(e, std::fabs(got[k] - want[b][k]));
    }
    std::printf("      FollowArm in world space: largest difference %.2g m\n", e);
    Check(e < 2e-5, "FollowArm = the model-space follow through a mirrored car frame (floats in guest memory)");
    std::vector<uint8_t> g2 = g;
    FollowArm(g.data(), 64, 2, list, hand_of, 2, f2, ax, 0.0, W1, zero);
    Check(g == g2, "FollowArm with nothing to do writes nothing");
  }

  // 6. the table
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
