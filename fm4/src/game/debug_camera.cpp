// Debug camera override: puts the main 3D view's camera at an exact place, whatever
// scene is showing (the dealership's showroom, Autovista, the garage), so a render can be matched
// to a reference photo. Author tooling: off by default, so the base game is unchanged.
//
// How the game's camera reaches the screen is in game\panorama.cpp: the camera manager of a view
// keeps the world-to-view matrix (+0xC0), the eye, forward, up and vertical FOV, and the per-view
// camera sync (sub_822CA758) pushes them to the render side. This puts its own values into the
// manager right before the sync, as a panorama face does.
//
// fm4_debug_camera (or the first line of the file fm4_debug_camera_file, re-read twice a second):
//   [car:]ex,ey,ez,tx,ty,tz,fov_deg[,roll_deg[,steer_deg]]
// the eye, the point looked at, the vertical field of view and the roll about the view axis (and,
// optionally, the front wheels' steering as fm4_debug_steer_deg, which it then overrides). With
// the "car:" prefix the points are in the followed car's frame (metres from its box centre: x to
// the car's right, y up, z forward), so an angle stays put when the car stands elsewhere; without
// it they are world metres.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "exec/hud.h"
#include "app/dev_tools.h"
#include "game/debug_camera.h"
#include "game/extreme_camera.h"



#include "game/loop_rate.h"

FM4_DEV_CVAR_STRING(fm4_debug_camera, "", "FM4",
                    "Test aid: puts the main 3D view's camera at '[car:]ex,ey,ez,tx,ty,"
                    "tz,fov_deg[,roll_deg]' - the eye, the point looked at, the vertical field of "
                    "view and the roll. With car: the points are metres in the followed car's "
                    "frame (x right, y up, z forward, from its box centre), else world metres. "
                    "Empty = the game's camera");
FM4_DEV_CVAR_STRING(fm4_debug_camera_file, "", "FM4",
                    "Test aid: a file whose first line is a fm4_debug_camera value, "
                    "re-read twice a second (used when fm4_debug_camera is empty)");
FM4_DEV_CVAR_BOOL(fm4_debug_hide_ui, false, "FM4",
                  "Test aid: the native renderer draws none of the game's UI / HUD draws "
                  "(menu panels, tutorial bars, text), leaving the 3D scene alone for a "
                  "clean capture");
FM4_DEV_CVAR_BOOL(fm4_debug_camera_log, false, "FM4",
                  "Test aid: log the main view's camera (and the followed car's box) "
                  "about once a second");
FM4_DEV_CVAR_STRING(fm4_debug_draw_only_vertices, "", "FM4",
                    "Test aid: the native renderer draws only the model parts whose vertex "
                    "pool holds one of these vertex counts ('101824,12641' = the 458 "
                    "Italia Autovista model's engine and engine bay; carbin.py info --parts "
                    "lists a model's parts with their counts), so a part shows alone on the "
                    "scene's clear: every other indexed draw (the body, the room, the UI) is "
                    "skipped. Empty = off");
FM4_DEV_CVAR_BOOL(fm4_debug_draw_only_black, false, "FM4",
                  "Test aid: with fm4_debug_draw_only_vertices, the scene's clears are "
                  "black. The game's auto exposure then adapts to the dark frame within "
                  "seconds and blows out: for an image on black, dump a frame without "
                  "it (fm4_renderer_dump_frame) and replay it with fpk render (FPK_DRAW_ONLY)");
FM4_DEV_CVAR_STRING(fm4_debug_steer_deg, "", "FM4",
                    "Test aid: set the front road wheels of every drawn car to this steering "
                    "angle in degrees (absolute: 0 = straight), positive = to the car's right "
                    "(their tyre transforms; meant for Autovista stills). Empty = off");

namespace {

constexpr uint32_t kEye = 0x80;
constexpr uint32_t kVelocity = 0x90;
constexpr uint32_t kForward = 0xA0;
constexpr uint32_t kUp = 0xB0;
constexpr uint32_t kView = 0xC0;
constexpr uint32_t kFov = 0x100;
constexpr uint32_t kCameraType = 0x8;
constexpr uint32_t kCamera = 0xC;
constexpr uint32_t kRecordManager = 4;
constexpr uint32_t kRecordViewport = 8;
constexpr uint32_t kCameraTarget = 0x10;
constexpr uint32_t kTargetCar = 0x2D50;
constexpr uint32_t kCarBox = 0x40C;

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}
float LoadFloat(const uint8_t* base, uint32_t address) {
  const uint32_t v = Load32(base, address);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}
void StoreFloat(uint8_t* base, uint32_t address, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  v = __builtin_bswap32(v);
  std::memcpy(base + address, &v, 4);
}
bool Plausible(uint32_t p) { return p >= 0x00100000u && p < 0xE0000000u && !(p & 3); }

struct Vec {
  float x = 0, y = 0, z = 0;
};
Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec operator*(Vec a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec Cross(Vec a, Vec b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
Vec Norm(Vec a) {
  const float l = std::sqrt(Dot(a, a));
  return l > 1e-9f ? a * (1.0f / l) : Vec{0, 0, 1};
}
Vec LoadVec(const uint8_t* base, uint32_t address) {
  return {LoadFloat(base, address), LoadFloat(base, address + 4), LoadFloat(base, address + 8)};
}

struct Box {
  bool valid = false;
  Vec centre, axis[3], half;
};

// The followed car's world box, as game\panorama.cpp reads it.
Box ReadCar(const PPCContext& parent, uint8_t* base, uint32_t camera) {
  Box out;
  if (!Plausible(camera)) return out;
  const uint32_t target = Load32(base, camera + kCameraTarget);
  if (!Plausible(target)) return out;
  const uint32_t car = Load32(base, target + kTargetCar);
  if (!Plausible(car)) return out;
  const uint32_t vtable = Load32(base, car);
  if (vtable < 0x82000000u || vtable >= 0x83000000u) return out;
  const uint32_t method = Load32(base, vtable + kCarBox);
  if (method < 0x82000000u || method >= 0x83000000u) return out;
  PPCContext g{};
  g.r13 = parent.r13;
  g.fpscr = parent.fpscr;
  const uint32_t buffer = (parent.r1.u32 - 0x200) & ~0xFu;
  std::memset(base + buffer, 0, 0x50);
  g.r1.u32 = buffer - 0x200;
  g.r3.u64 = car;
  g.r4.u64 = buffer;
  rex::runtime::ResolveIndirectFunction(method)(g, base);
  out.centre = LoadVec(base, buffer);
  for (int a = 0; a < 3; ++a) out.axis[a] = LoadVec(base, buffer + 0x10 * (a + 1));
  out.half = LoadVec(base, buffer + 0x40);
  for (float h : {out.half.x, out.half.y, out.half.z}) {
    if (!(h > 0.05f && h < 50.0f)) return out;
  }
  out.valid = true;
  return out;
}

struct Spec {
  bool on = false;
  bool car = false;
  Vec eye, target;
  float fov = 40, roll = 0;
  bool has_steer = false;
  float steer = 0;
};

bool Parse(std::string text, Spec* out) {
  Spec s;
  const size_t start = text.find_first_not_of(" \t");
  if (start == std::string::npos) return false;
  text.erase(0, start);
  if (text.rfind("car:", 0) == 0) {
    s.car = true;
    text.erase(0, 4);
  }
  for (char& c : text) {
    if (c == ',' || c == ';') c = ' ';
  }
  float v[9] = {0, 0, 0, 0, 0, 0, 40, 0, 0};
  const int n = std::sscanf(text.c_str(), "%f %f %f %f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3],
                            &v[4], &v[5], &v[6], &v[7], &v[8]);
  if (n < 7) return false;
  s.eye = {v[0], v[1], v[2]};
  s.target = {v[3], v[4], v[5]};
  s.fov = std::clamp(v[6], 1.0f, 150.0f);
  s.roll = v[7];
  s.has_steer = n >= 9;
  s.steer = v[8];
  s.on = true;
  *out = s;
  return true;
}

std::mutex g_mutex;
Spec g_spec;
std::string g_last_text;
uint64_t g_syncs = 0;
std::chrono::steady_clock::time_point g_file_checked;

Spec Current() {
  using Clock = std::chrono::steady_clock;
  std::string text = REXCVAR_GET(fm4_debug_camera);
  std::lock_guard lock(g_mutex);
  if (text.empty()) {
    const std::string file = REXCVAR_GET(fm4_debug_camera_file);
    if (file.empty()) {
      g_spec.on = false;
      return g_spec;
    }
    const Clock::time_point now = Clock::now();
    if (now - g_file_checked < std::chrono::milliseconds(500)) return g_spec;
    g_file_checked = now;
    std::ifstream in(file);
    std::getline(in, text);
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n')) text.pop_back();
  }
  if (text != g_last_text) {
    g_last_text = text;
    Spec s;
    if (Parse(text, &s)) {
      g_spec = s;
      REXLOG_INFO("[debug camera] '{}': {} eye {:.3f} {:.3f} {:.3f} target {:.3f} {:.3f} {:.3f} fov "
                  "{:.2f} roll {:.2f}", text, s.car ? "car frame" : "world", s.eye.x, s.eye.y,
                  s.eye.z, s.target.x, s.target.y, s.target.z, s.fov, s.roll);
    } else {
      g_spec.on = false;
      if (!text.empty()) REXLOG_WARN("[debug camera] cannot read '{}'", text);
    }
  }
  return g_spec;
}

// fm4_debug_draw_only_vertices -> the executor's list (render thread, from the menu camera hook).
void SetDrawOnly(const std::string& text) {
  static std::string last = "\x01";
  if (text == last) return;
  last = text;
  uint32_t counts[renderer::exec::kDrawOnlyCounts] = {};
  int n = 0;
  for (const char* s = text.c_str(); *s && n < renderer::exec::kDrawOnlyCounts;) {
    char* end = nullptr;
    const unsigned long v = std::strtoul(s, &end, 10);
    if (end == s) {
      ++s;  // a separator
      continue;
    }
    if (v) counts[n++] = uint32_t(v);
    s = end;
  }
  for (int i = 0; i < renderer::exec::kDrawOnlyCounts; ++i) {
    renderer::exec::g_draw_only_vertices[i].store(counts[i], std::memory_order_relaxed);
  }
  if (n) REXLOG_INFO("[debug camera] drawing only the parts of {} vertex count(s): '{}'", n, text);
}

}  // namespace

namespace fm4::debug_camera {

void OnCameraSync(const PPCContext& ctx, uint8_t* base, uint32_t view) {
  const uint32_t w = Load32(base, view + kRecordViewport + 8);
  const uint32_t h = Load32(base, view + kRecordViewport + 0xC);
  const uint32_t manager = Load32(base, view + kRecordManager);
  const bool log = REXCVAR_GET(fm4_debug_camera_log);
  if (log) {
    static uint64_t calls = 0;
    if (++calls % 120 == 1) {
      REXLOG_INFO("[debug camera] sync {}: view {:08X} manager {:08X} viewport {}x{}", calls, view,
                  manager, w, h);
    }
  }
  if (h < 500 || w < 500 || !Plausible(manager)) return;  // the main view only
  const Spec spec = Current();
  if (!spec.on && !log) return;
  ++g_syncs;
  Box car;
  if (log || spec.car) car = ReadCar(ctx, base, Load32(base, manager + kCamera));
  if (log && g_syncs % 60 == 0) {
    const Vec e = LoadVec(base, manager + kEye), f = LoadVec(base, manager + kForward);
    REXLOG_INFO("[debug camera] game camera type {} viewport {}x{}: eye {:.3f} {:.3f} {:.3f} fwd "
                "{:.3f} {:.3f} {:.3f} fov {:.2f}", Load32(base, manager + kCameraType), w, h, e.x,
                e.y, e.z, f.x, f.y, f.z, LoadFloat(base, manager + kFov) * 57.29578f);
    if (car.valid) {
      REXLOG_INFO("[debug camera] car box centre {:.3f} {:.3f} {:.3f} half {:.2f} {:.2f} {:.2f} "
                  "right {:.3f} {:.3f} {:.3f} up {:.3f} {:.3f} {:.3f} fwd {:.3f} {:.3f} {:.3f}",
                  car.centre.x, car.centre.y, car.centre.z, car.half.x, car.half.y, car.half.z,
                  car.axis[0].x, car.axis[0].y, car.axis[0].z, car.axis[1].x, car.axis[1].y,
                  car.axis[1].z, car.axis[2].x, car.axis[2].y, car.axis[2].z);
    }
  }
  if (!spec.on) return;
  Vec eye = spec.eye, target = spec.target;
  if (spec.car) {
    if (!car.valid) return;  // no car to measure from: leave the game's camera
    const auto place = [&](Vec p) {
      return car.centre + car.axis[0] * p.x + car.axis[1] * p.y + car.axis[2] * p.z;
    };
    eye = place(eye);
    target = place(target);
  }
  const Vec z = Norm(target - eye);
  Vec x = Norm(Cross(Vec{0, 1, 0}, z));
  Vec y = Cross(z, x);
  const float r = spec.roll / 57.29578f;
  const Vec rx = x * std::cos(r) + y * std::sin(r);
  const Vec ry = y * std::cos(r) - x * std::sin(r);
  x = rx;
  y = ry;
  const float m[16] = {x.x, y.x, z.x, 0, x.y, y.y, z.y, 0, x.z, y.z, z.z, 0,
                       -Dot(x, eye), -Dot(y, eye), -Dot(z, eye), 1};
  for (int i = 0; i < 16; ++i) StoreFloat(base, manager + kView + 4 * i, m[i]);
  const float e[3] = {eye.x, eye.y, eye.z}, f[3] = {z.x, z.y, z.z}, u[3] = {y.x, y.y, y.z};
  for (int i = 0; i < 3; ++i) {
    StoreFloat(base, manager + kEye + 4 * i, e[i]);
    StoreFloat(base, manager + kVelocity + 4 * i, 0.0f);
    StoreFloat(base, manager + kForward + 4 * i, f[i]);
    StoreFloat(base, manager + kUp + 4 * i, u[i]);
  }
  StoreFloat(base, manager + kFov, spec.fov / 57.29578f);
}

// The menu 3D scenes' camera (the career home's car, the dealership showroom, Autovista):
// the UI sets it on the render thread in sub_824BBF20 (r4 = the parameter block: the view
// matrix at +0x10, 16 floats as the race camera's, the FOV in degrees at +0x50, near /
// far at +0x54 / +0x58, the viewport {x, y, w, h} at +0x60). It is read by the call that
// follows, so the values are replaced before it. Only the full-screen 1280x720 view.
void OnMenuCamera(uint8_t* base, uint32_t params) {
  const bool log = REXCVAR_GET(fm4_debug_camera_log);
  renderer::exec::g_hide_hud.store(REXCVAR_GET(fm4_debug_hide_ui), std::memory_order_relaxed);
  SetDrawOnly(REXCVAR_GET(fm4_debug_draw_only_vertices));
  renderer::exec::g_draw_only_black.store(REXCVAR_GET(fm4_debug_draw_only_black),
                                           std::memory_order_relaxed);
  const uint32_t w = Load32(base, params + 0x68), h = Load32(base, params + 0x6C);
  if (w != 1280 || h != 720) return;
  const Spec spec = Current();
  static uint64_t calls = 0;
  ++calls;
  if (log && calls % 60 == 1) {
    float m[16];
    for (int i = 0; i < 16; ++i) m[i] = LoadFloat(base, params + 0x10 + 4 * i);
    const Vec x{m[0], m[4], m[8]}, y{m[1], m[5], m[9]}, z{m[2], m[6], m[10]};
    const Vec eye = (x * m[12] + y * m[13] + z * m[14]) * -1.0f;
    REXLOG_INFO("[debug camera] menu camera: eye {:.3f} {:.3f} {:.3f} fwd {:.3f} {:.3f} {:.3f} up "
                "{:.3f} {:.3f} {:.3f} fov {:.2f} near {:.3f} far {:.1f}", eye.x, eye.y, eye.z, z.x,
                z.y, z.z, y.x, y.y, y.z, LoadFloat(base, params + 0x50),
                LoadFloat(base, params + 0x54), LoadFloat(base, params + 0x58));
  }
  if (!spec.on || spec.car) return;
  const Vec eye = spec.eye;
  const Vec z = Norm(spec.target - eye);
  Vec x = Norm(Cross(Vec{0, 1, 0}, z));
  Vec y = Cross(z, x);
  const float r = spec.roll / 57.29578f;
  const Vec rx = x * std::cos(r) + y * std::sin(r);
  const Vec ry = y * std::cos(r) - x * std::sin(r);
  x = rx;
  y = ry;
  const float m[16] = {x.x, y.x, z.x, 0, x.y, y.y, z.y, 0, x.z, y.z, z.z, 0,
                       -Dot(x, eye), -Dot(y, eye), -Dot(z, eye), 1};
  for (int i = 0; i < 16; ++i) StoreFloat(base, params + 0x10 + 4 * i, m[i]);
  StoreFloat(base, params + 0x50, spec.fov);
}

}  // namespace fm4::debug_camera

namespace {

bool SteerDegrees(float* deg) {
  const Spec spec = Current();
  if (spec.on && spec.has_steer) {
    *deg = spec.steer;
    return true;
  }
  const std::string text = REXCVAR_GET(fm4_debug_steer_deg);
  if (text.empty()) return false;
  char* end = nullptr;
  *deg = std::strtof(text.c_str(), &end);
  return end != text.c_str();
}

// Turns a stored world matrix (16 big-endian floats, rows = the x / y / z axes and the position)
// about the car's up axis, keeping its position: forward towards the car's right by `deg`. The
// car's axes come from its body world matrix (rows x = right, y = up, z = back: the model's
// forward is -z).
void SteerMatrix(uint8_t* base, uint32_t m, const Vec body[3], float deg) {
  const float a = deg / 57.29578f, c = std::cos(a), s = std::sin(a);
  const Vec right = body[0], fwd = body[2] * -1.0f;
  for (int r = 0; r < 3; ++r) {
    const Vec v = LoadVec(base, m + 16 * r);
    const float x = Dot(v, right), f = Dot(v, fwd);
    const Vec rest = v - right * x - fwd * f;
    // forward -> forward cos + right sin, right -> right cos - forward sin
    const Vec out = rest + right * (x * c + f * s) + fwd * (f * c - x * s);
    StoreFloat(base, m + 16 * r, out.x);
    StoreFloat(base, m + 16 * r + 4, out.y);
    StoreFloat(base, m + 16 * r + 8, out.z);
  }
}

}  // namespace

// Steered front wheels. The menu scenes place their car with sub_824B9B30 (Autovista's
// camera cuts pass their CarPositioning CarSteerAngle there, sub_824BDCA0+0xE4), but in Autovista
// that angle only reaches the cockpit's steering wheel (CCarPresentation slot 0x80; tried: no
// visible change on the road wheels), so the tyre transforms are turned where the presentation
// stores them. sub_822E4DC8 is CCarPresentation's
// SetTireTransform (slot 0x70, render side): r3 = the
// presentation, r4 = the wheel; it writes the wheel's world matrix to +0x90 + i * 0x40 and a copy
// to +0x3D0 + i * 0x40. The body's world matrix is at +0x50. The front wheels are the two ahead
// of the body's origin. fm4_debug_steer_deg is their absolute angle, > 0 = to the car's right.
REX_EXTERN(__imp__sub_822E4DC8);
REX_HOOK_RAW(sub_822E4DC8) {
  const uint32_t pres = ctx.r3.u32, wheel = ctx.r4.u32;
  __imp__sub_822E4DC8(ctx, base);
  fm4::extreme_camera::OnTireTransform(base, pres, wheel);  // The car's place and size
  fm4::game::NoteCarTransform(base, pres, wheel);           // The race log, off by default



  float deg = 0;
  if (!SteerDegrees(&deg) || !Plausible(pres) || wheel > 3) return;
  Vec body[3];
  for (int r = 0; r < 3; ++r) body[r] = Norm(LoadVec(base, pres + 0x50 + 16 * r));
  const Vec origin = LoadVec(base, pres + 0x50 + 48);
  const uint32_t m = pres + 0x90 + wheel * 0x40;
  const Vec at = LoadVec(base, m + 48);
  const float ahead = -Dot(at - origin, body[2]);
  if (ahead <= 0) return;
  // The angle is absolute: the wheel's axle (its matrix's x row; the wheel models are 0.25 m wide
  // in x and round in y / z) is measured against the body's right axis, and the wheel is turned by
  // the difference, so 0 = straight ahead whatever the scene's own steering.
  Vec axle = Norm(LoadVec(base, m));
  if (Dot(axle, body[0]) < 0) axle = axle * -1.0f;
  const Vec fwd = body[2] * -1.0f;
  const float current = -std::atan2(Dot(axle, fwd), Dot(axle, body[0])) * 57.29578f;
  static std::atomic<int> logged{0};
  if (logged.fetch_add(1) < 8) {
    REXLOG_INFO("[debug steer] pres {:08X} wheel {} at {:.3f} {:.3f} {:.3f}: game steering {:.2f} "
                "deg, set {:.2f}", pres, wheel, at.x, at.y, at.z, current, deg);
  }
  SteerMatrix(base, m, body, deg - current);
  SteerMatrix(base, pres + 0x3D0 + wheel * 0x40, body, deg - current);
}
