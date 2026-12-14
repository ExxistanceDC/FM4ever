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
// up along the rim's circle toward 12 o'clock, toward the driver along the column, out along the radius; and each
// hand's grip opening, degrees: [0] the four fingers, [1] the thumb; + opens the hand, - closes it.
struct Row {
  uint32_t car_id;
  float centre[3], axis[3], side[3], up[3];
  float move[2][3];
  float grip[2][2];
};

inline bool HasMove(const Row& r, int hand) {
  return r.move[hand][0] != 0.0f || r.move[hand][1] != 0.0f || r.move[hand][2] != 0.0f;
}

inline bool HasGrip(const Row& r, int hand) { return r.grip[hand][0] != 0.0f || r.grip[hand][1] != 0.0f; }

// The grip's joints by bone name (DriverLOD001.gr2's skeleton), as open_class:
// side * 2 + (0 a finger, 1 the thumb) for the fingers' joints 00-02 (Bone_FingerA..D_L / _R 00-02) and the thumbs'
// three joints (Bone_Thumb_R00-02; the left thumb is Bone01-03); -1 for every other bone (the 03 tips follow).
inline int GripClass(const char* n) {
  auto prefix = [](const char* s, const char* p) {
    while (*p)
      if (*s++ != *p++) return false;
    return true;
  };
  if (prefix(n, "Bone_Finger") && n[11] && n[12] == '_' && (n[13] == 'L' || n[13] == 'R') && n[14] == '0' &&
      n[15] >= '0' && n[15] <= '2' && !n[16])
    return n[13] == 'L' ? 0 : 2;
  if (prefix(n, "Bone_Thumb_R0") && n[13] >= '0' && n[13] <= '2' && !n[14]) return 2 + 1;
  if (prefix(n, "Bone0") && n[5] >= '1' && n[5] <= '3' && !n[6]) return 0 + 1;
  return -1;
}

// A row-vector 4x4 (Granny's world pose layout: rows X, Y, Z, translation).
struct M4 {
  double m[4][4];
};

inline M4 MulM4(const M4& a, const M4& b) {
  M4 o;
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j) {
      double acc = 0;
      for (int k = 0; k < 4; ++k) acc += a.m[i][k] * b.m[k][j];
      o.m[i][j] = acc;
    }
  return o;
}

// The inverse of an affine row-vector 4x4 (last column 0, 0, 0, 1); false if its 3x3 is degenerate.
inline bool InverseM4(const M4& a, M4* o) {
  const double(&r)[4][4] = a.m;
  const double det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) - r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
                     r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
  if (std::fabs(det) < 1e-30) return false;
  double inv[3][3];
  inv[0][0] = (r[1][1] * r[2][2] - r[1][2] * r[2][1]) / det;
  inv[0][1] = (r[0][2] * r[2][1] - r[0][1] * r[2][2]) / det;
  inv[0][2] = (r[0][1] * r[1][2] - r[0][2] * r[1][1]) / det;
  inv[1][0] = (r[1][2] * r[2][0] - r[1][0] * r[2][2]) / det;
  inv[1][1] = (r[0][0] * r[2][2] - r[0][2] * r[2][0]) / det;
  inv[1][2] = (r[0][2] * r[1][0] - r[0][0] * r[1][2]) / det;
  inv[2][0] = (r[1][0] * r[2][1] - r[1][1] * r[2][0]) / det;
  inv[2][1] = (r[0][1] * r[2][0] - r[0][0] * r[2][1]) / det;
  inv[2][2] = (r[0][0] * r[1][1] - r[0][1] * r[1][0]) / det;
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) o->m[i][j] = inv[i][j];
    o->m[i][3] = 0;
  }
  for (int j = 0; j < 3; ++j) o->m[3][j] = -(r[3][0] * inv[0][j] + r[3][1] * inv[1][j] + r[3][2] * inv[2][j]);
  o->m[3][3] = 1;
  return true;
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

inline M4 LoadM4(const uint8_t* base, uint32_t address) {
  M4 m;
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j) m.m[i][j] = LoadF32(base, address + 16u * i + 4u * j);
  return m;
}
inline void StoreM4(uint8_t* base, uint32_t address, const M4& m) {
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j) StoreF32(base, address + 16u * i + 4u * j, float(m.m[i][j]));
}

// The turn of one grip joint by `degrees` of the hand's opening, in the game's bone-local axes (row-vector 4x4).
// The tool (world_pose_open) turns each joint's local transform about the bone's own
// Z in DriverLOD001.gr2's axes (the axis the steering clips' finger curl turns about) by -degrees / 3:
// rows (c, s, 0), (-s, c, 0), (0, 0, 1). The game's skeleton is in other axes (Granny converts the file's axis system
// when FM4 loads it): a bone's local x in the game is minus the file's z, y the file's x, z minus the file's y [V, in
// game, two F10s of the opening race's 458 with a test row: the turn written about the game's local Z
// matched the tool's turn about the file's local -Y, the one about the game's local Y the tool's about the file's +X,
// the fingers within 0.4 / 0.8 mm RMS each time]. So the file's Z turn is, in the game's axes, a turn about local -X:
// rows (1, 0, 0), (0, c, -s), (0, s, c).
inline M4 GripTurn(double degrees) {
  constexpr double kPi = 3.14159265358979323846;
  const double r = -degrees / 3.0 * kPi / 180.0, c = std::cos(r), s = std::sin(r);
  return M4{{{1, 0, 0, 0}, {0, c, -s, 0}, {0, s, c, 0}, {0, 0, 0, 1}}};
}

// One hand's grip opened in a Granny world pose's buffer, as the tool's world_pose_open does it: each
// finger / thumb joint's local transform L is turned (GripTurn: a third of the hand's opening per joint, about the
// curl's axis), L' = T . L, and the world pose rebuilt down the chain, W' = L' . W'(parent). From the world pose FM4
// has built, L = W . W(parent)^-1, so W' = T . W . W(parent)^-1 . W'(parent): the changed bones' deltas W^-1 . W' are
// carried to their children (the joints after a turned one, the fingertips' 03 bones). `bones` lists the hand's arm
// bones in skeleton order (parents before children), `kind` each one's joint kind (0 finger, 1 thumb, -1 not a grip
// joint), `parent_slot` its parent's index in that list (-1: outside it, unchanged); angle[0] the fingers', angle[1]
// the thumb's opening in degrees. Bones that neither turn nor follow a turned one are not written (angles 0: the pose
// stays byte-identical).
inline int OpenGrip(uint8_t* base, uint32_t buffer, uint32_t bone_count, const uint16_t* bones, const int8_t* kind,
                    const int16_t* parent_slot, int n, const double angle[2]) {
  if (n <= 0 || (angle[0] == 0.0 && angle[1] == 0.0)) return 0;
  M4 delta[128];
  bool changed[128] = {};
  int written = 0;
  for (int i = 0; i < n && i < 128; ++i) {
    if (bones[i] >= bone_count) continue;
    const double a = kind[i] >= 0 ? angle[kind[i]] : 0.0;
    const int p = parent_slot[i];
    const bool follows = p >= 0 && p < i && changed[p];
    if (a == 0.0 && !follows) continue;
    const uint32_t at = buffer + uint32_t(bones[i]) * 64u;
    const M4 w = LoadM4(base, at);
    M4 w2 = w;
    if (a != 0.0) w2 = MulM4(GripTurn(a), w);
    if (follows) w2 = MulM4(w2, delta[p]);
    M4 inv;
    if (!InverseM4(w, &inv)) continue;
    StoreM4(base, at, w2);
    delta[i] = MulM4(inv, w2);
    changed[i] = true;
    ++written;
  }
  return written;
}

}  // namespace fm4::driver_hands
