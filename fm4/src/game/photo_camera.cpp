// Photo mode free camera.
//
// FM4's photo camera (CCamPhotoMode, a CCamFree) is kept outside every car and wall, within 30 m of
// the car and at most 2 m above the ground: CCamPhotoMode::Update (sub_8268C708) runs a collision
// fixer after the free-camera movement - a sphere sweep against the track and every car's box
// grown by 0.5 m, a cylinder around the car, a ceiling and a floor - then the height clamp. The
// game has a developer switch for all of it: the command-line flag
// disablephotomodecollisiondetection sets CForzaCommandLineParameters+0xCDD (the static singleton
// at 0x82DC4570, returned by sub_8237CFD8: 0x82DC524D), which
// Update (0x8268C7E0) and the garage photo camera's collision (sub_824C7EE8, 0x824C7F6C) read in
// the retail build. FREE sets that byte around those two calls only (it is put back after), and
// lowers the photo camera's near clip (cam+0x110, 0.3 m: inside a cabin it cuts the wheel and the
// dash away) to fm4_photo_near_clip.
//
// Inside the car the game would draw only the exterior model's simplified interior, nearly black.
// The cockpit model is drawn for the driver camera alone: the per-view camera sync (sub_822CA758)
// passes camera slot 21 ("in cockpit", 0 for the photo camera) to
// CPresentationCamera::SetCameraInCockpit, whose deferred wrapper is sub_822B75C8 (flag in r4).
// FREE passes 1 there while the photo camera is in the cabin, a region around the driver's eye:
// the cockpit model hides the body, so with the camera above the bonnet or in the engine bay
// those would vanish. The car's box and the eye are read once, when CCamPhotoMode::Init
// (sub_8268DB90) has run, through the calls it and CCamDriver make; the car stands still while
// photo mode is open.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "game/aspect.h"
#include "game/camera_cuts.h"
#include "game/debug_camera.h"
#include "game/driver_view.h"
#include "game/loop_rate.h"
#include "game/panorama.h"

REXCVAR_DEFINE_BOOL(fm4_photo_free_camera, false, "FM4",
                    "Enhancement: the photo camera moves anywhere - through cars, walls and the "
                    "ground, and into the cockpit - with no distance or height limit. false = as on "
                    "the Xbox 360");
REXCVAR_DEFINE_DOUBLE(fm4_photo_near_clip, 0.1, "FM4",
                      "With fm4_photo_free_camera: the photo camera's near clip in metres, "
                      "0.01-0.3 (the game's 0.3 cuts the dash away inside a car; 0.1 = the cockpit "
                      "camera's)");
REXCVAR_DEFINE_BOOL(fm4_photo_cockpit_model, true, "FM4",
                    "With fm4_photo_free_camera: draw the car's cockpit model while the photo "
                    "camera is inside the car (false = the exterior model's simplified interior, "
                    "as the game would)");

REX_EXTERN(__imp__sub_8268C708);
REX_EXTERN(__imp__sub_8268DB90);
REX_EXTERN(__imp__sub_824C7EE8);
REX_EXTERN(__imp__sub_822CA758);
REX_EXTERN(__imp__sub_822B75C8);

namespace {

constexpr uint32_t kNoCollisionFlag = 0x82DC4570 + 0xCDD;  // CForzaCommandLineParameters+0xCDD
constexpr uint32_t kNearClip = 0x110;              // CCamFree near clip (float)
constexpr float kGameNearClip = 0.3f;
constexpr uint32_t kPosition = 0xA0;               // CCamFree position (vector)

constexpr uint32_t kTargetCar = 0x82357940;  // photo target -> &car (CCamPhotoMode::Init 0x8268DBC4)
// Car vtable: the world box (out r4: centre, right / up / forward axes, half extents; 0x8268DBD8)
// and the model bounds in car space (out r4: centre, half extents; CCamDriver::Update 0x8268CFD0).
constexpr uint32_t kCarBox = 0x40C;
constexpr uint32_t kCarBounds = 0xB8;
// [target+0x24] vtable: a camera point in car space (out r3, point r5, offset r6). Point 9 is the
// driver's eye, the one CCamDriver asks for (slot 27 sub_82682048, 0x82682074).
constexpr uint32_t kCameraPoint = 0x1C;
constexpr uint32_t kDriverEye = 9;

// The cabin around the driver's eye, in metres: wall to wall less a door panel, from the seat
// cushion to the headliner, from behind the seat back to the dash.
constexpr float kCabinSide = 0.1f;
constexpr float kCabinBelow = 0.6f;
constexpr float kCabinAbove = 0.3f;
constexpr float kCabinBehind = 0.5f;
constexpr float kCabinAhead = 0.6f;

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

// The photo target's car: its box in the world and the driver's eye.
struct Car {
  float centre[3];   // box centre (world)
  float axis[3][3];  // right, up, forward
  float half[3];     // half extents
  float eye[3];      // driver camera point: box axes, from the centre
};

struct PhotoCamera {
  bool clip_lowered = false;  // near clip set by FM4ever
  bool has_car = false;
  bool in_cockpit = false;    // cockpit model forced on
  Car car{};
};

std::mutex g_mutex;
std::unordered_map<uint32_t, PhotoCamera> g_cameras;  // photo cameras seen
thread_local uint32_t t_sync_camera = 0;  // game camera of the camera sync running on this thread

// The photo target's car, through the calls CCamPhotoMode::Init and CCamDriver make. Runs with its
// own registers; scratch lives on the guest stack below the hooked call's frame.
bool ReadCar(const PPCContext& parent, uint8_t* base, uint32_t target, Car* out) {
  PPCContext g{};
  g.r13 = parent.r13;
  g.fpscr = parent.fpscr;
  const uint32_t buffer = (parent.r1.u32 - 0x200) & ~0xFu;  // 0x60 bytes
  const auto call = [&](uint32_t fn, uint32_t r3, uint32_t r4, uint32_t r5 = 0, uint32_t r6 = 0) {
    std::memset(base + buffer, 0, 0x60);
    g.r1.u32 = buffer - 0x200;
    g.r3.u64 = r3;
    g.r4.u64 = r4;
    g.r5.u64 = r5;
    g.r6.u64 = r6;
    rex::runtime::ResolveIndirectFunction(fn)(g, base);
  };
  const auto method = [&](uint32_t object, uint32_t offset) {
    return Load32(base, Load32(base, object) + offset);
  };
  const auto vector = [&](uint32_t address, float v[3]) {
    for (int i = 0; i < 3; ++i) v[i] = LoadFloat(base, address + 4 * i);
  };

  call(kTargetCar, target, 0);
  const uint32_t car = g.r3.u32 ? Load32(base, g.r3.u32) : 0;
  if (!car) return false;
  call(method(car, kCarBox), car, buffer);
  vector(buffer, out->centre);
  for (int a = 0; a < 3; ++a) vector(buffer + 0x10 * (a + 1), out->axis[a]);
  vector(buffer + 0x40, out->half);
  call(method(car, kCarBounds), car, buffer);
  float bounds_centre[3];
  vector(buffer, bounds_centre);
  call(method(target + 0x24, kCameraPoint), buffer, target + 0x24, kDriverEye, buffer + 0x40);
  float eye[3];
  vector(g.r3.u32, eye);
  for (int i = 0; i < 3; ++i) {
    out->eye[i] = eye[i] - bounds_centre[i];
    if (!(out->half[i] > 0.0f && out->half[i] < 50.0f)) return false;
    if (!(std::fabs(out->eye[i]) < out->half[i])) return false;
  }
  return true;
}

// The camera inside the cabin: around the driver's eye, in the box's axes. Elsewhere inside the
// car the cockpit model is wrong - it hides the body (an invisible bonnet or engine cover).
bool InCabin(const Car& car, const uint8_t* base, uint32_t cam) {
  float d[3], p[3];
  for (int i = 0; i < 3; ++i) d[i] = LoadFloat(base, cam + kPosition + 4 * i) - car.centre[i];
  for (int a = 0; a < 3; ++a) {
    p[a] = d[0] * car.axis[a][0] + d[1] * car.axis[a][1] + d[2] * car.axis[a][2];
  }
  return std::fabs(p[0]) < car.half[0] - kCabinSide && p[1] > car.eye[1] - kCabinBelow &&
         p[1] < std::min(car.eye[1] + kCabinAbove, car.half[1]) &&
         p[2] > car.eye[2] - kCabinBehind && p[2] < car.eye[2] + kCabinAhead;
}

}  // namespace

// CCamPhotoMode::Init (r3 = the camera, r4 = the photo target).
REX_HOOK_RAW(sub_8268DB90) {
  const uint32_t cam = ctx.r3.u32;
  const uint32_t target = ctx.r4.u32;
  __imp__sub_8268DB90(ctx, base);
  const bool free = REXCVAR_GET(fm4_photo_free_camera);
  PhotoCamera camera;
  camera.has_car = free && ReadCar(ctx, base, target, &camera.car);
  std::lock_guard lock(g_mutex);
  if (g_cameras.size() > 64) g_cameras.clear();  // cameras come and go with photo sessions
  g_cameras[cam] = camera;
  const Car& car = camera.car;
  if (!free) {
    REXLOG_INFO("[photo] photo camera {:08X}: standard", cam);
  } else if (camera.has_car) {
    REXLOG_INFO("[photo] photo camera {:08X}: free; car half extents {:.2f} {:.2f} {:.2f} m, "
                "driver's eye {:.2f} {:.2f} {:.2f} m from the centre",
                cam, car.half[0], car.half[1], car.half[2], car.eye[0], car.eye[1], car.eye[2]);
  } else {
    REXLOG_WARN("[photo] photo camera {:08X}: free; car not read, the cockpit model stays off", cam);
  }
}

// CCamPhotoMode::Update (r3 = the camera).
REX_HOOK_RAW(sub_8268C708) {
  const uint32_t cam = ctx.r3.u32;
  const bool free = REXCVAR_GET(fm4_photo_free_camera);
  {
    std::lock_guard lock(g_mutex);
    PhotoCamera& camera = g_cameras[cam];
    if (free) {
      const double clip = REXCVAR_GET(fm4_photo_near_clip);
      StoreFloat(base, cam + kNearClip, float(clip < 0.01 ? 0.01 : clip > 0.3 ? 0.3 : clip));
      camera.clip_lowered = true;
    } else if (camera.clip_lowered) {
      StoreFloat(base, cam + kNearClip, kGameNearClip);  // FREE switched off in this session
      camera.clip_lowered = false;
    }
  }
  if (!free) {
    __imp__sub_8268C708(ctx, base);
    return;
  }
  const uint8_t old = base[kNoCollisionFlag];
  base[kNoCollisionFlag] = 1;
  __imp__sub_8268C708(ctx, base);
  base[kNoCollisionFlag] = old;
}

// The garage ("showroom") photo camera's collision (CUI4PhotoModeCamera): the same switch.
REX_HOOK_RAW(sub_824C7EE8) {
  if (!REXCVAR_GET(fm4_photo_free_camera)) {
    __imp__sub_824C7EE8(ctx, base);
    return;
  }
  const uint8_t old = base[kNoCollisionFlag];
  base[kNoCollisionFlag] = 1;
  __imp__sub_824C7EE8(ctx, base);
  base[kNoCollisionFlag] = old;
}

// The per-view camera sync (r3 = the view; its game camera is [[r3+4]+0xC], 0x822CA8E4). Also
// where a panorama capture puts its camera (game\panorama.h), and a camera cut goes with the
// pushed view (game\camera_cuts.h); and a view below 16:9 is made taller (game\aspect.h, after
// the panorama, whose faces keep their own FOV and aspect).
REX_HOOK_RAW(sub_822CA758) {
  fm4::panorama::OnCameraSync(ctx, base, ctx.r3.u32);
  fm4::debug_camera::OnCameraSync(ctx, base, ctx.r3.u32);
  fm4::camera_cuts::OnCameraSync(base, ctx.r3.u32);
  fm4::game::NoteRaceCamera(base, ctx.r3.u32);  // The race log, off by default
  const float previous_factor = fm4::aspect::OnCameraSync(base, ctx.r3.u32);
  const uint32_t previous = t_sync_camera;
  t_sync_camera = Load32(base, Load32(base, ctx.r3.u32 + 4) + 0xC);
  __imp__sub_822CA758(ctx, base);
  t_sync_camera = previous;
  fm4::aspect::OnCameraSyncEnd(previous_factor);
}

// CPresentationCameraDeferred::SetTrackSegCamera (r4 = the flag; the sync sets it for the TV
// camera types 12-14): on for a panorama's faces, which stand anywhere on the track like a TV
// camera.
REX_EXTERN(__imp__sub_822B83F0);
REX_HOOK_RAW(sub_822B83F0) {
  if (fm4::panorama::DrawingFace()) ctx.r4.u64 = 1;
  __imp__sub_822B83F0(ctx, base);
}

// CPresentationCameraDeferred::SetCameraInCockpit (r4 = the flag), from the camera sync. A
// panorama's faces are outside every car: off.
REX_HOOK_RAW(sub_822B75C8) {
  if (fm4::panorama::DrawingFace()) {
    ctx.r4.u64 = 0;
    __imp__sub_822B75C8(ctx, base);
    return;
  }
  const uint32_t cam = t_sync_camera;
  if (cam && (ctx.r4.u32 & 0xFF) == 0 && REXCVAR_GET(fm4_photo_free_camera) &&
      REXCVAR_GET(fm4_photo_cockpit_model)) {
    std::lock_guard lock(g_mutex);
    auto it = g_cameras.find(cam);
    if (it != g_cameras.end() && it->second.has_car) {
      PhotoCamera& camera = it->second;
      const bool inside = InCabin(camera.car, base, cam);
      if (inside != camera.in_cockpit) {
        REXLOG_INFO("[photo] camera {:08X} {} the cabin: cockpit model {}", cam,
                    inside ? "inside" : "outside", inside ? "on" : "off");
        camera.in_cockpit = inside;
      }
      if (inside) ctx.r4.u64 = 1;
    }
  }
  ctx.r4.u64 = fm4::driver_view::CockpitFlag(base, cam, ctx.r4.u32);
  __imp__sub_822B75C8(ctx, base);
}
