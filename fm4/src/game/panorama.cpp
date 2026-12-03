// 360-degree panorama capture (game\panorama.h). Test aid: the bind_panorama key (F11,
// with the frame recorder on) or a scripted press of it.
//
// How the game's camera reaches the screen:
// each frame the camera manager of a view (CamMgr) runs its camera and keeps the result - the eye
// at +0x80, the velocity at +0x90, forward at +0xA0, up at +0xB0, the world-to-view matrix (row
// vectors, columns = right, up, forward) at +0xC0, the vertical FOV in radians at +0x100
// (sub_823897D0) - and the per-view camera sync (sub_822CA758, r3 = the view's record: CamMgr at
// +4, viewport {x, y, w, h} at +8) pushes the matrix, the FOV and the viewport's aspect
// (sub_822B5E08) to the render side, which builds the projection and the culling frustum from
// them. A face of the panorama is drawn by putting the face's matrix, eye and FOV into the
// manager right before the sync, and a square aspect into the sync's two aspect calls
// (game\aspect.cpp): the game then culls, streams and draws its scene for that camera. The next
// frame's camera update writes the manager's fields again, so nothing stays changed.
//
// Cars: every car is drawn by its presentation's Render (CCarPresentation vtable slot 0x160, real
// function sub_82340F78; returns 0 when it draws nothing), its parts in the sun's shadow maps as
// well; while a capture runs it draws nothing, so neither the cars nor their
// sun shadows are in the panorama. Their drop shadows (a dark patch under each car, drawn apart)
// are left out when the faces are rendered (fpk scene). It is held a few frames before the first
// face and after the last: the render thread builds a frame a little after its camera sync.
//
// The spot must be near the player's car: the game draws and streams the track around the car,
// not around the camera - its visibility sections (the .pvs, one per 50 m of the AI line, list what
// is drawn and streamed) follow the car. From the start line a
// spot 500 m on showed the mountains and tall objects but no road or ground; with the car 270 m
// away all of it. Scripted captures start the race with the grid moved to the spot
// (scripts\data\homespace.py race --at).
//
// Where the spot comes from (frame-<N>.spot.json, fm4_debug_panorama):
// - the track: the race's track id, [[0x82DC383C] + 0x1BC + 4] (the car placement sub_82488220
//   reads it so: `lwz r3, 0x383C(r30)`, sub_822DE6F0 = `addi r3, r3, 0x1BC`, `lwz r5, 4(r3)`);
// - the followed car: the camera's target ([camera + 0x10], sub_8243ABF0, which the sync passes on
//   as the focused car), its car [target + 0x2D50] (sub_82357940), the car's world box through
//   car vtable +0x40C (centre, right / up / forward axes, half extents; game\photo_camera.cpp);
//   the ground point is the box's centre less its half height along its up axis.
//
// Scout mode (fm4_debug_panorama_scout): no packets; each spot is shown in four directions at the
// game's 16:9, a screenshot of each - to choose spots before capturing them.
#include "game/panorama.h"
#include "app/dev_tools.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "gpu/screenshot.h"
#include "app/path_text.h"

// A key beside F10: the development build only (FM4EVER_DEV_TOOLS).
#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_BOOL(fm4_debug_panorama_key, false, "FM4",
                    "Test aid (the mod author's homespace tooling): with "
                    "fm4_renderer_capture and fm4_renderer_dump_on_f10 on, F11 (bind_panorama) "
                    "captures 360-degree panoramas (fm4_debug_panorama says where)");
#endif
FM4_DEV_CVAR_STRING(fm4_debug_panorama, "", "FM4",
                    "Test aid: where bind_panorama (F11) captures 360-degree panoramas "
                    "- empty: at the followed car, its first view along the camera; else "
                    "spots 'x,y,z,yaw[,name]' separated by '|' (or ';'): a ground point of the track "
                    "(world metres) and the first view's yaw (degrees), as "
                    "frame-<N>.spot.json gives them");
FM4_DEV_CVAR_DOUBLE(fm4_debug_panorama_height, 1.1, "FM4",
                    "Test aid: the panorama's centre above its ground point, metres (1.1 "
                    "= the horizon's height on FM4's own homespace dome)");
FM4_DEV_CVAR_DOUBLE(fm4_debug_panorama_fov, 100.0, "FM4",
                    "Test aid: the field of view of each of the six views, degrees both "
                    "ways (90 and an overlap to blend the seams)");
FM4_DEV_CVAR_STRING(fm4_debug_panorama_name, "panorama/pano", "FM4",
                    "Test aid: the capture's files, <name>-<face>.fpk and "
                    "<name>.json, relative to the log folder (a spot's own name replaces "
                    "the last part)");
FM4_DEV_CVAR_INT32(fm4_debug_panorama_settle, 20, "FM4",
                   "Test aid: frames each view is held before it is written");
FM4_DEV_CVAR_INT32(fm4_debug_panorama_arrive, 180, "FM4",
                   "Test aid: frames the first view of a spot is held (the scenery "
                   "there streams in, the exposure settles)");
FM4_DEV_CVAR_BOOL(fm4_debug_panorama_scout, false, "FM4",
                  "Test aid: bind_panorama only shows each spot in four directions (the "
                  "game's 16:9) and takes a screenshot of each; nothing is written");

REX_EXTERN(__imp__sub_82340F78);

namespace {

using Clock = std::chrono::steady_clock;

// CamMgr fields (see the top).
constexpr uint32_t kEye = 0x80;
constexpr uint32_t kVelocity = 0x90;
constexpr uint32_t kForward = 0xA0;
constexpr uint32_t kUp = 0xB0;
constexpr uint32_t kView = 0xC0;
constexpr uint32_t kFov = 0x100;
constexpr uint32_t kCameraType = 0x8;
constexpr uint32_t kCamera = 0xC;
// Per-view record.
constexpr uint32_t kRecordManager = 4;
constexpr uint32_t kRecordViewport = 8;

constexpr uint32_t kRaceSettings = 0x82DC383C;  // -> +0x1BC + 4: the race's track id
constexpr uint32_t kTrackId = 0x1BC + 4;
constexpr uint32_t kCameraTarget = 0x10;  // ICamera: the target (sub_8243ABF0)
constexpr uint32_t kTargetCar = 0x2D50;   // target -> &car (sub_82357940)
constexpr uint32_t kCarBox = 0x40C;       // car vtable: world box, out r4

constexpr int kFaces = 6;
constexpr int kScoutViews = 4;
constexpr int kScoutFrames = 40;  // a scout view, after the first
constexpr float kScoutFov = 70.0f;  // vertical, at 16:9: 102 degrees across
constexpr int kHideMargin = 10;  // frames the cars stay hidden before the first face, after the last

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
// A pointer into the guest's heaps or image (not null, aligned; game objects live from 0x2xxxxxxx).
bool Plausible(uint32_t p) { return p >= 0x00100000u && p < 0xE0000000u && !(p & 3); }

struct Vec {
  float x = 0, y = 0, z = 0;
};
Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec operator*(Vec a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec LoadVec(const uint8_t* base, uint32_t address) {
  return {LoadFloat(base, address), LoadFloat(base, address + 4), LoadFloat(base, address + 8)};
}
std::string Json(Vec v) { return fmt::format("[{:.4f}, {:.4f}, {:.4f}]", v.x, v.y, v.z); }

// Yaw of a direction about the world's up axis: from +z towards +x (turning right), degrees.
float YawOf(Vec forward) { return std::atan2(forward.x, forward.z) * 57.29578f; }

// What F10 notes and a capture at the car starts from.
struct Spot {
  bool valid = false;
  uint32_t track = 0;
  uint32_t camera_type = 0;
  Vec eye, forward, up;
  float fov_deg = 0;
  bool has_car = false;
  Vec centre, axis[3], half, ground;
};

std::mutex g_spot_mutex;
Spot g_spot;                       // the latest (game thread writes, GPU thread reads)
uint64_t g_syncs = 0;              // main-view camera syncs (game thread)

std::atomic<bool> g_requested{false};
std::atomic<bool> g_hide_cars{false};
std::atomic<uint32_t> g_dumps_written{0};
std::mutex g_dump_mutex;
std::string g_dump_request;        // a face to be written (GPU thread takes it)
std::filesystem::path g_dump_folder;  // where the faces went (from the first written)

thread_local bool t_face = false;  // this thread's current camera sync draws a face
thread_local float t_face_aspect = 1.0f;

// A spot to capture.
struct Target {
  Vec ground;
  float yaw = 0;
  std::string name;
};

enum class Phase { kIdle, kSettle, kDump, kNext, kFinish };
struct Capture {
  Phase phase = Phase::kIdle;
  bool scout = false;
  float car_distance = -1;   // the player's car from the target when its capture began
  std::vector<Target> targets;
  size_t target = 0;
  int face = 0;
  int frames = 0;
  uint32_t written_before = 0;
  Clock::time_point dump_since{};
  Vec eye;
  float yaw = 0;
  float fov_deg = 100;
  float aspect = 1.0f;
  std::string name;
  float views[kFaces][16] = {};
  Spot spot;  // the game's camera and car when the capture started
};
Capture g_capture;  // game thread

// The track id of the race (0 when there is none).
uint32_t TrackId(const uint8_t* base) {
  const uint32_t settings = Load32(base, kRaceSettings);
  return Plausible(settings) ? Load32(base, settings + kTrackId) : 0;
}

// The followed car's world box, by the calls CCamPhotoMode::Init makes (game\photo_camera.cpp).
// Runs with its own registers; scratch lives on the guest stack below the hook's frame.
bool ReadCar(const PPCContext& parent, uint8_t* base, uint32_t camera, Spot* out) {
  if (!Plausible(camera)) return false;
  const uint32_t target = Load32(base, camera + kCameraTarget);
  if (!Plausible(target)) return false;
  const uint32_t car = Load32(base, target + kTargetCar);
  if (!Plausible(car)) return false;
  const uint32_t vtable = Load32(base, car);
  if (vtable < 0x82000000u || vtable >= 0x83000000u) return false;
  const uint32_t method = Load32(base, vtable + kCarBox);
  if (method < 0x82000000u || method >= 0x83000000u) return false;
  PPCContext g{};
  g.r13 = parent.r13;
  g.fpscr = parent.fpscr;
  const uint32_t buffer = (parent.r1.u32 - 0x200) & ~0xFu;  // 0x50 bytes
  std::memset(base + buffer, 0, 0x50);
  g.r1.u32 = buffer - 0x200;
  g.r3.u64 = car;
  g.r4.u64 = buffer;
  rex::runtime::ResolveIndirectFunction(method)(g, base);
  out->centre = LoadVec(base, buffer);
  for (int a = 0; a < 3; ++a) out->axis[a] = LoadVec(base, buffer + 0x10 * (a + 1));
  out->half = LoadVec(base, buffer + 0x40);
  for (float h : {out->half.x, out->half.y, out->half.z}) {
    if (!(h > 0.05f && h < 50.0f)) return false;
  }
  out->ground = out->centre - out->axis[1] * out->half.y;
  return true;
}

// The six faces: front (yaw), right, back, left, up, down. Rows of the world-to-view matrix as the
// game keeps it (row vectors; columns right, up, forward; the translation in the last row).
void FaceView(int face, float yaw_deg, Vec eye, float out[16]) {
  const float yaw = yaw_deg / 57.29578f;
  const Vec f0{std::sin(yaw), 0, std::cos(yaw)};
  const Vec r0{std::cos(yaw), 0, -std::sin(yaw)};
  const Vec up{0, 1, 0};
  Vec x, y, z;
  if (face < 4) {
    const float a = yaw + float(face) * 1.5707964f;
    z = {std::sin(a), 0, std::cos(a)};
    x = {std::cos(a), 0, -std::sin(a)};
    y = up;
  } else if (face == 4) {  // up: the image's top towards the back
    z = up;
    y = f0 * -1.0f;
    x = r0;
  } else {  // down: the image's top towards the front
    z = up * -1.0f;
    y = f0;
    x = r0;
  }
  const float m[16] = {x.x, y.x, z.x, 0, x.y, y.y, z.y, 0, x.z, y.z, z.z, 0,
                       -Dot(x, eye), -Dot(y, eye), -Dot(z, eye), 1};
  std::memcpy(out, m, sizeof(m));
}

void ApplyFace(uint8_t* base, uint32_t manager, const Capture& c) {
  const float* m = c.views[c.face];
  for (int i = 0; i < 16; ++i) StoreFloat(base, manager + kView + 4 * i, m[i]);
  // Eye, forward (column 2), up (column 1), as the camera update would leave them.
  const float eye[3] = {c.eye.x, c.eye.y, c.eye.z};
  const float fwd[3] = {m[2], m[6], m[10]};
  const float upv[3] = {m[1], m[5], m[9]};
  for (int i = 0; i < 3; ++i) {
    StoreFloat(base, manager + kEye + 4 * i, eye[i]);
    StoreFloat(base, manager + kVelocity + 4 * i, 0.0f);
    StoreFloat(base, manager + kForward + 4 * i, fwd[i]);
    StoreFloat(base, manager + kUp + 4 * i, upv[i]);
  }
  StoreFloat(base, manager + kFov, c.fov_deg / 57.29578f);
  t_face = true;
  t_face_aspect = c.aspect;
}

// "x,y,z,yaw[,name]" (spaces allowed around the numbers).
bool ParseTarget(std::string text, Target* out) {
  std::string name;
  size_t commas = 0, fifth = std::string::npos;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == ',' && ++commas == 4) fifth = i;
  }
  if (fifth != std::string::npos) {
    name = text.substr(fifth + 1);
    text.resize(fifth);
    name.erase(0, name.find_first_not_of(' '));
    name.erase(name.find_last_not_of(' ') + 1);
  }
  std::replace(text.begin(), text.end(), ',', ' ');
  float v[4];
  if (std::sscanf(text.c_str(), "%f %f %f %f", &v[0], &v[1], &v[2], &v[3]) != 4) return false;
  out->ground = {v[0], v[1], v[2]};
  out->yaw = v[3];
  out->name = name;
  return true;
}

std::string SpotJson(const Spot& s) {
  std::string j = "{\n";
  j += fmt::format("  \"track_id\": {},\n", s.track);
  j += fmt::format("  \"camera\": {{\"type\": {}, \"eye\": {}, \"forward\": {}, \"up\": {}, "
                   "\"fov_deg\": {:.3f}, \"yaw_deg\": {:.3f}}},\n",
                   s.camera_type, Json(s.eye), Json(s.forward), Json(s.up), s.fov_deg,
                   YawOf(s.forward));
  if (s.has_car) {
    j += fmt::format("  \"car\": {{\"centre\": {}, \"right\": {}, \"up\": {}, \"forward\": {}, "
                     "\"half\": {}, \"ground\": {}, \"yaw_deg\": {:.3f}}},\n",
                     Json(s.centre), Json(s.axis[0]), Json(s.axis[1]), Json(s.axis[2]),
                     Json(s.half), Json(s.ground), YawOf(s.axis[2]));
    // The panorama's spot: the car's ground point, the first view along the camera.
    j += fmt::format("  \"spot\": \"{:.3f},{:.3f},{:.3f},{:.2f}\"\n", s.ground.x, s.ground.y,
                     s.ground.z, YawOf(s.forward));
  } else {
    j += "  \"car\": null,\n  \"spot\": null\n";
  }
  j += "}\n";
  return j;
}

// The capture's spots: fm4_debug_panorama's list, or the followed car's place.
bool Targets(const PPCContext& ctx, uint8_t* base, uint32_t manager, std::vector<Target>* out) {
  const std::string list = REXCVAR_GET(fm4_debug_panorama);
  std::string base_name = REXCVAR_GET(fm4_debug_panorama_name);
  if (base_name.empty()) base_name = "panorama/pano";
  const std::string folder = fm4::GenericPathText(std::filesystem::path(base_name).parent_path());
  auto named = [&](const std::string& own) {
    if (own.empty()) return base_name;
    return folder.empty() ? own : folder + "/" + own;
  };
  if (list.empty()) {
    Spot s;
    if (!ReadCar(ctx, base, Load32(base, manager + kCamera), &s)) {
      REXLOG_ERROR("[panorama] no followed car to stand at; no capture");
      return false;
    }
    out->push_back({s.ground, YawOf(LoadVec(base, manager + kForward)), base_name});
    return true;
  }
  size_t start = 0;
  int index = 0;
  while (start <= list.size()) {
    size_t end = list.find_first_of(";|", start);
    if (end == std::string::npos) end = list.size();
    const std::string item = list.substr(start, end - start);
    start = end + 1;
    if (item.find_first_not_of(' ') == std::string::npos) continue;
    Target t;
    if (!ParseTarget(item, &t)) {
      REXLOG_ERROR("[panorama] fm4_debug_panorama: '{}' is not 'x,y,z,yaw[,name]'; no capture", item);
      return false;
    }
    t.name = t.name.empty() ? fmt::format("{}-s{}", base_name, index) : named(t.name);
    out->push_back(t);
    ++index;
  }
  if (out->size() == 1 && (*out)[0].name == fmt::format("{}-s0", base_name)) (*out)[0].name = base_name;
  return !out->empty();
}

// Puts the capture on its current target's first view.
void BeginTarget(uint8_t* base, Capture& c) {
  const Target& t = c.targets[c.target];
  const float height = float(std::clamp(REXCVAR_GET(fm4_debug_panorama_height), 0.1, 20.0));
  c.eye = t.ground + Vec{0, height, 0};
  c.yaw = t.yaw;
  c.name = t.name;
  c.face = 0;
  c.frames = 0;
  for (int f = 0; f < kFaces; ++f) FaceView(f, c.yaw, c.eye, c.views[f]);
  c.phase = Phase::kSettle;
  REXLOG_INFO("[panorama] {} {} of {} '{}': track {}, ground {:.3f} {:.3f} {:.3f}, centre {:.2f} m "
              "above it, first view at yaw {:.2f}, {:.0f}-degree views",
              c.scout ? "scout" : "capture", c.target + 1, c.targets.size(), c.name, TrackId(base),
              t.ground.x, t.ground.y, t.ground.z, height, c.yaw, c.fov_deg);
}

float Horizontal(Vec a, Vec b) { return std::hypot(a.x - b.x, a.z - b.z); }

// The player's car (the followed one), its ground point; false when there is none.
bool CarGround(const PPCContext& ctx, uint8_t* base, uint32_t manager, Vec* out) {
  Spot s;
  if (!ReadCar(ctx, base, Load32(base, manager + kCamera), &s)) return false;
  *out = s.ground;
  return true;
}

// The current target, noting how far the player's car is from it (the track is drawn around the
// car: within a few hundred metres the spot is complete).
void GoToTarget(const PPCContext& ctx, uint8_t* base, uint32_t manager, Capture& c) {
  Vec car;
  c.car_distance = CarGround(ctx, base, manager, &car) ? Horizontal(car, c.targets[c.target].ground) : -1.0f;
  if (c.car_distance > 250.0f) {
    REXLOG_WARN("[panorama] '{}' is {:.0f} m from the player's car: the track near it may be "
                "missing (the game draws the track around the car)",
                c.targets[c.target].name, c.car_distance);
  }
  g_hide_cars.store(true);
  BeginTarget(base, c);
}

void Start(const PPCContext& ctx, uint8_t* base, uint32_t manager) {
  Capture c;
  {
    std::lock_guard lock(g_spot_mutex);
    c.spot = g_spot;
  }
  if (!Targets(ctx, base, manager, &c.targets)) return;
  c.scout = REXCVAR_GET(fm4_debug_panorama_scout);
  if (c.scout) {
    c.fov_deg = kScoutFov;
    c.aspect = 16.0f / 9.0f;
  } else {
    c.fov_deg = float(std::clamp(REXCVAR_GET(fm4_debug_panorama_fov), 90.0, 140.0));
    c.aspect = 1.0f;
  }
  g_capture = c;
  GoToTarget(ctx, base, manager, g_capture);
}

void WriteCaptureJson(const Capture& c) {
  const std::string stem = fm4::PathText(std::filesystem::path(c.name).filename());
  const std::filesystem::path json = g_dump_folder / (stem + ".json");
  std::string j = "{\n";
  j += fmt::format("  \"name\": \"{}\",\n  \"track_id\": {},\n  \"eye\": {},\n  \"yaw_deg\": {:.3f},\n"
                   "  \"height\": {:.3f},\n  \"fov_deg\": {:.3f},\n  \"aspect\": 1.0,\n"
                   "  \"car_distance_m\": {:.2f},\n",
                   stem, c.spot.track, Json(c.eye), c.yaw,
                   REXCVAR_GET(fm4_debug_panorama_height), c.fov_deg, c.car_distance);
  j += "  \"faces\": [\n";
  static const char* kNames[kFaces] = {"front", "right", "back", "left", "up", "down"};
  for (int f = 0; f < kFaces; ++f) {
    std::string m;
    for (int i = 0; i < 16; ++i) m += fmt::format("{}{:.6f}", i ? ", " : "", c.views[f][i]);
    j += fmt::format("    {{\"face\": \"{}\", \"fpk\": \"{}-{}.fpk\", \"view\": [{}]}}{}\n",
                     kNames[f], stem, f, m, f + 1 < kFaces ? "," : "");
  }
  j += "  ],\n  \"spot_when_started\": ";
  j += SpotJson(c.spot);
  j += "}\n";
  std::ofstream(json, std::ios::binary) << j;
  REXLOG_INFO("[panorama] capture '{}' done: {}", c.name, fm4::PathText(json));
}

}  // namespace

namespace fm4::panorama {

void OnCameraSync(const PPCContext& ctx, uint8_t* base, uint32_t view) {
  t_face = false;
#if !FM4EVER_DEV_TOOLS
  // The end-user build has no capture to start and no F10 to note a spot for: nothing to read, and no
  // guest call during play.
  (void)ctx, (void)base, (void)view;
  return;
#else
  const uint32_t w = Load32(base, view + kRecordViewport + 8);
  const uint32_t h = Load32(base, view + kRecordViewport + 0xC);
  const uint32_t manager = Load32(base, view + kRecordManager);
  if (w != 1280 || h != 720 || !Plausible(manager)) return;
  ++g_syncs;
  Capture& c = g_capture;

  // The spot, every quarter second (the game's own camera, before any face replaces it).
  if (c.phase == Phase::kIdle && (g_syncs % 15 == 0 || g_requested.load(std::memory_order_relaxed))) {
    Spot s;
    s.valid = true;
    s.track = TrackId(base);
    s.camera_type = Load32(base, manager + kCameraType);
    s.eye = LoadVec(base, manager + kEye);
    s.forward = LoadVec(base, manager + kForward);
    s.up = LoadVec(base, manager + kUp);
    s.fov_deg = LoadFloat(base, manager + kFov) * 57.29578f;
    s.has_car = ReadCar(ctx, base, Load32(base, manager + kCamera), &s);
    std::lock_guard lock(g_spot_mutex);
    g_spot = s;
  }

  switch (c.phase) {
    case Phase::kIdle:
      if (g_requested.exchange(false)) Start(ctx, base, manager);
      if (c.phase == Phase::kIdle) return;
      [[fallthrough]];
    case Phase::kSettle: {
      ApplyFace(base, manager, c);
      ++c.frames;
      const int arrive = std::max(REXCVAR_GET(fm4_debug_panorama_arrive), 30) +
                         (c.target == 0 ? kHideMargin : 0);
      const int hold = c.face == 0 ? arrive
                       : c.scout   ? kScoutFrames
                                   : std::max(REXCVAR_GET(fm4_debug_panorama_settle), 4);
      if (c.frames < hold) return;
      if (c.scout) {
        REXLOG_INFO("[panorama] scout '{}' view {} (yaw {:.0f}): screenshot", c.name, c.face,
                    c.yaw + 90.0f * float(c.face));
        fm4::gpu::RequestScreenshot();
        c.frames = 0;
        if (++c.face == kScoutViews) c.phase = Phase::kNext;
        return;
      }
      c.phase = Phase::kDump;
      c.written_before = g_dumps_written.load();
      c.dump_since = Clock::now();
      std::lock_guard lock(g_dump_mutex);
      g_dump_request = fmt::format("{}-{}", c.name, c.face);
      return;
    }
    case Phase::kDump:
      ApplyFace(base, manager, c);
      if (g_dumps_written.load() != c.written_before) {
        REXLOG_INFO("[panorama] face {} written", c.face);
        c.frames = 0;
        if (++c.face == kFaces) {
          c.face = kFaces - 1;
          WriteCaptureJson(c);
          c.phase = Phase::kNext;
        } else {
          c.phase = Phase::kSettle;
        }
      } else if (Clock::now() - c.dump_since > std::chrono::seconds(30)) {
        REXLOG_ERROR("[panorama] face {} was not written in 30 s (is fm4_renderer_capture on?); "
                     "capture abandoned", c.face);
        {
          std::lock_guard lock(g_dump_mutex);
          g_dump_request.clear();
        }
        c.phase = Phase::kIdle;
        g_hide_cars.store(false);
      }
      return;
    case Phase::kNext:
      // A few more frames of the last view (the screenshot is taken at a swap), then the next spot.
      ApplyFace(base, manager, c);
      if (++c.frames < 10) return;
      if (++c.target < c.targets.size()) {
        GoToTarget(ctx, base, manager, c);
        return;
      }
      c.frames = 0;
      c.phase = Phase::kFinish;
      return;
    case Phase::kFinish:
      if (++c.frames >= kHideMargin) {
        g_hide_cars.store(false);
        c.phase = Phase::kIdle;
        REXLOG_INFO("[panorama] all {} spot(s) done", c.targets.size());
      }
      return;
  }
#endif
}

bool ForcedAspect(float* aspect) {
  if (!t_face) return false;
  *aspect = t_face_aspect;
  return true;
}

bool DrawingFace() { return t_face; }

bool KeyEnabled() {
#if FM4EVER_DEV_TOOLS
  return REXCVAR_GET(fm4_debug_panorama_key);
#else
  return false;
#endif
}

// (The end-user build has no capture and no F10: the rest is the development build's only.)
void Request() {
#if FM4EVER_DEV_TOOLS
  g_requested.store(true);
  REXLOG_INFO("[panorama] capture requested");
#endif
}

bool TakeDumpRequest(std::string* name) {
#if !FM4EVER_DEV_TOOLS
  (void)name;
  return false;
#endif
  std::lock_guard lock(g_dump_mutex);
  if (g_dump_request.empty()) return false;
  *name = std::move(g_dump_request);
  g_dump_request.clear();
  return true;
}

void OnDumpWritten(const std::string& name, const std::filesystem::path& path) {
#if !FM4EVER_DEV_TOOLS
  (void)name, (void)path;
  return;
#endif
  g_dump_folder = path.parent_path();
  REXLOG_INFO("[panorama] {} -> {}", name, fm4::PathText(path));
  g_dumps_written.fetch_add(1);
}

void WriteSpot(const std::filesystem::path& fpk, uint64_t frame) {
#if !FM4EVER_DEV_TOOLS
  (void)fpk, (void)frame;
  return;
#endif
  Spot s;
  {
    std::lock_guard lock(g_spot_mutex);
    s = g_spot;
  }
  if (!s.valid) return;
  std::filesystem::path json = fpk;
  json.replace_extension(".spot.json");
  std::string j = SpotJson(s);
  j.insert(2, fmt::format("  \"frame\": {},\n  \"fpk\": \"{}\",\n", frame, fm4::PathText(fpk.filename())));
  std::ofstream(json, std::ios::binary) << j;
  REXLOG_INFO("[panorama] spot of frame {}: {}", frame, fm4::PathText(json));
}

}  // namespace fm4::panorama

// CCarPresentation's Render (slot 0x160, r3 = the car's presentation): nothing while a panorama is
// drawn.
REX_HOOK_RAW(sub_82340F78) {
  if (g_hide_cars.load(std::memory_order_relaxed)) {
    ctx.r3.u64 = 0;
    return;
  }
  __imp__sub_82340F78(ctx, base);
}
