#include "exec/draw_transforms.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numbers>
#include <unordered_map>

namespace renderer::exec {

Mat4 Mat4::Identity() {
  Mat4 r;
  for (int i = 0; i < 4; ++i) r.m[i][i] = 1.0;
  return r;
}

Mat4 operator*(const Mat4& a, const Mat4& b) {
  Mat4 r;
  for (int i = 0; i < 4; ++i) {
    for (int j = 0; j < 4; ++j) {
      double s = 0.0;
      for (int k = 0; k < 4; ++k) s += a.m[i][k] * b.m[k][j];
      r.m[i][j] = s;
    }
  }
  return r;
}

bool Invert(const Mat4& in, Mat4* out) {
  // Gauss-Jordan with partial pivoting.
  double a[4][8];
  for (int i = 0; i < 4; ++i) {
    for (int j = 0; j < 4; ++j) {
      a[i][j] = in.m[i][j];
      a[i][j + 4] = i == j ? 1.0 : 0.0;
    }
  }
  for (int c = 0; c < 4; ++c) {
    int pivot = c;
    for (int r = c + 1; r < 4; ++r) {
      if (std::abs(a[r][c]) > std::abs(a[pivot][c])) pivot = r;
    }
    if (std::abs(a[pivot][c]) < 1e-12) return false;
    if (pivot != c) {
      for (int j = 0; j < 8; ++j) std::swap(a[c][j], a[pivot][j]);
    }
    const double inv = 1.0 / a[c][c];
    for (int j = 0; j < 8; ++j) a[c][j] *= inv;
    for (int r = 0; r < 4; ++r) {
      if (r == c || a[r][c] == 0.0) continue;
      const double f = a[r][c];
      for (int j = 0; j < 8; ++j) a[r][j] -= f * a[c][j];
    }
  }
  for (int i = 0; i < 4; ++i) {
    for (int j = 0; j < 4; ++j) out->m[i][j] = a[i][j + 4];
  }
  return true;
}

namespace {

bool Used(const uint64_t used[4], uint32_t first, uint32_t count) {
  for (uint32_t c = first; c < first + count; ++c) {
    if (!((used[c >> 6] >> (c & 63)) & 1)) return false;
  }
  return true;
}

double Constant(const uint32_t* constants, uint32_t c, uint32_t component) {
  return double(std::bit_cast<float>(constants[c * 4 + component]));
}

// Registers first..first+3 as the car family's World (the columns of a row-vector matrix): a
// rotation (unit, orthogonal) in the first three, w 0, 0, 0, 1 - not just any data.
bool RigidRows(const uint32_t* constants, uint32_t first) {
  double r[3][3];
  for (uint32_t i = 0; i < 3; ++i) {
    for (uint32_t j = 0; j < 3; ++j) r[i][j] = Constant(constants, first + i, j);
    if (Constant(constants, first + i, 3) != 0.0) return false;
  }
  if (Constant(constants, first + 3, 3) != 1.0) return false;
  for (uint32_t i = 0; i < 3; ++i) {
    for (uint32_t k = i; k < 3; ++k) {
      const double dot = r[i][0] * r[k][0] + r[i][1] * r[k][1] + r[i][2] * r[k][2];
      if (std::abs(dot - (i == k ? 1.0 : 0.0)) > 2e-3) return false;
    }
  }
  return true;
}

double Dot3(const double* a, const double* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

bool Close(const Mat4& a, const Mat4& b) {
  for (int i = 0; i < 4; ++i) {
    for (int j = 0; j < 4; ++j) {
      const double x = a.m[i][j], y = b.m[i][j];
      // The largest of 1, |x| and |y| as std::max({...}) takes it (the first of equals), without
      // its call per element: this runs for every draw against every view (FindViews).
      double scale = 1.0;
      if (scale < std::abs(x)) scale = std::abs(x);
      if (scale < std::abs(y)) scale = std::abs(y);
      if (std::abs(x - y) > 1e-3 * scale) return false;
    }
  }
  return true;
}

// A perspective view-projection split into the projection and the rigid view: the view's
// rotation (rows: world to view) and the eye in world space.
struct Camera {
  Mat4 projection;
  double rotation[3][3];
  double eye[3];
};

// clip = P * V with P = [[sx,0,cx,0],[0,sy,cy,0],[0,0,a,b],[0,0,s,0]] and V rigid: V's z row is
// clip w's row scaled to unit length, x and y rows the rest of clip x and y, orthogonal to it.
bool Decompose(const Mat4& vp, Camera* out) {
  const double* r0 = vp.m[0];
  const double* r1 = vp.m[1];
  const double* r2 = vp.m[2];
  const double* r3 = vp.m[3];
  const double s = std::sqrt(Dot3(r3, r3));
  if (s < 1e-9) return false;  // orthographic (a shadow map's)
  double v[3][4];
  for (int j = 0; j < 4; ++j) v[2][j] = r3[j] / s;
  double scale[2], center[2];
  for (int row = 0; row < 2; ++row) {
    const double* r = row ? r1 : r0;
    center[row] = Dot3(r, v[2]);
    for (int j = 0; j < 4; ++j) v[row][j] = r[j] - center[row] * v[2][j];
    scale[row] = std::sqrt(Dot3(v[row], v[row]));
    if (scale[row] < 1e-9) return false;
    for (int j = 0; j < 4; ++j) v[row][j] /= scale[row];
  }
  if (std::abs(Dot3(v[0], v[1])) > 1e-3) return false;  // not a standard perspective
  const double a = Dot3(r2, v[2]);
  const double b = r2[3] - a * v[2][3];
  for (int j = 0; j < 3; ++j) {
    if (std::abs(r2[j] - a * v[2][j]) > 1e-3 * std::max(1.0, std::abs(a))) return false;
  }
  Mat4& p = out->projection;
  p = Mat4();
  p.m[0][0] = scale[0];
  p.m[0][2] = center[0];
  p.m[1][1] = scale[1];
  p.m[1][2] = center[1];
  p.m[2][2] = a;
  p.m[2][3] = b;
  p.m[3][2] = s;
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) out->rotation[i][j] = v[i][j];
  }
  // eye = -R^T t
  for (int j = 0; j < 3; ++j) {
    out->eye[j] = -(v[0][j] * v[0][3] + v[1][j] * v[1][3] + v[2][j] * v[2][3]);
  }
  return true;
}

void Cross(const double* a, const double* b, double* out) {
  out[0] = a[1] * b[2] - a[2] * b[1];
  out[1] = a[2] * b[0] - a[0] * b[2];
  out[2] = a[0] * b[1] - a[1] * b[0];
}

bool Normalize(double* v) {
  const double l = std::sqrt(Dot3(v, v));
  if (l < 1e-9) return false;
  for (int j = 0; j < 3; ++j) v[j] /= l;
  return true;
}

// The rotation about a unit axis (Rodrigues): R = cos I + sin [axis]x + (1 - cos) axis axis^T.
void AxisAngle(const double axis[3], double angle, double r[3][3]) {
  const double c = std::cos(angle), s = std::sin(angle);
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) r[i][j] = (i == j ? c : 0.0) + (1.0 - c) * axis[i] * axis[j];
  }
  r[0][1] -= s * axis[2];
  r[0][2] += s * axis[1];
  r[1][0] += s * axis[2];
  r[1][2] -= s * axis[0];
  r[2][0] -= s * axis[1];
  r[2][1] += s * axis[0];
}

// A wheel's turn between two frames, when it rolls: in a frame at speed it turns more than half a
// revolution, which the two orientations alone cannot tell. Rolling, it turns about its axle by
// distance / radius; the observed angle about the axle plus the whole turns that come closest to
// it is the turn (with a typical tyre radius, a wrong guess off by little): `axis` (b's axle, a
// unit world-space direction, signed so that rolling forward turns by a positive angle) and the
// signed `angle` (radians) it turned about it from a to b. The axle's own change between the
// frames - the car's yaw, the steering - is the swing: the shortest turn taking a's axle to b's,
// taken out before the spin is measured. False when the part does not roll so: no motion, or no
// column of its rotation along up x its motion (no axle there: it slides sideways, or is no wheel).
//
// Earlier the spin was measured about up x the motion rather than the axle: a
// wheel whose axle points off its motion - a slip angle or the steering in a turn, a few degrees -
// had the real-wheel blur's copies turned about a tilted axis, so the rim and tyre wobbled out of
// their plane: a flicker of the wheels in turns.
constexpr double kTyreRadius = 0.33;  // metres
bool RollingTurn(const Mat4& a, const Mat4& b, double axis[3], double* angle) {
  double move[3], roll[3];
  for (int j = 0; j < 3; ++j) move[j] = b.m[j][3] - a.m[j][3];
  const double distance = std::sqrt(Dot3(move, move));
  constexpr double kUp[3] = {0.0, 1.0, 0.0};  // FM4's world: y up
  Cross(kUp, move, roll);
  if (distance < 0.05 || !Normalize(roll)) return false;
  // The axle: the column of b's rotation along the roll axis; a column across it shows the turn.
  int axle = -1;
  double along = 0.9;
  for (int c = 0; c < 3; ++c) {
    double column[3] = {b.m[0][c], b.m[1][c], b.m[2][c]};
    if (!Normalize(column)) return false;
    if (std::abs(Dot3(column, roll)) > along) {
      along = std::abs(Dot3(column, roll));
      axle = c;
    }
  }
  if (axle < 0) return false;
  double ab[3] = {a.m[0][axle], a.m[1][axle], a.m[2][axle]};
  for (int j = 0; j < 3; ++j) axis[j] = b.m[j][axle];
  if (!Normalize(ab) || !Normalize(axis)) return false;
  if (Dot3(axis, roll) < 0.0) {
    for (int j = 0; j < 3; ++j) axis[j] = -axis[j];
  }
  if (Dot3(ab, axis) < 0.0) {
    for (double& v : ab) v = -v;
  }
  // The swing: a's axle onto b's.
  double q[3];
  Cross(ab, axis, q);
  const double sine = std::sqrt(Dot3(q, q));
  const double swing = std::atan2(sine, Dot3(ab, axis));
  if (!Normalize(q)) {
    q[0] = 1.0;
    q[1] = q[2] = 0.0;
  }
  double swing_rotation[3][3];
  AxisAngle(q, swing, swing_rotation);
  // The spin: a's across column swung like its axle, against b's, about b's axle.
  const int across = (axle + 1) % 3;
  double pa[3], pb[3];
  for (int j = 0; j < 3; ++j) {
    pa[j] = 0.0;
    for (int k = 0; k < 3; ++k) pa[j] += swing_rotation[j][k] * a.m[k][across];
    pb[j] = b.m[j][across];
  }
  const double da = Dot3(pa, axis), db = Dot3(pb, axis);
  for (int j = 0; j < 3; ++j) {
    pa[j] -= da * axis[j];
    pb[j] -= db * axis[j];
  }
  if (!Normalize(pa) || !Normalize(pb)) return false;
  double turned[3];
  Cross(pa, pb, turned);
  const double observed = std::atan2(Dot3(turned, axis), Dot3(pa, pb));
  const double expected = distance / kTyreRadius;
  const double turns = std::round((expected - observed) / (2.0 * std::numbers::pi));
  *angle = observed + 2.0 * std::numbers::pi * turns;
  return true;
}

// The 3x3 inverse of a World's rotation-and-scale part; false when singular.
bool Invert3(const Mat4& in, double out[3][3]) {
  const auto& m = in.m;
  const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
                     m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                     m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
  if (std::abs(det) < 1e-12) return false;
  out[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) / det;
  out[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) / det;
  out[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) / det;
  out[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) / det;
  out[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) / det;
  out[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) / det;
  out[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) / det;
  out[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) / det;
  out[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) / det;
  return true;
}

// A rotation matrix (column vectors) as a unit quaternion (x, y, z, w).
void QuaternionOf(const double r[3][3], double q[4]) {
  const double trace = r[0][0] + r[1][1] + r[2][2];
  if (trace > 0.0) {
    const double s = 2.0 * std::sqrt(1.0 + trace);
    q[3] = 0.25 * s;
    q[0] = (r[2][1] - r[1][2]) / s;
    q[1] = (r[0][2] - r[2][0]) / s;
    q[2] = (r[1][0] - r[0][1]) / s;
  } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
    const double s = 2.0 * std::sqrt(1.0 + r[0][0] - r[1][1] - r[2][2]);
    q[3] = (r[2][1] - r[1][2]) / s;
    q[0] = 0.25 * s;
    q[1] = (r[0][1] + r[1][0]) / s;
    q[2] = (r[0][2] + r[2][0]) / s;
  } else if (r[1][1] > r[2][2]) {
    const double s = 2.0 * std::sqrt(1.0 + r[1][1] - r[0][0] - r[2][2]);
    q[3] = (r[0][2] - r[2][0]) / s;
    q[0] = (r[0][1] + r[1][0]) / s;
    q[1] = 0.25 * s;
    q[2] = (r[1][2] + r[2][1]) / s;
  } else {
    const double s = 2.0 * std::sqrt(1.0 + r[2][2] - r[0][0] - r[1][1]);
    q[3] = (r[1][0] - r[0][1]) / s;
    q[0] = (r[0][2] + r[2][0]) / s;
    q[1] = (r[1][2] + r[2][1]) / s;
    q[2] = 0.25 * s;
  }
  // w >= 0: of the two quaternions of the rotation, the one nearer the identity.
  const double l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]) *
                   (q[3] < 0.0 ? -1.0 : 1.0);
  for (int j = 0; j < 4; ++j) q[j] /= l;
}

// The Hamilton product p * q of quaternions (x, y, z, w).
void QuaternionProduct(const double p[4], const double q[4], double out[4]) {
  out[0] = p[3] * q[0] + p[0] * q[3] + p[1] * q[2] - p[2] * q[1];
  out[1] = p[3] * q[1] - p[0] * q[2] + p[1] * q[3] + p[2] * q[0];
  out[2] = p[3] * q[2] + p[0] * q[1] - p[1] * q[0] + p[2] * q[3];
  out[3] = p[3] * q[3] - p[0] * q[0] - p[1] * q[1] - p[2] * q[2];
}

}  // namespace

bool TurnLaneDeltas(const DescribedDraw& d, const double turn[3][3],
                    float delta[kTurnLaneCount]) {
  const TurnShading shading = TurnShadingOf(d.vertex_shader);
  if (shading == TurnShading::kNone) return false;
  auto reads = [&d](uint32_t first, uint32_t count) {
    const uint32_t mask = ((1u << count) - 1) << first;
    return (d.turn_reads & mask) == mask;
  };
  const bool quaternion = shading == TurnShading::kWorldQuaternion;
  const bool deform = shading == TurnShading::kWorldNormalDeform;
  if (!reads(kTurnWorldLane, 9) || (!quaternion && !reads(kTurnNormalLane, 9)) ||
      (quaternion && !reads(kTurnQuaternionLane, 4)) || (deform && !reads(kTurnDeformLane, 2))) {
    return false;
  }
  double inverse[3][3];
  if (!Invert3(d.world, inverse)) return false;
  // The turn in the part's own space, and back: inverse(W) * turn^(+-1) * W (W the World's 3x3,
  // which may hold a scale or a mirror; turn^-1 = its transpose).
  auto local = [&](bool back, double out[3][3]) {
    double turn_w[3][3];
    for (int i = 0; i < 3; ++i) {
      for (int j = 0; j < 3; ++j) {
        turn_w[i][j] = 0.0;
        for (int k = 0; k < 3; ++k) {
          turn_w[i][j] += (back ? turn[k][i] : turn[i][k]) * d.world.m[k][j];
        }
      }
    }
    for (int i = 0; i < 3; ++i) {
      for (int j = 0; j < 3; ++j) {
        out[i][j] = 0.0;
        for (int k = 0; k < 3; ++k) out[i][j] += inverse[i][k] * turn_w[k][j];
      }
    }
  };
  for (uint32_t i = 0; i < kTurnLaneCount; ++i) delta[i] = 0.0f;
  // Columns: the World's rotation (c8-c10) and the normal rows (c12-c14), turned.
  auto turn_columns = [&](uint32_t first) {
    for (uint32_t c = 0; c < 3; ++c) {
      const float* v = &d.turn_values[first + 3 * c];
      for (int i = 0; i < 3; ++i) {
        const double turned = turn[i][0] * v[0] + turn[i][1] * v[1] + turn[i][2] * v[2];
        delta[first + 3 * c + i] = float(turned - v[i]);
      }
    }
  };
  turn_columns(kTurnWorldLane);
  if (!quaternion) turn_columns(kTurnNormalLane);
  if (quaternion) {
    // c43 * q(the turn in the part's own space).
    double r[3][3], q[4], c43[4], turned[4];
    local(false, r);
    QuaternionOf(r, q);
    for (int j = 0; j < 4; ++j) c43[j] = d.turn_values[kTurnQuaternionLane + j];
    QuaternionProduct(c43, q, turned);
    for (int j = 0; j < 4; ++j) delta[kTurnQuaternionLane + j] = float(turned[j] - c43[j]);
  }
  if (deform) {
    // The body's up in the tyre's own space after the turn: inverse(turn * W) * up =
    // inverse(W) * turn^-1 * W * (the up before: 0, c123.x, c123.y - its component along the
    // axle is not passed, and the turn about the axle hardly moves it), y and z normalized.
    double r[3][3];
    local(true, r);
    const double y = d.turn_values[kTurnDeformLane], z = d.turn_values[kTurnDeformLane + 1];
    const double ty = r[1][1] * y + r[1][2] * z, tz = r[2][1] * y + r[2][2] * z;
    const double l = std::sqrt(ty * ty + tz * tz);
    if (l > 1e-9) {
      delta[kTurnDeformLane] = float(ty / l - y);
      delta[kTurnDeformLane + 1] = float(tz / l - z);
    }
  }
  return true;
}

namespace {

bool SameTransforms(const DescribedDraw& a, const DescribedDraw& b) {
  return a.family == b.family && std::memcmp(&a.wvp, &b.wvp, sizeof(Mat4)) == 0 &&
         std::memcmp(&a.world, &b.world, sizeof(Mat4)) == 0;
}

// A World (rotation and scale, then translation; last row 0 0 0 1): 3x3 inverse and translation.
bool InvertAffine(const Mat4& in, Mat4* out) {
  const auto& m = in.m;
  const double det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
                     m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
                     m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
  if (std::abs(det) < 1e-12) return false;
  if (m[3][0] != 0.0 || m[3][1] != 0.0 || m[3][2] != 0.0 || m[3][3] != 1.0) {
    return Invert(in, out);
  }
  auto& r = out->m;
  r[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) / det;
  r[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) / det;
  r[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) / det;
  r[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) / det;
  r[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) / det;
  r[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) / det;
  r[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) / det;
  r[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) / det;
  r[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) / det;
  for (int i = 0; i < 3; ++i) {
    r[i][3] = -(r[i][0] * m[0][3] + r[i][1] * m[1][3] + r[i][2] * m[2][3]);
  }
  r[3][0] = r[3][1] = r[3][2] = 0.0;
  r[3][3] = 1.0;
  return true;
}

// A view-projection without perspective (row 3 = 0 0 0 1): a shadow map's.
bool IsOrthographic(const Mat4& vp) {
  const double* r3 = vp.m[3];
  if (std::abs(r3[0]) > 1e-9 || std::abs(r3[1]) > 1e-9 || std::abs(r3[2]) > 1e-9 ||
      std::abs(r3[3] - 1.0) > 1e-6) {
    return false;
  }
  return Dot3(vp.m[0], vp.m[0]) > 1e-18 && Dot3(vp.m[1], vp.m[1]) > 1e-18;
}

// A cube map face's projection: 90 degrees both ways, centred.
bool IsCubeFace(const Mat4& projection) {
  const auto& p = projection.m;
  return std::abs(p[0][0] - 1.0) < 0.02 && std::abs(p[1][1] - 1.0) < 0.02 &&
         std::abs(p[0][2]) < 0.02 && std::abs(p[1][2]) < 0.02;
}

// A frame's views: the view-projections its car and track draws use, the main one first.
struct View {
  ViewKind kind = ViewKind::kMain;
  Mat4 vp;
  bool perspective = false;
  Camera camera;  // perspective
  uint32_t depth_base = 0;
  bool has_depth = false;
  uint32_t draws = 0;
  uint32_t area = 0;  // its draws' largest viewport, guest pixels (0: not known)
};

struct FrameViews {
  bool valid = false;  // has a main view (views[0])
  std::vector<View> views;
};

FrameViews FindViews(const std::vector<DescribedDraw>& draws) {
  FrameViews f;
  struct Cluster {
    Mat4 vp;
    uint32_t count = 0;
    // Depth-tested draws by depth buffer (a few buffers a view: a list; which wins below does not
    // depend on their order).
    std::vector<std::pair<uint32_t, uint32_t>> depths;
    uint32_t area = 0;  // its draws' largest viewport
    void CountDepth(uint32_t base) {
      for (auto& [b, count] : depths) {
        if (b == base) {
          ++count;
          return;
        }
      }
      depths.emplace_back(base, 1u);
    }
  };
  std::vector<Cluster> clusters;
  const DescribedDraw* last = nullptr;  // the last car / track draw: the same object's passes
  int last_found = -1;
  for (size_t i = 0; i < draws.size(); ++i) {
    const DescribedDraw& d = draws[i];
    if (d.family == DescribedDraw::kOther || d.screen_space) continue;
    if (last && SameTransforms(*last, d)) {
      if (last_found >= 0) {
        ++clusters[last_found].count;
        if (d.depth_test) clusters[last_found].CountDepth(d.depth_base);
        clusters[last_found].area = std::max(clusters[last_found].area, d.viewport_area);
      }
      continue;
    }
    last = &d;
    last_found = -1;
    Mat4 inverse_world;
    if (!InvertAffine(d.world, &inverse_world)) continue;
    const Mat4 vp = d.wvp * inverse_world;
    int found = -1;
    for (size_t c = 0; c < clusters.size() && found < 0; ++c) {
      if (Close(clusters[c].vp, vp)) found = int(c);
    }
    if (found < 0 && clusters.size() < 64) {
      clusters.push_back({vp, 0, {}});
      found = int(clusters.size() - 1);
    }
    if (found >= 0) {
      ++clusters[found].count;
      if (d.depth_test) clusters[found].CountDepth(d.depth_base);
      clusters[found].area = std::max(clusters[found].area, d.viewport_area);
    }
    last_found = found;
  }
  // Each cluster as a view: perspective (decomposed) or orthographic; others are none.
  std::vector<View> views(clusters.size());
  std::vector<bool> usable(clusters.size(), false);
  for (size_t c = 0; c < clusters.size(); ++c) {
    View& v = views[c];
    v.vp = clusters[c].vp;
    v.draws = clusters[c].count;
    v.area = clusters[c].area;
    uint32_t most = 0;
    for (const auto& [base, count] : clusters[c].depths) {
      if (count > most || (count == most && base < v.depth_base)) {
        most = count;
        v.depth_base = base;
        v.has_depth = true;
      }
    }
    if (Decompose(v.vp, &v.camera)) {
      v.perspective = true;
      v.kind = IsCubeFace(v.camera.projection) ? ViewKind::kReflection : ViewKind::kMirror;
      usable[c] = true;
    } else if (IsOrthographic(v.vp)) {
      v.kind = ViewKind::kShadow;
      usable[c] = true;
    }
  }
  // The main view: the largest perspective cluster on the depth buffer whose views cover the most
  // of the screen (their largest viewport), and of those the one most perspective draws use. Not
  // the draws alone: the rear-view mirror of the bumper and hood cameras, a narrow view back down
  // the field, outnumbers the main pass when many cars follow (976 draws to the main
  // pass's 273, 2nd of 12 at the Bernese Alps; its 384x128 target against the screen's 1280x720) -
  // the upscaler then took the mirror's camera and objects for the scene's motion (DLSS's history
  // reprojected wrongly, a pixelated race).
  struct DepthUse {
    uint32_t draws = 0, area = 0;
  };
  std::unordered_map<uint32_t, DepthUse> perspective_use;  // by depth buffer (~0u: none)
  for (const View& v : views) {
    if (v.perspective && v.kind != ViewKind::kReflection) {
      DepthUse& use = perspective_use[v.has_depth ? v.depth_base : ~0u];
      use.draws += v.draws;
      use.area = std::max(use.area, v.area);
    }
  }
  // FM4_DEBUG_MAIN_VIEW_BY_DRAWS=1: by the draws alone, as before (comparisons).
  static const bool by_draws = FM4_TEST_ENV("FM4_DEBUG_MAIN_VIEW_BY_DRAWS") != nullptr;
  uint32_t main_depth = ~0u;
  DepthUse most;
  for (auto [base, use] : perspective_use) {
    if (by_draws) use.area = 0;
    const bool larger = use.area > most.area ||
                        (use.area == most.area && (use.draws > most.draws ||
                                                   (use.draws == most.draws && base < main_depth)));
    if (larger) {
      most = use;
      main_depth = base;
    }
  }
  int best = -1;
  for (size_t c = 0; c < views.size(); ++c) {
    const View& v = views[c];
    if (!v.perspective || v.kind == ViewKind::kReflection ||
        (v.has_depth ? v.depth_base : ~0u) != main_depth) {
      continue;
    }
    if (best < 0 || v.draws > views[best].draws) best = int(c);
  }
  if (best < 0) return f;
  f.valid = true;
  // Other perspective views on the main depth buffer (the same camera with another depth range)
  // are the main pass's too.
  for (View& v : views) {
    if (v.kind == ViewKind::kMirror && (v.has_depth ? v.depth_base : ~0u) == main_depth) {
      v.kind = ViewKind::kMain;
    }
  }
  views[best].kind = ViewKind::kMain;
  f.views.push_back(views[best]);
  for (size_t c = 0; c < views.size() && f.views.size() < 127; ++c) {
    if (int(c) == best || !usable[c]) continue;
    f.views.push_back(views[c]);
  }
  return f;
}

}  // namespace

bool MainViewProjection(const std::vector<DescribedDraw>& draws, Mat4* vp, uint32_t* depth_base,
                        double lens[3]) {
  const FrameViews f = FindViews(draws);
  if (!f.valid) return false;
  const View& main = f.views[0];
  *vp = main.vp;
  if (depth_base) *depth_base = main.has_depth ? main.depth_base : ~0u;
  if (lens) {
    // P = [[sx,0,cx,0],[0,sy,cy,0],[0,0,a,b],[0,0,s,0]] (Decompose; s > 0, the view's distance
    // d forward): NDC y = sy / s * y / d, NDC depth (a * d + b) / (s * d) - 0 at the near plane,
    // 1 at the far one.
    const Mat4& p = main.camera.projection;
    const double a = p.m[2][2], b = p.m[2][3], s = p.m[3][2];
    lens[0] = p.m[1][1] != 0 ? 2.0 * std::atan(s / std::abs(p.m[1][1])) : 1.0;
    lens[1] = a != 0 ? -b / a : 0.1;
    lens[2] = s - a != 0 ? b / (s - a) : 5000.0;
  }
  return true;
}

bool MainViewProjectionOfMost(const std::vector<DescribedDraw>& draws, Mat4* vp, uint32_t* depth_base) {
  const FrameViews f = FindViews(draws);
  if (!f.valid) return false;
  const View& main = f.views[0];
  *vp = main.vp;
  if (depth_base) *depth_base = main.has_depth ? main.depth_base : ~0u;
  if (!main.has_depth) return true;
  // The main view's depth-tested draws by their depth row's relation to the w row (clip z = k * clip w
  // + offset: the projection's depth range, the near plane), the most drawn with wins.
  struct Range {
    Mat4 vp;
    uint32_t draws = 0;
  };
  std::unordered_map<uint64_t, Range> ranges;
  const DescribedDraw* last = nullptr;
  uint64_t last_key = 0;
  bool last_counted = false;
  for (const DescribedDraw& d : draws) {
    if (d.family == DescribedDraw::kOther || d.screen_space || !d.depth_test || d.depth_base != main.depth_base) continue;
    if (last && SameTransforms(*last, d)) {
      if (last_counted) ++ranges[last_key].draws;
      continue;
    }
    last = &d;
    last_counted = false;
    Mat4 inverse_world;
    if (!InvertAffine(d.world, &inverse_world)) continue;
    const Mat4 v = d.wvp * inverse_world;
    if (!Close(v, main.vp)) continue;
    const double* z = v.m[2];
    const double* w = v.m[3];
    const double ww = Dot3(w, w);
    if (!(ww > 1e-18)) continue;
    const double k = Dot3(z, w) / ww, offset = z[3] - k * w[3];
    last_key = uint64_t(int64_t(std::llround(k * 1e4))) * 0x9E3779B97F4A7C15ull ^ uint64_t(int64_t(std::llround(offset * 1e3)));
    Range& r = ranges[last_key];
    if (!r.draws) r.vp = v;
    ++r.draws;
    last_counted = true;
  }
  uint32_t most = 0;
  uint64_t best = 0;
  for (const auto& [key, r] : ranges) {
    if (r.draws > most || (r.draws == most && key < best)) {
      most = r.draws;
      best = key;
      *vp = r.vp;
    }
  }
  return true;
}

bool MainCamera(const std::vector<DescribedDraw>& draws, double eye[3], double forward[3]) {
  const FrameViews f = FindViews(draws);
  if (!f.valid || !f.views[0].perspective) return false;
  const Camera& c = f.views[0].camera;
  for (int i = 0; i < 3; ++i) {
    eye[i] = c.eye[i];
    forward[i] = c.rotation[2][i];
  }
  return true;
}

bool ReflectionCentre(const std::vector<DescribedDraw>& draws, double centre[3]) {
  const FrameViews f = FindViews(draws);
  for (const View& v : f.views) {
    if (v.kind != ViewKind::kReflection || !v.perspective) continue;
    for (int i = 0; i < 3; ++i) centre[i] = v.camera.eye[i];
    return true;
  }
  return false;
}

std::string DescribeViews(const std::vector<DescribedDraw>& draws) {
  const FrameViews f = FindViews(draws);
  if (!f.valid) return "no main view\n";
  static constexpr const char* kKinds[] = {"main", "mirror", "reflection", "shadow"};
  std::string out;
  char line[256];
  for (size_t v = 0; v < f.views.size(); ++v) {
    const View& view = f.views[v];
    const Camera& c = view.camera;
    std::snprintf(line, sizeof(line),
                  "view %zu: %s, %u draws, viewport %u pixels, depth %s%u; eye (%.2f %.2f %.2f) "
                  "forward (%.3f %.3f %.3f), sy %.3f\n",
                  v, kKinds[int(view.kind)], view.draws, view.area, view.has_depth ? "" : "none ",
                  view.depth_base, c.eye[0], c.eye[1], c.eye[2], c.rotation[2][0],
                  c.rotation[2][1], c.rotation[2][2], view.perspective ? c.projection.m[1][1] : 0.0);
    out += line;
  }
  return out;
}

TurnShading TurnShadingOf(uint64_t vertex_shader) {
  switch (vertex_shader) {
    case 0xBBD01C26B1C45733ull:
    case 0xC00542278E7CCC25ull:
    case 0x918AF0171F6F6F4Aull:
      return TurnShading::kWorldNormal;
    case 0x7B69DF9819BBA422ull:
      return TurnShading::kWorldQuaternion;
    case 0x6F4E8AB8EBF295C1ull:
    case 0x8317040277B5F496ull:
      return TurnShading::kWorldNormalDeform;
    default:
      return TurnShading::kNone;
  }
}

bool WheelBlurVertexShader(uint64_t vertex_shader) {
  // BBD0... draws a car's rims at LOD0 (frame 18923 draws 490 / 495 / ..., 5,380 indices a rim;
  // frame 9998, the 458 close to a TV camera, 5,645), C005... at the lower levels of detail (frame
  // 7001, the Amalfi benchmark replay: every rim of its 8 cars, the followed 458's 2,867 indices;
  // 24 of the 30 captures with spokes have only these). FM4 gives an opponent LOD1 at best in a race
  // and LOD0 only to the car the camera is on, near it (CAR DETAIL PLAYER
  // MAX keeps it for the player's car in a race): with BBD0 alone REAL WHEELS blurred the player's
  // own rims in a race, but no rim of the benchmark's chase-camera replay, whose spokes - kept by
  // the game hook's b = 0 - were drawn sharp, strobing and flickering with an upscaler.
  // Both read their World and normal rows alike (TurnShadingOf: kWorldNormal).
  return vertex_shader == 0xBBD01C26B1C45733ull || vertex_shader == 0xC00542278E7CCC25ull;
}

bool WheelBlurPixelShader(uint64_t pixel_shader) {
  // Frame 18923 draws 490 / 495 / ..., frame 9998 draws 654 / 660 / ... (the spokes) and 651 /
  // 657 / ... (the small part): both are opaque with the 3D rim
  // kept (alpha (1 - c40.x) * c57.x).
  return pixel_shader == 0x36DFBBD4669AF5E9ull || pixel_shader == 0xF8CDBAFAD23FD784ull;
}

// The ground shadow's draws (draw_transforms.h). Evidence: frame 7049 of the Amalfi benchmark
// replay (and 12939): per car 0A18 (stencil write 128 where the box is in
// front of the scene's depth), A185 (the blob, stencil EQUAL 128 under mask 254), the flattened parts
// with pixel shader 248C (stencil 128); leaving out draws 1608-1733 takes the dark footprint from
// under every car (fpk render --chain, FPK_SKIP).
bool GroundShadowDraw(const DescribedDraw& d) {
  constexpr uint64_t kBox = 0x0A182E9DA8E45F73ull;
  constexpr uint64_t kBlob = 0xA18507753B3C6731ull;
  constexpr uint64_t kBufferBox = 0x16F25D856B5CA825ull;
  constexpr uint64_t kPixel = 0x248CBDF02EEBD66Full;
  return d.vertex_shader == kBox || d.vertex_shader == kBlob || d.vertex_shader == kBufferBox ||
         (d.pixel_shader == kPixel && d.family == DescribedDraw::kCar);
}

bool SameSideWheel(const Mat4& a, const Mat4& b) {
  double ax[3] = {a.m[0][0], a.m[1][0], a.m[2][0]}, bx[3] = {b.m[0][0], b.m[1][0], b.m[2][0]};
  if (!Normalize(ax) || !Normalize(bx)) return false;
  return Dot3(ax, bx) > 0.5;
}

bool WheelSpin(const Mat4& before, const Mat4& now, double axis[3], double* angle) {
  return RollingTurn(before, now, axis, angle);
}

bool TurnedCopy(const DescribedDraw& d, const double axis[3], double angle, DrawCorrection* out) {
  *out = DrawCorrection{};
  if (d.family == DescribedDraw::kOther) return false;
  double turn[3][3];
  AxisAngle(axis, angle, turn);
  // The World turned about its origin: clip' = vp * (turn * World) * wvp^-1 * clip, the
  // view-projection being wvp * World^-1 (the camera as the frame has it).
  Mat4 turned = d.world;
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) {
      turned.m[i][j] = turn[i][0] * d.world.m[0][j] + turn[i][1] * d.world.m[1][j] +
                       turn[i][2] * d.world.m[2][j];
    }
  }
  Mat4 inverse_wvp, inverse_world;
  if (!Invert(d.wvp, &inverse_wvp) || !InvertAffine(d.world, &inverse_world)) return false;
  const Mat4 c = d.wvp * inverse_world * turned * inverse_wvp;
  for (int i = 0; i < 4; ++i) {
    for (int j = 0; j < 4; ++j) out->m[i][j] = float(c.m[i][j]);
  }
  // The shading turns with it; the eye (the camera's) is not moved.
  return TurnLaneDeltas(d, turn, out->lane_delta);
}

DescribedDraw DescribeDraw(const uint32_t* constants, const uint64_t used[4], bool dynamic) {
  DescribedDraw d;
  // The turn lanes (absolutely addressed reads only, as the translator's delta lanes).
  for (uint32_t i = 0; i < kTurnLaneCount && !dynamic; ++i) {
    if (!Used(used, kTurnLanes[i].constant, 1)) continue;
    d.turn_reads |= 1u << i;
    d.turn_values[i] = float(Constant(constants, kTurnLanes[i].constant, kTurnLanes[i].component));
  }
  // FNV-1a over the 16 dwords of 4 registers.
  auto key = [constants](uint32_t first) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < 16; ++i) {
      h ^= constants[first * 4 + i];
      h *= 0x100000001B3ull;
    }
    return h | 1;  // never 0
  };
  // A dynamically indexing shader (the driver's bone palette) may read any register: its c0-c3
  // and c128-c131 are what the guest set last, which for the driver is the car's WorldViewProj.
  if (dynamic || Used(used, 0, 4)) d.transform_key[0] = key(0);
  if (dynamic || Used(used, 128, 4)) d.transform_key[1] = key(128);
  if (dynamic) {
    // The family's registers may be stale (what the guest set last). The driver's skinned meshes
    // (their bone palette indexed dynamically) set the car family's own: c0-c3 their
    // WorldViewProj, c8-c11 a rigid World - an object of its own, moved with that World (race
    // start dump frame 2432, draws 1155-1160, the World 0.4 m from the car's); its bones stay as
    // drawn. Its command buffer is not the same from frame to frame, so it moves with the nearest
    // matched object (its car; SceneUpscale::DrawMotion). Stale registers would be the last
    // object's, whose motion they then get.
    if (RigidRows(constants, 8)) {
      d.family = DescribedDraw::kCar;
      d.skinned = true;
      for (uint32_t i = 0; i < 4; ++i) {
        for (uint32_t j = 0; j < 4; ++j) {
          d.wvp.m[i][j] = Constant(constants, j, i);
          d.world.m[i][j] = Constant(constants, 8 + j, i);
        }
      }
    }
    return d;
  }
  if (Used(used, 128, 4) && Used(used, 140, 3)) {
    // Track: column-vector rows.
    d.family = DescribedDraw::kTrack;
    for (uint32_t i = 0; i < 4; ++i) {
      for (uint32_t j = 0; j < 4; ++j) d.wvp.m[i][j] = Constant(constants, 128 + i, j);
    }
    for (uint32_t i = 0; i < 3; ++i) {
      for (uint32_t j = 0; j < 4; ++j) d.world.m[i][j] = Constant(constants, 140 + i, j);
    }
    d.world.m[3][3] = 1.0;
  } else if (Used(used, 0, 4) && Used(used, 8, 4)) {
    // Car: rows of row-vector matrices, transposed.
    d.family = DescribedDraw::kCar;
    for (uint32_t i = 0; i < 4; ++i) {
      for (uint32_t j = 0; j < 4; ++j) {
        d.wvp.m[i][j] = Constant(constants, j, i);
        d.world.m[i][j] = Constant(constants, 8 + j, i);
      }
    }
  }
  return d;
}

}  // namespace renderer::exec
