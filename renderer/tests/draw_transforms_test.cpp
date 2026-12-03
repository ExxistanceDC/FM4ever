// Draw transforms (exec\draw_transforms.h): the main view, the draw descriptions and the
// real-wheel blur's turns, from known cameras and objects.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

#include <catch2/catch_test_macros.hpp>

#include "exec/draw_transforms.h"

using renderer::exec::DescribedDraw;
using renderer::exec::DrawCorrection;
using renderer::exec::Mat4;

namespace {

Mat4 Perspective(double fov_y_degrees, double aspect, double near_z, double far_z) {
  const double y = 1.0 / std::tan(fov_y_degrees * std::numbers::pi / 360.0);
  Mat4 p;
  p.m[0][0] = y / aspect;
  p.m[1][1] = y;
  p.m[2][2] = far_z / (near_z - far_z);
  p.m[2][3] = near_z * far_z / (near_z - far_z);
  p.m[3][2] = -1.0;  // right-handed: w = -z_view
  return p;
}

// A rigid pose: rotation about y by `yaw` degrees, then a translation.
Mat4 Pose(double yaw, double x, double y, double z) {
  const double a = yaw * std::numbers::pi / 180.0;
  Mat4 r = Mat4::Identity();
  r.m[0][0] = std::cos(a);
  r.m[0][2] = std::sin(a);
  r.m[2][0] = -std::sin(a);
  r.m[2][2] = std::cos(a);
  r.m[0][3] = x;
  r.m[1][3] = y;
  r.m[2][3] = z;
  return r;
}

Mat4 Inverse(const Mat4& m) {
  Mat4 r;
  REQUIRE(renderer::exec::Invert(m, &r));
  return r;
}

DescribedDraw Track(const Mat4& vp, const Mat4& world, uint32_t buffer) {
  DescribedDraw d;
  d.family = DescribedDraw::kTrack;
  d.wvp = vp * world;
  d.world = world;
  d.buffer = buffer;
  d.depth_test = true;
  d.depth_base = 1024;
  return d;
}

DescribedDraw On(DescribedDraw d, uint32_t depth_base) {
  d.depth_base = depth_base;
  return d;
}

// clip' = m * clip for a point given in the object's space (m: none, the identity).
void Apply(const DrawCorrection* c, const Mat4& wvp, const double point[4], double out[4]) {
  double clip[4];
  for (int i = 0; i < 4; ++i) {
    clip[i] = 0.0;
    for (int j = 0; j < 4; ++j) clip[i] += wvp.m[i][j] * point[j];
  }
  for (int i = 0; i < 4; ++i) {
    out[i] = 0.0;
    for (int j = 0; j < 4; ++j) out[i] += (c ? double(c->m[i][j]) : (i == j ? 1.0 : 0.0)) * clip[j];
  }
}

void RequireNdc(const double a[4], const double b[4], double tolerance) {
  for (int i = 0; i < 3; ++i) REQUIRE(std::abs(a[i] / a[3] - b[i] / b[3]) < tolerance);
}

// A bumper camera frame with the field behind: the rear-view mirror (depth 80, a
// 384x128 target) draws more objects than the main pass (depth 1024, the 1280x720 screen).
std::vector<DescribedDraw> BumperFrame(const Mat4& car, uint32_t mirror_cars) {
  const Mat4 p = Perspective(72, 16.0 / 9.0, 0.1, 1000);
  const Mat4 mirror_p = Perspective(15, 3.0, 0.1, 1000);
  const Mat4 bumper = Pose(0, 0, 0.5, -2.0), mirror_seat = Pose(180, 0, 0.6, -2.0);
  std::vector<DescribedDraw> frame;
  const Mat4 mirror_vp = mirror_p * Inverse(car * mirror_seat);
  for (uint32_t i = 0; i < mirror_cars; ++i) {
    DescribedDraw d = On(Track(mirror_vp, Pose(0, 1.0 * (i % 3), 0, 10 + 5.0 * i), 40 + i), 80);
    d.viewport_area = 384 * 128;
    frame.push_back(d);
  }
  const Mat4 vp = p * Inverse(car * bumper);
  for (uint32_t i = 0; i < 3; ++i) {
    DescribedDraw d = Track(vp, Pose(0, 3 + i, 0, -20 - i), 7 + i);
    d.viewport_area = 1280 * 720;
    frame.push_back(d);
  }
  return frame;
}

// A rotation about x by `degrees` (a wheel rolling along +z turns about +x), then a translation.
Mat4 Spin(double degrees, double x, double y, double z) {
  const double a = degrees * std::numbers::pi / 180.0;
  Mat4 r = Mat4::Identity();
  r.m[1][1] = std::cos(a);
  r.m[1][2] = -std::sin(a);
  r.m[2][1] = std::sin(a);
  r.m[2][2] = std::cos(a);
  r.m[0][3] = x;
  r.m[1][3] = y;
  r.m[2][3] = z;
  return r;
}

// A wheel draw of a shader TurnShadingOf knows: its turn lanes read, c8-c10 and c12-c14 the
// World's rotation columns (no scale: the normal rows equal them).
void ReadsTurnLanes(DescribedDraw* d, uint64_t vertex_shader) {
  d->vertex_shader = vertex_shader;
  for (uint32_t c = 0; c < 3; ++c) {
    for (uint32_t i = 0; i < 3; ++i) {
      d->turn_values[renderer::exec::kTurnWorldLane + 3 * c + i] = float(d->world.m[i][c]);
      d->turn_values[renderer::exec::kTurnNormalLane + 3 * c + i] = float(d->world.m[i][c]);
    }
  }
  d->turn_reads = (1u << 18) - 1;  // c8-c10, c12-c14 .xyz
}

}  // namespace

TEST_CASE("the main view is the one on the screen, not the mirror with more draws", "[transforms]") {
  // The bumper camera's mirror outnumbers the main pass: the upscaler's camera
  // and objects must still be the screen's.
  const Mat4 car = Pose(1, 0.05, 0, -1.4);
  const auto frame = BumperFrame(car, 8);
  Mat4 vp;
  uint32_t depth = 0;
  double lens[3] = {};
  REQUIRE(renderer::exec::MainViewProjection(frame, &vp, &depth, lens));
  REQUIRE(depth == 1024);
  const Mat4 expected = Perspective(72, 16.0 / 9.0, 0.1, 1000) * Inverse(car * Pose(0, 0, 0.5, -2.0));
  for (int i = 0; i < 4; ++i) {
    for (int j = 0; j < 4; ++j) REQUIRE(std::abs(vp.m[i][j] - expected.m[i][j]) < 1e-6);
  }
  REQUIRE(std::abs(lens[0] * 180.0 / std::numbers::pi - 72.0) < 1e-6);
  REQUIRE(std::abs(lens[1] - 0.1) < 1e-6);
  // Fewer mirror draws: the same.
  REQUIRE(renderer::exec::MainViewProjection(BumperFrame(car, 2), &vp, &depth));
  REQUIRE(depth == 1024);
  // No car or track draw: no main view.
  REQUIRE_FALSE(renderer::exec::MainViewProjection({}, &vp, &depth));
}

TEST_CASE("a skinned draw with a rigid World in c8-c11 is an object (the driver)", "[transforms]") {
  std::vector<uint32_t> constants(256 * 4, 0);
  auto set = [&](uint32_t c, float x, float y, float z, float w) {
    const float v[4] = {x, y, z, w};
    for (int j = 0; j < 4; ++j) std::memcpy(&constants[c * 4 + j], &v[j], 4);
  };
  // c8-c11: the columns of a World turned 90 degrees about y, at (24, -7, 10).
  set(8, 0, 0, -1, 0);
  set(9, 0, 1, 0, 0);
  set(10, 1, 0, 0, 0);
  set(11, 24, -7, 10, 1);
  const uint64_t used[4] = {};
  auto d = renderer::exec::DescribeDraw(constants.data(), used, true);
  REQUIRE(d.family == DescribedDraw::kCar);
  REQUIRE(d.skinned);
  REQUIRE(d.transform_key[0] != 0);
  REQUIRE(std::abs(d.world.m[0][3] - 24.0) < 1e-6);
  REQUIRE(std::abs(d.world.m[2][0] + 1.0) < 1e-6);
  // Not a rotation there (bone data, a scaled matrix): left alone.
  set(9, 0, 2, 0, 0);
  d = renderer::exec::DescribeDraw(constants.data(), used, true);
  REQUIRE(d.family == DescribedDraw::kOther);
}

TEST_CASE("a turned part's World quaternion turns as the game's own (frame 9998)", "[transforms]") {
  // Draws 682 (a tyre, its World not spun) and 686 (a part of the same wheel, spun) of frame 9998,
  // vertex shader 7B69DF9819BBA422: c8-c10 (a mirrored World) and c43.
  const double a_cols[3][3] = {{0.152196, -0.0163828, -0.98824},
                               {-0.126862, 0.991307, -0.0359716},
                               {-0.980201, -0.130839, -0.148787}};
  const double b_cols[3][3] = {{0.152196, -0.0163828, -0.98824},
                               {0.425318, -0.901611, 0.0804487},
                               {0.892291, 0.432542, 0.130251}};
  const float qa[4] = {0.57424f, -0.485469f, -0.433871f, 0.496349f};
  const float qb[4] = {-0.399816f, 0.352084f, -0.547712f, 0.645211f};
  DescribedDraw d;
  d.family = DescribedDraw::kCar;
  d.vertex_shader = 0x7B69DF9819BBA422ull;
  d.world = Mat4::Identity();
  for (int c = 0; c < 3; ++c) {
    for (int i = 0; i < 3; ++i) {
      d.world.m[i][c] = a_cols[c][i];
      d.turn_values[renderer::exec::kTurnWorldLane + 3 * c + i] = float(a_cols[c][i]);
    }
  }
  for (int j = 0; j < 4; ++j) d.turn_values[renderer::exec::kTurnQuaternionLane + j] = qa[j];
  d.turn_reads = ((1u << 9) - 1) | (0xFu << renderer::exec::kTurnQuaternionLane);
  // The world-space turn taking 682's World to 686's: B * inverse(A) (A orthogonal up to a mirror).
  Mat4 a_world = Mat4::Identity(), b_world = Mat4::Identity();
  for (int c = 0; c < 3; ++c) {
    for (int i = 0; i < 3; ++i) {
      a_world.m[i][c] = a_cols[c][i];
      b_world.m[i][c] = b_cols[c][i];
    }
  }
  const Mat4 t = b_world * Inverse(a_world);
  double turn[3][3];
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) turn[i][j] = t.m[i][j];
  }
  float delta[renderer::exec::kTurnLaneCount];
  REQUIRE(renderer::exec::TurnLaneDeltas(d, turn, delta));
  // c43 then is 686's (the game's own for that World), up to the quaternion's sign.
  double same = 0.0, opposite = 0.0;
  for (int j = 0; j < 4; ++j) {
    const double q = qa[j] + delta[renderer::exec::kTurnQuaternionLane + j];
    same += (q - qb[j]) * (q - qb[j]);
    opposite += (q + qb[j]) * (q + qb[j]);
  }
  REQUIRE(std::min(same, opposite) < 1e-7);
  for (int c = 0; c < 3; ++c) {
    for (int i = 0; i < 3; ++i) {
      const float turned = float(a_cols[c][i]) + delta[renderer::exec::kTurnWorldLane + 3 * c + i];
      REQUIRE(std::abs(turned - b_cols[c][i]) < 1e-4);
    }
  }
  // A shader not known: nothing.
  d.vertex_shader = 0xE803527E29EC0BD8ull;
  REQUIRE_FALSE(renderer::exec::TurnLaneDeltas(d, turn, delta));
}

TEST_CASE("a turned tyre keeps its contact patch at the bottom (frame 9998)", "[transforms]") {
  // Draw 674 of frame 9998 (vertex shader 6F4E8AB8EBF295C1): a tyre's World (scaled along its
  // axle) and c123, the car body's up (its World's c9) in the tyre's own space, y and z.
  const double cols[3][3] = {{0.0365988, -0.0039396, -0.237643},
                             {0.425318, -0.901611, 0.0804487},
                             {0.892291, 0.432542, 0.130251}};
  const double body_up[3] = {-0.127671, 0.991397, -0.0301657};
  DescribedDraw d;
  d.family = DescribedDraw::kCar;
  d.vertex_shader = 0x6F4E8AB8EBF295C1ull;
  d.world = Mat4::Identity();
  for (int c = 0; c < 3; ++c) {
    for (int i = 0; i < 3; ++i) {
      d.world.m[i][c] = cols[c][i];
      d.turn_values[renderer::exec::kTurnWorldLane + 3 * c + i] = float(cols[c][i]);
      d.turn_values[renderer::exec::kTurnNormalLane + 3 * c + i] = float(cols[c][i]);
    }
  }
  d.turn_values[renderer::exec::kTurnDeformLane] = -0.950452f;
  d.turn_values[renderer::exec::kTurnDeformLane + 1] = 0.310872f;
  d.turn_reads = ((1u << 18) - 1) | (3u << renderer::exec::kTurnDeformLane);
  // Turned 40 degrees about its axle (the World's first column).
  double axle[3], l = 0.0;
  for (int i = 0; i < 3; ++i) l += cols[0][i] * cols[0][i];
  for (int i = 0; i < 3; ++i) axle[i] = cols[0][i] / std::sqrt(l);
  const double a = 40.0 * std::numbers::pi / 180.0, c = std::cos(a), s = std::sin(a);
  double turn[3][3];
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) turn[i][j] = (i == j ? c : 0.0) + (1.0 - c) * axle[i] * axle[j];
  }
  turn[0][1] -= s * axle[2], turn[0][2] += s * axle[1], turn[1][0] += s * axle[2];
  turn[1][2] -= s * axle[0], turn[2][0] -= s * axle[1], turn[2][1] += s * axle[0];
  float delta[renderer::exec::kTurnLaneCount];
  REQUIRE(renderer::exec::TurnLaneDeltas(d, turn, delta));
  // The body's up in the turned tyre's space, as the game would pass it for that World.
  Mat4 turned;
  turned.m[3][3] = 1.0;
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) {
      for (int k = 0; k < 3; ++k) turned.m[i][j] += turn[i][k] * d.world.m[k][j];
    }
  }
  const Mat4 inverse = Inverse(turned);
  double up[3] = {};
  for (int i = 0; i < 3; ++i) {
    for (int k = 0; k < 3; ++k) up[i] += inverse.m[i][k] * body_up[k];
  }
  const double yz = std::sqrt(up[1] * up[1] + up[2] * up[2]);
  // (What c123 is: the frame's World gives the frame's c123.)
  const Mat4 frame_inverse = Inverse(d.world);
  double up0[3] = {};
  for (int i = 0; i < 3; ++i) {
    for (int k = 0; k < 3; ++k) up0[i] += frame_inverse.m[i][k] * body_up[k];
  }
  const double yz0 = std::sqrt(up0[1] * up0[1] + up0[2] * up0[2]);
  REQUIRE(std::abs(up0[1] / yz0 + 0.950452) < 1e-4);
  REQUIRE(std::abs(up0[2] / yz0 - 0.310872) < 1e-4);
  REQUIRE(std::abs(-0.950452 + delta[renderer::exec::kTurnDeformLane] - up[1] / yz) < 1e-4);
  REQUIRE(std::abs(0.310872 + delta[renderer::exec::kTurnDeformLane + 1] - up[2] / yz) < 1e-4);
}

// The real-wheel blur.

TEST_CASE("a rolling wheel's spin is found from two frames", "[transforms]") {
  const double turn = 1.2 / 0.33;  // radians: 1.2 m on a 0.33 m tyre
  const Mat4 a = Spin(0, 0, 0.33, 0), b = Spin(turn * 180.0 / std::numbers::pi, 0, 0.33, 1.2);
  double axis[3], angle = 0.0;
  REQUIRE(renderer::exec::WheelSpin(a, b, axis, &angle));
  REQUIRE(std::abs(axis[0] - 1.0) < 1e-9);  // up x its move: the axle, +x
  REQUIRE(std::abs(axis[1]) < 1e-9);
  REQUIRE(std::abs(axis[2]) < 1e-9);
  REQUIRE(std::abs(angle - turn) < 1e-6);  // the whole turns the distance asks for, not -152 degrees
  // Standing still: no spin, and no axle along a roll axis that is not there.
  REQUIRE_FALSE(renderer::exec::WheelSpin(a, a, axis, &angle));
  // A wheel on the other side of the car has its axle the other way.
  Mat4 mirrored = b;
  mirrored.m[0][0] = -1.0;
  REQUIRE(renderer::exec::SameSideWheel(a, b));
  REQUIRE_FALSE(renderer::exec::SameSideWheel(a, mirrored));
}

TEST_CASE("a wheel turning on a curve spins about its own axle between frames", "[transforms]") {
  // 2 m a frame, the axle swinging 10 degrees (yaw and steering) and pointing a few degrees off the
  // motion (the slip): the spin is about the axle, not about up x the motion (the blur's
  // copies wobbled out of the rim's plane, a flicker in turns).
  const double spin_b = 330.0, yaw_b = 10.0;  // degrees; 2 m on a 0.33 m tyre is 347
  auto pose = [&](double t) { return Pose(yaw_b * t, 0.2 * t, 0.33, 1.99 * t) * Spin(spin_b * t, 0, 0, 0); };
  double axis[3], angle = 0.0;
  REQUIRE(renderer::exec::WheelSpin(pose(0.0), pose(1.0), axis, &angle));
  const double yaw = yaw_b * std::numbers::pi / 180.0;
  REQUIRE(std::abs(axis[0] - std::cos(yaw)) < 1e-9);  // b's axle
  REQUIRE(std::abs(axis[2] + std::sin(yaw)) < 1e-9);
  REQUIRE(std::abs(angle - spin_b * std::numbers::pi / 180.0) < 1e-6);
}

TEST_CASE("a copy of a wheel is turned about its axle and shaded turned", "[transforms]") {
  const Mat4 p = Perspective(62, 16.0 / 9.0, 0.1, 1000);
  const Mat4 cam = Pose(90, 6, 0.5, 0.6);
  const Mat4 vp = p * Inverse(cam);
  DescribedDraw d = Track(vp, Spin(40, 0, 0.33, 1.2), 5);
  ReadsTurnLanes(&d, 0xBBD01C26B1C45733ull);
  const double axis[3] = {1.0, 0.0, 0.0};
  const double back = -25.0 * std::numbers::pi / 180.0;
  DrawCorrection c;
  REQUIRE(renderer::exec::TurnedCopy(d, axis, back, &c));
  // A rim point goes where the wheel turned 25 degrees back has it, at the frame's position.
  const double rim[4] = {0.1, 0.3, 0.0, 1.0};
  double corrected[4], expected[4];
  Apply(&c, d.wvp, rim, corrected);
  Apply(nullptr, vp * Spin(15, 0, 0.33, 1.2), rim, expected);
  RequireNdc(corrected, expected, 1e-4);
  // The shader sees the World's columns and the normal rows of that turned wheel.
  const Mat4 turned = Spin(15, 0, 0.33, 1.2);
  for (uint32_t lane = 0; lane < 18; ++lane) {
    const uint32_t column = (lane % 9) / 3, row = lane % 3;
    REQUIRE(std::abs(d.turn_values[lane] + c.lane_delta[lane] - turned.m[row][column]) < 1e-4);
  }
  // A shader the turn lanes do not cover is not blurred; neither is a draw that is no object's.
  d.vertex_shader = 0xE803527E29EC0BD8ull;
  REQUIRE_FALSE(renderer::exec::TurnedCopy(d, axis, back, &c));
  d.family = DescribedDraw::kOther;
  d.vertex_shader = 0xBBD01C26B1C45733ull;
  REQUIRE_FALSE(renderer::exec::TurnedCopy(d, axis, back, &c));
}

TEST_CASE("the real-wheel blur takes the rims of every level of detail", "[transforms]") {
  // LOD0's rims and the lower levels' (an opponent in a race, every car of the benchmark's replay).
  REQUIRE(renderer::exec::WheelBlurVertexShader(0xBBD01C26B1C45733ull));
  REQUIRE(renderer::exec::WheelBlurVertexShader(0xC00542278E7CCC25ull));
  REQUIRE_FALSE(renderer::exec::WheelBlurVertexShader(0x8317040277B5F496ull));  // a tyre
  REQUIRE(renderer::exec::WheelBlurPixelShader(0x36DFBBD4669AF5E9ull));
  REQUIRE_FALSE(renderer::exec::WheelBlurPixelShader(0x75B334519A1568F6ull));  // the barrel
  // A lower level's copy turns and is shaded turned as LOD0's does.
  const Mat4 p = Perspective(62, 16.0 / 9.0, 0.1, 1000);
  const Mat4 vp = p * Inverse(Pose(90, 6, 0.5, 0.6));
  DescribedDraw d = Track(vp, Spin(40, 0, 0.33, 1.2), 5);
  ReadsTurnLanes(&d, 0xC00542278E7CCC25ull);
  const double axis[3] = {1.0, 0.0, 0.0};
  DrawCorrection c;
  REQUIRE(renderer::exec::TurnedCopy(d, axis, -25.0 * std::numbers::pi / 180.0, &c));
}

TEST_CASE("the shadows under the cars get no motion of their own", "[transforms]") {
  DescribedDraw d;
  d.vertex_shader = 0x0A182E9DA8E45F73ull;  // the stencil box
  REQUIRE(renderer::exec::GroundShadowDraw(d));
  d.vertex_shader = 0xCC292E3F829D24CCull;  // a flattened part: the pixel shader tells
  d.pixel_shader = 0x248CBDF02EEBD66Full;
  d.family = DescribedDraw::kCar;
  REQUIRE(renderer::exec::GroundShadowDraw(d));
  d.family = DescribedDraw::kOther;
  REQUIRE_FALSE(renderer::exec::GroundShadowDraw(d));
}
