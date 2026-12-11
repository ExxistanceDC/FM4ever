// The per-hand arm offset's arithmetic (game\driver_hands.cpp): pure functions, shared by the hook and its
// unit test (driver_hands_test.cpp). The same sums as hg_side_delta, the tool that
// chose the values.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

namespace fm4::driver_hands {

constexpr int kLeft = 0, kRight = 1;

// One car's row: the steering wheel's frame in the car's model space (centre, column axis toward the driver, side =
// the car's +x in the rim's plane, up = 12 o'clock) and each arm's move in that frame at the hand's anchor, cm:
// up along the rim's circle toward 12 o'clock, toward the driver along the column, out along the radius.
struct Row {
  uint32_t car_id;
  float centre[3], axis[3], side[3], up[3];
  float move[2][3];
};

inline bool HasMove(const Row& r, int hand) {
  return r.move[hand][0] != 0.0f || r.move[hand][1] != 0.0f || r.move[hand][2] != 0.0f;
}

// The translation (car model space, metres) that moves the arm whose anchor (l / r_anchor_target) is at `a` by the
// row's move: polar about the wheel's centre in its plane, the arc `up` at the anchor's own radius.
inline void SideDelta(const Row& r, int hand, const double a[3], double d[3]) {
  double e[3], s = 0, u = 0, ax = 0;
  for (int k = 0; k < 3; ++k) e[k] = a[k] - r.centre[k];
  for (int k = 0; k < 3; ++k) {
    s += e[k] * r.side[k];
    u += e[k] * r.up[k];
    ax += e[k] * r.axis[k];
  }
  double rad = std::sqrt(s * s + u * u), phi = std::atan2(u, s);
  const double dphi = (r.move[hand][0] / 100.0) / (rad > 0.01 ? rad : 0.01);
  phi += hand == kLeft ? -dphi : dphi;  // the left hand sits near 180 degrees, the right near 0
  rad += r.move[hand][2] / 100.0;
  ax += r.move[hand][1] / 100.0;
  const double c = std::cos(phi), sn = std::sin(phi);
  for (int k = 0; k < 3; ++k) d[k] = r.centre[k] + rad * (c * r.side[k] + sn * r.up[k]) + ax * r.axis[k] - a[k];
}

// A row-vector affine frame: world = model * rot + pos (the car's world matrix, rows X, Y, Z, translation).
struct Frame {
  double rot[3][3];
  double pos[3];
};

// model = (world - pos) * inverse(rot); false if the rows are degenerate
inline bool WorldToModel(const Frame& f, const double w[3], double m[3]) {
  const double(&a)[3][3] = f.rot;
  const double det = a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0]) +
                     a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]);
  if (std::fabs(det) < 1e-12) return false;
  double inv[3][3];
  inv[0][0] = (a[1][1] * a[2][2] - a[1][2] * a[2][1]) / det;
  inv[0][1] = (a[0][2] * a[2][1] - a[0][1] * a[2][2]) / det;
  inv[0][2] = (a[0][1] * a[1][2] - a[0][2] * a[1][1]) / det;
  inv[1][0] = (a[1][2] * a[2][0] - a[1][0] * a[2][2]) / det;
  inv[1][1] = (a[0][0] * a[2][2] - a[0][2] * a[2][0]) / det;
  inv[1][2] = (a[0][2] * a[1][0] - a[0][0] * a[1][2]) / det;
  inv[2][0] = (a[1][0] * a[2][1] - a[1][1] * a[2][0]) / det;
  inv[2][1] = (a[0][1] * a[2][0] - a[0][0] * a[2][1]) / det;
  inv[2][2] = (a[0][0] * a[1][1] - a[0][1] * a[1][0]) / det;
  double q[3];
  for (int k = 0; k < 3; ++k) q[k] = w[k] - f.pos[k];
  for (int j = 0; j < 3; ++j) m[j] = q[0] * inv[0][j] + q[1] * inv[1][j] + q[2] * inv[2][j];
  return true;
}

// a model-space direction in world space
inline void ModelDirToWorld(const Frame& f, const double d[3], double w[3]) {
  for (int j = 0; j < 3; ++j) w[j] = d[0] * f.rot[0][j] + d[1] * f.rot[1][j] + d[2] * f.rot[2][j];
}

// Big-endian floats in guest memory.
inline float LoadF32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  v = __builtin_bswap32(v);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}
inline void StoreF32(uint8_t* base, uint32_t address, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  v = __builtin_bswap32(v);
  std::memcpy(base + address, &v, 4);
}
inline uint32_t LoadU32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

// Adds `d` (world, metres) to the translation row of each listed bone's 4x4 in a Granny world pose's buffer
// (64 bytes a bone, row-vector, translation at +48). Bones past the pose's count are skipped.
inline int ShiftBones(uint8_t* base, uint32_t buffer, uint32_t bone_count, const uint16_t* bones, int n,
                      const double d[3]) {
  int moved = 0;
  for (int i = 0; i < n; ++i) {
    if (bones[i] >= bone_count) continue;
    const uint32_t row = buffer + uint32_t(bones[i]) * 64u + 48u;
    for (int k = 0; k < 3; ++k) StoreF32(base, row + 4u * k, float(LoadF32(base, row + 4u * k) + d[k]));
    ++moved;
  }
  return moved;
}

}  // namespace fm4::driver_hands
