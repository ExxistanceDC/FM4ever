// Camera field of view (roadmap: cockpit FOV adjustment).
//
// FM4 has no FOV option: each driving camera's vertical FOV comes from Media\Camera\
// CameraSettings.ini, read once at boot, and reaches the view through ICamera::GetFOV (vtable
// +0x1C), whose result the camera manager stores at viewCam+0x100 (0x823898EC). The projection,
// the culling frustum, the LOD scale, motion blur and the speed FOV effect (CameraPhysics.xml,
// added on top in sub_82379E40) all follow that value, so replacing GetFOV's result changes all of
// them, live. Two implementations serve the driving cameras:
//   sub_826815A8  cockpit family: cam+0xE0 (radians), x CockpitCam\FOVRatio ([0x82D70E4C]) when
//                 the split-screen byte cam+0x100 is set. Shared with the wheel, side and rear-view
//                 cameras, which keep the game's value (the mirror must not change).
//   sub_823897A0  chase cameras: settings [cam+0xA0]+0x1C (degrees) x pi/180, x FollowCam\
//                 SplitScreen\FOVRatio ([0x82D70E98]) when cam+0xA4 is set.
// The camera is told apart by its vtable (factory sub_82691EF8). Photo mode, the TV / replay and
// the free cameras have other GetFOV implementations and are untouched; multiscreen still
// overrides the result afterwards (sub_822AA6D0).
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numbers>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "game/aspect.h"

REXCVAR_DEFINE_INT32(fm4_fov_cockpit, 0, "FM4",
                     "Vertical field of view of the cockpit camera in degrees (20-120); 0 = the "
                     "game's (62)")
    .range(0, 120);
REXCVAR_DEFINE_INT32(fm4_fov_hood, 0, "FM4",
                     "Vertical field of view of the hood camera in degrees (20-120); 0 = the "
                     "game's (66)")
    .range(0, 120);
REXCVAR_DEFINE_INT32(fm4_fov_bumper, 0, "FM4",
                     "Vertical field of view of the bumper camera in degrees (20-120); 0 = the "
                     "game's (53)")
    .range(0, 120);
REXCVAR_DEFINE_INT32(fm4_fov_chase, 0, "FM4",
                     "Vertical field of view of both chase cameras in degrees (20-120); 0 = the "
                     "game's (54)")
    .range(0, 120);

// The cockpit view's near planes. The cockpit camera has two, both 0.1 m in the game: the
// world's, Driver\CamNearClip ([0x82D71144], returned by CCamDriver's vtable slot 8,
// sub_82691C60), and the car's own, carattribs.xml CockpitNearPlane (CCarModel+0x194, returned
// by CCarPresentation::GetCockpitNearPlane, sub_82957628), which the cockpit-model draw
// (sub_8291CA68) puts into the projection's depth terms. A view wider than the game's 62
// degrees at 16:9 - a higher COCKPIT FOV, or Hor+ on a wide screen - reaches trim close to the
// eye at steep angles: the Horizon-ported F12berlinetta's driver-side roof rail is 0.092-0.100
// m away in the top-left corner at 80 degrees and 21:9 and was cut away (FM4's California has
// 0.113 m there). Both near planes therefore shrink so that the near plane's half-width stays
// as at 62 degrees / 16:9: unchanged at the game's view, about half at 80 degrees / 21:9. They
// shrink together, so the cockpit and the world keep one depth mapping, as in the game.
REXCVAR_DEFINE_DOUBLE(fm4_cockpit_near_clip, 0.0, "FM4",
                      "Both near planes of the cockpit view in metres (0.01-0.3), a diagnostic; 0 = "
                      "the game's 0.1, made nearer as the view gets wider than 62 degrees at 16:9");

REX_EXTERN(__imp__sub_826815A8);
REX_EXTERN(__imp__sub_823897A0);
REX_EXTERN(__imp__sub_82691C60);
REX_EXTERN(__imp__sub_82957628);

namespace {

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

enum Camera { kCockpit, kHood, kBumper, kChaseNear, kChaseFar, kCameraCount };
constexpr const char* kCameraNames[kCameraCount] = {"cockpit", "hood", "bumper", "chase near",
                                                    "chase far"};

// GetFOV's result (f1, radians) replaced by `degrees` (vertical), with the game's split-screen
// ratio when the camera is in a split view; 0 keeps the game's value.
void Override(PPCContext& ctx, const uint8_t* base, Camera camera, int32_t degrees, bool split,
              uint32_t ratio_address) {
  if (degrees <= 0) return;
  degrees = std::clamp(degrees, 20, 120);
  const float game = float(ctx.f1.f64);
  const float ratio = split ? std::bit_cast<float>(Load32(base, ratio_address)) : 1.0f;
  ctx.f1.f64 = double(float(degrees) * (std::numbers::pi_v<float> / 180.0f) * ratio);
  // Logged when a camera's setting first applies and when it changes.
  static std::atomic<int32_t> logged[kCameraCount] = {};
  if (logged[camera].exchange(degrees) != degrees) {
    REXLOG_INFO("[fov] {}: {:.1f} -> {} degrees{}", kCameraNames[camera],
                game * (180.0f / std::numbers::pi_v<float>), degrees,
                split ? " (split screen, x the game's ratio)" : "");
  }
}

// The cockpit camera's vertical FOV in degrees as GetFOV last returned it (the game's or FM4ever's).
std::atomic<float> g_cockpit_fov{62.0f};

// A cockpit near plane for the game's `game` metres.
float CockpitNear(float game) {
  const double forced = REXCVAR_GET(fm4_cockpit_near_clip);
  if (forced > 0.0) return std::clamp(float(forced), 0.01f, 0.3f);
  constexpr float kHalfRadians = std::numbers::pi_v<float> / 360.0f;  // degrees -> half angle
  // CameraPhysics.xml widens DriverCam by up to 8 degrees at speed, on top of GetFOV.
  constexpr float kSpeedFov = 8.0f;
  const float stock = std::tan((62.0f + kSpeedFov) * kHalfRadians) * (16.0f / 9.0f);
  const float fov = std::min(g_cockpit_fov.load(std::memory_order_relaxed) + kSpeedFov, 170.0f);
  const float k = fm4::aspect::Factor();
  if (k < 0.999f) {
    // A taller view (game\aspect.h): the half-width stays 16:9's and the corners reach further up
    // and down, so the near plane shrinks with the corner's distance from the view's centre.
    const float stock_corner = std::tan((62.0f + kSpeedFov) * kHalfRadians) *
                               std::hypot(16.0f / 9.0f, 1.0f);
    const float corner = std::tan(fov * kHalfRadians) * std::hypot(16.0f / 9.0f, 1.0f / k);
    return std::clamp(game * stock_corner / corner, std::min(game, 0.02f), game);
  }
  const float now = std::tan(fov * kHalfRadians) * (16.0f / 9.0f) * k;
  return std::clamp(game * stock / now, std::min(game, 0.02f), game);
}

// Logged when a near plane first differs from the game's and when it changes by a millimetre.
void LogNear(std::atomic<int>& logged, const char* what, float game, float value) {
  const int mm = int(value * 1000.0f + 0.5f);
  if (mm != int(game * 1000.0f + 0.5f) && logged.exchange(mm) != mm) {
    REXLOG_INFO("[fov] {} near plane: {:.3f} -> {:.3f} m", what, game, value);
  }
}

}  // namespace

// ICamera::GetFOV of the cockpit family (r3 = camera) -> f1.
REX_HOOK_RAW(sub_826815A8) {
  const uint32_t cam = ctx.r3.u32;
  __imp__sub_826815A8(ctx, base);
  Camera camera;
  int32_t degrees;
  switch (Load32(base, cam)) {
    case 0x82004D0C:  // Camera::CCamDriver (DriverCam, type 2)
      camera = kCockpit;
      degrees = REXCVAR_GET(fm4_fov_cockpit);
      break;
    case 0x82004E44:  // Camera::CCamHood (type 3)
      camera = kHood;
      degrees = REXCVAR_GET(fm4_fov_hood);
      break;
    case 0x82004B7C:  // Camera::CCamBumperHigh (type 4)
      camera = kBumper;
      degrees = REXCVAR_GET(fm4_fov_bumper);
      break;
    default:  // wheel, side, rear view: the game's
      return;
  }
  Override(ctx, base, camera, degrees, base[cam + 0x100] != 0, 0x82D70E4C);
  if (camera == kCockpit) {
    g_cockpit_fov.store(float(ctx.f1.f64) * (180.0f / std::numbers::pi_v<float>),
                        std::memory_order_relaxed);
  }
}

// CCamDriver's near clip, the world's near plane in the cockpit view (vtable slot 8) -> f1.
REX_HOOK_RAW(sub_82691C60) {
  __imp__sub_82691C60(ctx, base);
  const float game = float(ctx.f1.f64);
  const float value = CockpitNear(game);
  ctx.f1.f64 = double(value);
  static std::atomic<int> logged{0};
  LogNear(logged, "cockpit camera", game, value);
}

// CCarPresentation::GetCockpitNearPlane (r3 = car presentation), the cockpit model's -> f1.
REX_HOOK_RAW(sub_82957628) {
  __imp__sub_82957628(ctx, base);
  const float game = float(ctx.f1.f64);
  const float value = CockpitNear(game);
  ctx.f1.f64 = double(value);
  static std::atomic<int> logged{0};
  LogNear(logged, "cockpit model", game, value);
}

// ICamera::GetFOV of the chase cameras (r3 = camera) -> f1.
REX_HOOK_RAW(sub_823897A0) {
  const uint32_t cam = ctx.r3.u32;
  __imp__sub_823897A0(ctx, base);
  Camera camera;
  switch (Load32(base, cam)) {
    case 0x820049F4:  // Camera::CCamFollowLow (FollowCam, type 0)
      camera = kChaseNear;
      break;
    case 0x82004C8C:  // Camera::CCamFollowHigh (FollowCam2, type 1)
      camera = kChaseFar;
      break;
    default:
      return;
  }
  Override(ctx, base, camera, REXCVAR_GET(fm4_fov_chase), base[cam + 0xA4] != 0, 0x82D70E98);
}
