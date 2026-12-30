#include "game/aspect.h"
#include "app/dev_tools.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "app/user_settings.h"
#include "game/debug_camera.h"
#include "game/extreme_camera.h"
#include "game/loop_rate.h"
#include "game/panorama.h"
#include "gpu/render_rate.h"

// "display" by default: players only reach PC DISPLAY after the first race, so the first
// impression should already fit their screen.
REXCVAR_DEFINE_STRING(fm4_aspect_ratio, "display", "FM4",
                      "Aspect of the 3D view in races: 16:9 (as on the Xbox 360), display (the "
                      "window's or the display's shape), or a ratio such as 21:9, 32:9, 2.39 or "
                      "3440x1440. Wider views see more at the sides (Hor+), narrower ones down to "
                      "4:3 more above and below (Vert+); the menus as fm4_aspect_menu_scenes "
                      "says, the race HUD as fm4_hud_width says. Needs the native renderer "
                      "presenting");
REXCVAR_DEFINE_BOOL(fm4_aspect_menu_scenes, true, "FM4",
                    "The menus fill the screen's shape: on a wider screen their full-screen 3D "
                    "scenes (the career home's car, the dealership, Autovista) are as wide as "
                    "races and the 2D screens laid out wide; on a taller one (below 16:9) their "
                    "3D scenes are taller, their 2D layer at its 16:9 size in the middle and "
                    "full-screen pictures zoomed to the screen's height. false = 16:9, as on the "
                    "Xbox 360");
REXCVAR_DEFINE_STRING(fm4_hud_width, "full", "FM4",
                      "Ultrawide: where the race HUD sits on a wider screen - full (its parts at "
                      "the screen's edges), 16:9 (a centred 16:9 strip, as on the Xbox 360), or a "
                      "ratio such as 21:9 (a centred area that wide); on a taller screen (below "
                      "16:9) full keeps its parts at the top and bottom edges, 16:9 in the centred "
                      "16:9 band");
REXCVAR_DEFINE_BOOL(fm4_aspect_motion_blur, true, "FM4",
                    "Ultrawide: the motion blur's reprojection uses the widened aspect (false = "
                    "the game's fixed 16:9, for comparison)");
REXCVAR_DEFINE_INT32(fm4_aspect_fade_in_ms, 1000, "FM4",
                     "Ultrawide: how long the sides of the race view take to fade in from black "
                     "when a loading screen is dismissed");
REXCVAR_DEFINE_INT32(fm4_aspect_fade_out_ms, 500, "FM4",
                     "Ultrawide: how long the sides of the race view take to fade to black when a "
                     "loading screen appears");

REX_EXTERN(__imp__sub_822B5E08);
REX_EXTERN(__imp__sub_824E41B8);
REX_EXTERN(__imp__sub_824E4258);
REX_EXTERN(__imp__sub_824BC4D0);
REX_EXTERN(__imp__sub_824BC588);
REX_EXTERN(__imp__sub_825422F0);
REX_EXTERN(__imp__sub_82542358);
REX_EXTERN(__imp__sub_82547D08);

// Loading screens stay 16:9, as on the Xbox 360. The race camera already runs behind them (the
// welcome, "how to play" and race-loading screens). While one is up the sides of a wide view fade
// to black, and once they are black the camera is not widened; when the last is dismissed (the
// car rolling to the line) the camera widens at once and the sides fade in. The switches between
// the 16:9 and the wide camera thus happen behind the loading screen with black sides, where the
// frame or two the presentation may lag behind the camera does not show. The screens are the
// ForzaUI::CLoading* classes: constructors of the three bases CLoadingDynamic (sub_824E41B8; the
// race-loading screens: career, free play, controller, initial experience, ...), CLoading
// (sub_824BC4D0) and CBaseLoading (sub_825422F0), their destructors (sub_824E4258, sub_824BC588,
// sub_82542358), and the method every loading class shares at vtable slot 8 (sub_82547D08), which
// runs once when the screen is dismissed and the race starts.
// A race's start is the exception: once the session is handed over the race
// loading screen fades out to black, the race comes up from the black, and the screen is dismissed
// only 1.5 s later, as the car rolls to the line; kept 16:9 until then, the race showed
// pillarboxed, then zoomed out in one frame and its sides faded in. So at the hand-over
// (OnSessionHandedOver) the camera widens and the sides are shown at once: the frames up to the
// black are laid out by the renderer as the loading screen (wide, its sides its own, the side fade
// not applied), so neither switch shows. A replay's (the benchmark's) loading screen fades out over
// the replay already running behind it rather than to black; it takes the
// same rule: its switch falls one frame into the fade-out, behind the
// still nearly opaque panel, and the replay comes up wide. Not when the frames are not in the
// loading layout (fm4_aspect_menu_scenes off, the "how to play" screens): there the rule above.
namespace {
using Clock = std::chrono::steady_clock;

std::mutex g_loading_mutex;
std::set<uint32_t> g_loading_screens;  // shown and not dismissed yet
// The sides' fade: from `from` at `since` towards 0 while a loading screen is up, else 1.
struct SideFade {
  float from = 1.0f;
  bool loading = false;
  Clock::time_point since{};
};
SideFade g_side_fade;  // under g_loading_mutex

float SideFadeAt(const SideFade& fade, Clock::time_point now) {
  const int32_t ms =
      fade.loading ? REXCVAR_GET(fm4_aspect_fade_out_ms) : REXCVAR_GET(fm4_aspect_fade_in_ms);
  const float target = fade.loading ? 0.0f : 1.0f;
  const float elapsed = std::chrono::duration<float, std::milli>(now - fade.since).count();
  const float t = ms > 0 ? std::clamp(elapsed / float(ms), 0.0f, 1.0f) : 1.0f;
  return fade.from + (target - fade.from) * t * t * (3.0f - 2.0f * t);
}

void LoadingScreen(uint32_t screen, bool shown, const char* what) {
  std::lock_guard lock(g_loading_mutex);
  const bool changed = shown ? g_loading_screens.insert(screen).second
                             : g_loading_screens.erase(screen) != 0;
  const bool loading = !g_loading_screens.empty();
  if (changed && loading != g_side_fade.loading) {
    const auto now = Clock::now();
    g_side_fade = {SideFadeAt(g_side_fade, now), loading, now};
    REXLOG_INFO("[aspect] loading screen {:08X} {}: the sides of wide views fade {}", screen, what,
                loading ? "to black" : "in");
  }
}

// Photo mode is 16:9 too: its BigShot capture tiles the camera's projection into a 16:9 3840x2160
// image, which would hold the widened view squeezed (3.3-3.4). It is the
// view camera of type 18 (EnterPhotoMode's functor sub_825A2A00 switches the view to it); while it
// is, it counts as a 16:9 screen like a loading screen, under this id.
constexpr uint32_t kPhotoModeScreen = 18;
constexpr uint32_t kPhotoModeCamera = 18;

// Behind a loading screen, once the sides are black: the camera stays 16:9.
bool CameraAt16x9() {
  std::lock_guard lock(g_loading_mutex);
  return g_side_fade.loading && SideFadeAt(g_side_fade, Clock::now()) <= 0.0f;
}

// The race's start (above): the last presented frame was in the renderer's loading layout.
std::atomic<bool> g_loading_layout_presented{false};
// Set at a hand-over that widened the camera, until the first wide camera sync logs its frame.
std::atomic<bool> g_handover_logged{true};

// FM4_DEBUG_HANDOVER_WIDE=off: the camera waits for the dismissal at a race's or a replay's start
// too (the rule before fault 18), for comparison.
bool HandOverRuleOff() {
  static const bool off = [] {
    const char* value = FM4_DEV_GETENV("FM4_DEBUG_HANDOVER_WIDE");
    return value && std::string_view(value) == "off";
  }();
  return off;
}
}  // namespace

// Which frames are wide, exactly. The camera sync runs on the game thread; the camera calls it
// makes are deferred to the game's render thread, which runs them at the start of the frame it
// builds (CPresentationCamera::SetAspectRatio, sub_828D5208, on the view's camera object),
// then swaps (sub_8237F598, hooked in gpu\survey.cpp); the GPU thread executes that frame ~20
// ms later (two camera updates per 30 fps intro frame, then the render thread's swap, then the
// GPU's). So the render thread notes per frame the factor its main camera got, and its swaps
// queue the frame numbers; the GPU thread takes one per swap and so knows which render frame
// it executes - the presentation and the HUD squeeze follow the camera to the frame.
namespace {
constexpr uint32_t kFrameSlots = 16;
std::atomic<float> g_frame_factor[kFrameSlots];  // by render frame
// By render frame: widened by a menu 3D scene's camera. Its 2D layer
// stays in the 16:9 strip (the career home's menu fades out anyway).
std::atomic<bool> g_frame_menu[kFrameSlots];
// By render frame: the menu scene is PAINT CAR's (its camera's 1280x719 viewport).
std::atomic<bool> g_frame_paint[kFrameSlots];
// By render frame: the world's mode as the render thread began it, plus 1 (0, the slots' start
// value, reads as -1: no world; FrameWorldMode).
std::atomic<int32_t> g_frame_world_mode[kFrameSlots];
// By render frame: the camera's type then, plus 1 (0: not known; FrameCamera), and the last one a camera sync had.
std::atomic<int32_t> g_frame_camera[kFrameSlots];
std::atomic<int32_t> g_camera_type{0};
// Until when (Clock ticks) menu scenes stay 16:9: a frame's 2D layer brought a full-screen picture
// (fm4::aspect::OnMenuPicture) - the title menu's background, which widening would stretch.
std::atomic<int64_t> g_menu_picture_until{0};
std::atomic<uint32_t> g_render_frame{0};         // the render thread's swaps so far
std::atomic<uint32_t> g_wide_bits{0};    // the widened aspect the game thread last set (float bits)
std::atomic<uint32_t> g_main_camera{0};  // the camera object that got it
std::mutex g_swap_mutex;
std::deque<uint32_t> g_swapped_frames;   // render frames swapped, not yet presented
uint32_t g_gpu_frame = 0;                // GPU thread: its swaps so far
int64_t g_frame_offset = 0;              // render frame - GPU frame
bool g_frame_offset_known = false;
}  // namespace

namespace {
bool CameraProbe();
void Probe(const char* what, uint32_t lr, uint32_t camera, float value);
}  // namespace

// Menu 3D scenes: the career home's car in its scenery, the dealership, Autovista. Their
// camera is set on the render thread by sub_824BBF20 (the UI's counterpart of the race camera
// sync; called from sub_822AD7B8 and sub_824C80E8): from a parameter block (r31) it takes
// FOV, near and far, and the aspect from the viewport at +0x60 ({x, y, w, h}), then calls
// SetAspectRatio, which returns to 0x824BC044 (camera probe, the only 16:9 camera of the
// menus). Full-screen ones are widened like a race view, and the frame is presented wide.
constexpr uint32_t kMenuCameraCall = 0x824BC044;
constexpr uint32_t kMenuCameraViewport = 0x60;
constexpr uint32_t kMenuCameraFov = 0x50;
constexpr uint32_t kPaintCameraHeight = 719;
constexpr float kPaintCameraFov = 45.0f;

namespace {
uint32_t LoadParam(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

// Whether the menu camera in parameter block `params` (its FOV `fov` as the game
// set it) is a full-screen menu scene's, and whether it is PAINT CAR's. PAINT
// CAR's scenes (its part pages and the colour picker) have a 1280x719 viewport
// (aspect 1.7803, from the same caller); the colour picker's car is full-screen
// like the career home's, so it is widened too. The colour picker's first frame
// has no 1280x719 camera yet: the scene's camera runs once at 1280x720 with its
// own FOV, 45 (the player's settings, render frame 8958, then 1280x719 at 45 and
// 36.75), in a frame after PAINT BODY's, which run no menu camera. A menu
// scene's first frame with that camera counts as PAINT CAR's too. (The career
// home's first frame back from a dealership screen keeps its FOV, about 26.7.)
bool MenuSceneCamera(const uint8_t* base, uint32_t params, float fov, bool* paint) {
  const uint32_t w = LoadParam(base, params + kMenuCameraViewport + 8);
  const uint32_t h = LoadParam(base, params + kMenuCameraViewport + 0xC);
  const uint32_t frame = g_render_frame.load(std::memory_order_relaxed);
  const bool scene_start = !g_frame_menu[(frame + kFrameSlots - 1) % kFrameSlots].load(
      std::memory_order_relaxed);
  *paint = w == 1280 && (h == kPaintCameraHeight ||
                         (h == 720 && fov == kPaintCameraFov && scene_start));
  return w == 1280 && (h == 720 || *paint);
}

// The garage (showroom) photo mode stays 16:9, as race photo mode does (kPhotoModeCamera):
// its photo is the 1280x720 frame (the standard size; BigShot tiles the camera's own
// projection into 3840x2160), so a taller or a wider camera would save the car flatter (10
// % at 16:10) or squeezed (21:9). Its camera, CUI4PhotoModeCamera, fills the menu camera's
// parameter block as any menu scene's does (sub_824BBF20 from 0x822AD830, 1280x720, FOV
// 45, near 0.1: camera probe, CARS > TAKE PHOTO) and runs every game frame while photo
// mode is up (gpu\render_rate.cpp), so a short hold covers a frame's gap without keeping
// the scene after it 16:9 for long. Shown at 16:9 (bars), as race photo mode; from its
// first frame, as photo mode adds several renders into its picture (the double image).
constexpr int64_t kGaragePhotoHoldMs = 100;
bool GaragePhotoMode() {
  const bool on = fm4::gpu::GaragePhotoCameraRan(kGaragePhotoHoldMs);
  static std::atomic<bool> was{false};
  if (was.exchange(on, std::memory_order_relaxed) != on && fm4::aspect::Factor() != 1.0f) {
    REXLOG_INFO("[aspect] the garage photo mode {}", on ? "entered: its camera at 16:9, as race photo mode"
                                                         : "left");
  }
  return on;
}

// A menu scene's camera below 16:9: made taller - its
// vertical FOV widened so its horizontal angle stays 16:9's, its aspect k as wide, the frame
// taller by k - as the race's taller view. Decided in sub_824BBF20's hook for the call, used by
// the SetAspectRatio it makes (render thread): 1 = not taller. t_menu_fov: the call's FOV as the
// game (or the extreme / debug camera) set it, degrees; < 0 outside a call.
thread_local float t_menu_tall = 1.0f;
thread_local float t_menu_fov = -1.0f;
}  // namespace

REX_EXTERN(__imp__sub_828D5208);
REX_HOOK_RAW(sub_828D5208) {
  const uint32_t camera = ctx.r3.u32;
  const float aspect = float(ctx.f1.f64);
  if (CameraProbe()) Probe("render SetAspectRatio", uint32_t(ctx.lr), camera, aspect);
  if (uint32_t(ctx.lr) == kMenuCameraCall && REXCVAR_GET(fm4_aspect_menu_scenes)) {
    // On entry r31 is still the caller's: the parameter block.
    const uint32_t params = ctx.r31.u32;
    const bool picture = Clock::now().time_since_epoch().count() <
                         g_menu_picture_until.load(std::memory_order_relaxed);
    const float k = CameraAt16x9() || picture || GaragePhotoMode() ? 1.0f : fm4::aspect::Factor();
    const uint32_t frame = g_render_frame.load(std::memory_order_relaxed);
    // The FOV as set before a taller camera's (sub_824BBF20's hook) - the PAINT CAR test's 45.
    const float fov = t_menu_fov >= 0.0f ? t_menu_fov
                                         : std::bit_cast<float>(LoadParam(base, params + kMenuCameraFov));
    bool paint = false;
    const bool scene = MenuSceneCamera(base, params, fov, &paint);
    static const bool debug_paint = FM4_DEV_GETENV("FM4_DEBUG_PAINT_FRAMES") != nullptr;
    if (debug_paint) {
      REXLOG_INFO("[paint camera] render frame {}: menu camera {}x{} fov {:.3f} (factor {:.3f}){}",
                  frame, LoadParam(base, params + kMenuCameraViewport + 8),
                  LoadParam(base, params + kMenuCameraViewport + 0xC), fov,
                  t_menu_tall < 0.999f ? t_menu_tall : k, paint ? ", PAINT CAR's" : "");
    }
    if (scene) {
      const uint32_t slot = frame % kFrameSlots;
      g_frame_menu[slot].store(true, std::memory_order_relaxed);
      // Any of the frame's menu cameras being PAINT CAR's makes it a PAINT CAR frame.
      if (paint) g_frame_paint[slot].store(true, std::memory_order_relaxed);
      if (k > 1.001f) {
        ctx.f1.f64 = double(aspect * k);
        g_frame_factor[slot].store(k, std::memory_order_release);
      } else if (t_menu_tall < 0.999f) {
        // Below 16:9: the taller camera its FOV was set for (sub_824BBF20's hook).
        ctx.f1.f64 = double(aspect * t_menu_tall);
        g_frame_factor[slot].store(t_menu_tall, std::memory_order_release);
      }
    }
    __imp__sub_828D5208(ctx, base);
    return;
  }
  // A guard for a menu scene whose camera does not come through sub_824BBF20 (none is known): a
  // 16:9 camera of another caller in a frame a menu scene's camera made taller would be shown
  // stretched. Logged once per caller, so a player's log names it.
  if (std::abs(aspect - 16.0f / 9.0f) < 0.01f) {
    const uint32_t frame = g_render_frame.load(std::memory_order_relaxed);
    auto taller = [](uint32_t f) {
      const uint32_t slot = f % kFrameSlots;
      return g_frame_menu[slot].load(std::memory_order_relaxed) &&
             g_frame_factor[slot].load(std::memory_order_relaxed) < 0.999f;
    };
    if (taller(frame) || taller(frame + kFrameSlots - 1)) {
      static std::mutex mutex;
      static std::set<uint32_t> logged;
      std::lock_guard lock(mutex);
      if (logged.size() < 16 && logged.insert(uint32_t(ctx.lr)).second) {
        REXLOG_WARN("[aspect] a 16:9 camera from {:08X} (camera {:08X}) in a taller menu frame: not "
                    "made taller, it shows stretched", uint32_t(ctx.lr), camera);
      }
    }
  }
  const uint32_t bits = std::bit_cast<uint32_t>(aspect);
  const uint32_t wide = g_wide_bits.load(std::memory_order_relaxed);
  if (wide && bits == wide) g_main_camera.store(camera, std::memory_order_relaxed);
  if (camera == g_main_camera.load(std::memory_order_relaxed)) {
    g_frame_factor[g_render_frame.load(std::memory_order_relaxed) % kFrameSlots].store(
        bits == wide ? aspect / (16.0f / 9.0f) : 1.0f, std::memory_order_release);
  }
  __imp__sub_828D5208(ctx, base);
}

std::atomic<size_t> g_render_thread{0};      // std::hash of the render thread's id
std::atomic<float> g_game_thread_factor{1.0f};  // the last main-view camera sync's factor

void fm4::aspect::OnRenderSwap() {
  g_render_thread.store(std::hash<std::thread::id>{}(std::this_thread::get_id()),
                        std::memory_order_relaxed);
  const uint32_t frame = g_render_frame.load(std::memory_order_relaxed);
  {
    std::lock_guard lock(g_swap_mutex);
    g_swapped_frames.push_back(frame);
    // Swaps the GPU thread never takes (no native renderer presenting): keep only the newest.
    if (g_swapped_frames.size() > kFrameSlots / 2) g_swapped_frames.pop_front();
  }
  // The next frame is 16:9 until its main camera says otherwise.
  g_frame_menu[(frame + 1) % kFrameSlots].store(false, std::memory_order_relaxed);
  g_frame_paint[(frame + 1) % kFrameSlots].store(false, std::memory_order_relaxed);
  g_frame_factor[(frame + 1) % kFrameSlots].store(1.0f, std::memory_order_relaxed);
  g_frame_world_mode[(frame + 1) % kFrameSlots].store(fm4::gpu::GameWorldMode() + 1,
                                                      std::memory_order_relaxed);
  g_frame_camera[(frame + 1) % kFrameSlots].store(g_camera_type.load(std::memory_order_relaxed),
                                                  std::memory_order_relaxed);
  g_render_frame.store(frame + 1, std::memory_order_release);
}

// Mid-asm hook (fm4\config\hooks.toml) after `lfs f28` at 0x82882834 in the motion blur's
// reprojection setup (sub_828826B8): its projection's x scale is y scale * f28 = 0.5625, a fixed
// 16:9; a widened view needs 0.5625 / k, and so does a taller one (k < 1: its projection's y scale
// is the taller FOV's). On the render thread the frame's own factor applies, on another thread the
// last main-view camera sync's.
void FM4MotionBlurAspect(PPCRegister& f28) {
  const bool render_thread = std::hash<std::thread::id>{}(std::this_thread::get_id()) ==
                             g_render_thread.load(std::memory_order_relaxed);
  static std::once_flag logged;
  std::call_once(logged, [render_thread] {
    REXLOG_INFO("[aspect] motion blur projection set up on the {} thread",
                render_thread ? "render" : "game (not render)");
  });
  const float k =
      render_thread
          ? g_frame_factor[g_render_frame.load(std::memory_order_relaxed) % kFrameSlots].load(
                std::memory_order_acquire)
          : g_game_thread_factor.load(std::memory_order_relaxed);
  if (k > 0.0f && std::abs(k - 1.0f) > 0.001f && REXCVAR_GET(fm4_aspect_motion_blur)) {
    f28.f64 = double(float(f28.f64) / k);
  }
}

REX_HOOK_RAW(sub_824E41B8) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_824E41B8(ctx, base);
  LoadingScreen(screen, true, "created");
}
REX_HOOK_RAW(sub_824BC4D0) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_824BC4D0(ctx, base);
  LoadingScreen(screen, true, "created");
}
REX_HOOK_RAW(sub_825422F0) {
  const uint32_t screen = ctx.r3.u32;
  __imp__sub_825422F0(ctx, base);
  LoadingScreen(screen, true, "created");
}
REX_HOOK_RAW(sub_82547D08) {
  LoadingScreen(ctx.r3.u32, false, "dismissed");
  __imp__sub_82547D08(ctx, base);
}
REX_HOOK_RAW(sub_824E4258) {
  LoadingScreen(ctx.r3.u32, false, "destroyed");
  __imp__sub_824E4258(ctx, base);
}
REX_HOOK_RAW(sub_824BC588) {
  LoadingScreen(ctx.r3.u32, false, "destroyed");
  __imp__sub_824BC588(ctx, base);
}
REX_HOOK_RAW(sub_82542358) {
  LoadingScreen(ctx.r3.u32, false, "destroyed");
  __imp__sub_82542358(ctx, base);
}

namespace {

uint32_t LoadBe32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

// Photo mode in or out: the view's camera (the per-view record: CamMgr at +4, viewport at +8; the
// camera's type at +8) is photo mode's. Leaving is taken after 30 calls of the aspect hook with
// another camera in a row (two a sync), so a stray frame does not flip it.
// Photo mode's camera is 16:9 from its first sync, not after the side fade a loading screen gets:
// photo mode builds its picture from several renders as it is entered (an accumulation, copied
// into the frame each frame until X refocuses), and the renders made while the sides were still
// fading were widened - a squeezed picture averaged with a 16:9 one, the double image.
// Game thread (the camera sync).
bool g_photo = false;
int g_photo_others = 0;
constexpr int kPhotoLeaveCalls = 30;

bool PhotoCameraIn(const uint8_t* base, uint32_t viewport) {
  const uint32_t camera = LoadBe32(base, viewport - 4);
  return camera && camera < 0xA0000000u && LoadBe32(base, camera + 8) == kPhotoModeCamera;
}

// The taller view: the factor below 16:9 the camera sync running on this thread gives
// its view (1 = none), decided as it starts (fm4::aspect::OnCameraSync). Its two reads of the
// view's FOV (sub_822EC390 from 0x822CA7C4 and 0x822CAA48: the deferred SetFOV and the renderer's
// camera state) get the taller FOV, its two aspect calls the narrower aspect.
thread_local float t_sync_factor = 1.0f;
// The CamMgr the last sync made taller, and by how much: the view update reads the same FOV again
// after the sync (sub_822EC390 from 0x826E2E70 in sub_826E2B20 and 0x826DB420 in sub_826DB380),
// into the {matrix, near, far, FOV} it hands its scene ([r26+0xA0], sub_822B0450), which culls
// and streams for that camera - it gets the taller FOV too.
std::atomic<uint32_t> g_tall_camera{0};
std::atomic<float> g_tall_camera_factor{1.0f};
std::atomic<float> g_tall_logged{1.0f};
constexpr uint32_t kSyncFovReads[] = {0x822CA7C8, 0x822CAA4C};
constexpr uint32_t kSceneFovReads[] = {0x826E2E74, 0x826DB424};

// The vertical FOV (radians) that shows a 16:9 view's horizontal angle at `k` x 16:9.
float TallerFov(float radians, float k) {
  return std::min(2.0f * std::atan(std::tan(radians * 0.5f) / k), 3.0f);
}

}  // namespace

namespace fm4::aspect {

namespace {

// Return addresses of the two calls in the per-view camera sync (sub_822CA758): the camera's
// SetAspectRatio, and the camera state the renderer reads.
constexpr uint32_t kCameraSyncCalls[] = {0x822CA7FC, 0x822CAA5C};
constexpr float kXbox360Aspect = 16.0f / 9.0f;
constexpr float kNarrowestFactor = 0.75f;  // 4:3

std::atomic<float> g_factor{1.0f};
std::atomic<int64_t> g_factor_checked{0};  // Clock ticks
std::atomic<int64_t> g_last_wide{0};       // Clock ticks of the last widened camera
std::atomic<float> g_last_k{1.0f};         // the factor the last widened camera used

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

// "16:9", "21:9", "3440x1440", "2.39", "display"; 0 = not understood.
float ParseAspect(std::string text) {
  for (auto& c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
  if (text.empty() || text == "off" || text == "default") return kXbox360Aspect;
  if (text == "display" || text == "match display") return fm4::settings::OutputAspect();
  const size_t sep = text.find_first_of(":x/");
  if (sep != std::string::npos) {
    double w = 0, h = 0;
    std::from_chars(text.data(), text.data() + sep, w);
    std::from_chars(text.data() + sep + 1, text.data() + text.size(), h);
    return w > 0 && h > 0 ? float(w / h) : 0.0f;
  }
  double value = 0;
  std::from_chars(text.data(), text.data() + text.size(), value);
  return float(value);
}

}  // namespace

float Factor() {
  // Re-read at most twice a second: "display" follows the window.
  const int64_t now = Clock::now().time_since_epoch().count();
  int64_t checked = g_factor_checked.load(std::memory_order_relaxed);
  if (now - checked > std::chrono::duration_cast<Clock::duration>(std::chrono::milliseconds(500)).count() &&
      g_factor_checked.compare_exchange_strong(checked, now)) {
    const float aspect = ParseAspect(rex::cvar::GetFlagByName("fm4_aspect_ratio"));
    // At most 32:9 x 1.5; narrower than 16:9 a taller view, down to 4:3. Within 1 %
    // of 16:9 (1360x768) the Xbox 360's view.
    float factor = aspect > 0 ? std::clamp(aspect / kXbox360Aspect, kNarrowestFactor, 3.0f) : 1.0f;
    if (factor < 1.0f && factor > 0.99f) factor = 1.0f;
    if (factor != g_factor.exchange(factor)) {
      if (factor < 1.0f) {
        REXLOG_INFO("[aspect] 3D views at {:.3f}:1 (taller: the Xbox 360's width, {:.3f}x its "
                    "height)", kXbox360Aspect * factor, 1.0f / factor);
      } else {
        REXLOG_INFO("[aspect] 3D views at {:.3f}:1 ({}x the Xbox 360's width)",
                    kXbox360Aspect * factor, factor);
      }
    }
  }
  return g_factor.load(std::memory_order_relaxed);
}

float FrameFactor() {
  if (g_frame_offset_known) {
    // 1 unless the frame's main camera was widened (above 1) or made taller (below 1).
    return g_frame_factor[uint32_t(int64_t(g_gpu_frame) + g_frame_offset) % kFrameSlots].load(
        std::memory_order_acquire);
  }
  // Until the first swap pairs the threads up: the last widened camera, if it is recent.
  return WideViewsActive() ? g_last_k.load(std::memory_order_relaxed) : 1.0f;
}

void OnGpuSwap() {
  std::lock_guard lock(g_swap_mutex);
  if (!g_swapped_frames.empty()) {
    const int64_t offset = int64_t(g_swapped_frames.front()) - int64_t(g_gpu_frame);
    g_swapped_frames.pop_front();
    if (!g_frame_offset_known || offset != g_frame_offset) {
      REXLOG_INFO("[aspect] GPU frame {} presents render frame {}", g_gpu_frame,
                  int64_t(g_gpu_frame) + offset);
    }
    g_frame_offset = offset;
    g_frame_offset_known = true;
  }
  ++g_gpu_frame;
}

void OnMenuPicture(bool picture) {
  if (!picture) return;
  g_menu_picture_until.store(
      (Clock::now() + std::chrono::milliseconds(150)).time_since_epoch().count(),
      std::memory_order_relaxed);
}

bool FrameIsMenuScene() {
  return g_frame_offset_known &&
         g_frame_menu[uint32_t(int64_t(g_gpu_frame) + g_frame_offset) % kFrameSlots].load(
             std::memory_order_relaxed);
}

int32_t FrameWorldMode() {
  uint32_t frame;
  if (!GpuRenderFrame(&frame)) return fm4::gpu::GameWorldMode();
  return g_frame_world_mode[frame % kFrameSlots].load(std::memory_order_relaxed) - 1;
}

int32_t FrameCamera() {
  uint32_t frame;
  if (!GpuRenderFrame(&frame)) return g_camera_type.load(std::memory_order_relaxed) - 1;
  return g_frame_camera[frame % kFrameSlots].load(std::memory_order_relaxed) - 1;
}

bool FrameIsPaintScene() {
  return g_frame_offset_known &&
         g_frame_paint[uint32_t(int64_t(g_gpu_frame) + g_frame_offset) % kFrameSlots].load(
             std::memory_order_relaxed);
}

float TitleFactor() { return REXCVAR_GET(fm4_aspect_menu_scenes) ? Factor() : 1.0f; }

uint32_t RenderFrame() { return g_render_frame.load(std::memory_order_relaxed); }

bool GpuRenderFrame(uint32_t* frame) {
  if (!g_frame_offset_known) return false;
  *frame = uint32_t(int64_t(g_gpu_frame) + g_frame_offset);
  return true;
}

float HudArea() {
  // A menu's 3D scene: its 2D layer where it is at 16:9.
  if (FrameIsMenuScene()) return 1.0f;
  std::string text = rex::cvar::GetFlagByName("fm4_hud_width");
  for (auto& c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
  if (text.empty() || text == "full" || text == "full width") return 100.0f;
  if (text == "display") return 100.0f;
  const float aspect = ParseAspect(text);
  // An area narrower than 16:9 means nothing: the HUD is never narrower than the 360's.
  return aspect > 0 ? std::max(1.0f, aspect / kXbox360Aspect) : 100.0f;
}

float SideVisibility() {
  std::lock_guard lock(g_loading_mutex);
  return SideFadeAt(g_side_fade, Clock::now());
}

bool LoadingScreenUp() {
  std::lock_guard lock(g_loading_mutex);
  return std::any_of(g_loading_screens.begin(), g_loading_screens.end(),
                     [](uint32_t screen) { return screen != kPhotoModeScreen; });
}

void OnLoadingLayout(bool layout) {
  g_loading_layout_presented.store(layout, std::memory_order_relaxed);
}

void OnSessionHandedOver() {
  const int32_t mode = fm4::gpu::GameWorldMode();
  const bool layout = g_loading_layout_presented.load(std::memory_order_relaxed);
  std::lock_guard lock(g_loading_mutex);
  if (!g_side_fade.loading) return;  // no loading screen up
  const char* kept = nullptr;
  if (HandOverRuleOff()) {
    kept = "the rule is off";
  } else if (mode < 0) {
    kept = "no race world";
  } else if (!layout) {
    kept = "not in the loading layout";
  }
  if (kept) {
    REXLOG_INFO("[aspect] the session is handed over at render frame {} (world mode {}): wide views "
                "wait for the loading screen's dismissal ({})",
                g_render_frame.load(std::memory_order_relaxed), mode, kept);
    return;
  }
  // The race loading screen leaves now; photo mode cannot be up.
  for (auto it = g_loading_screens.begin(); it != g_loading_screens.end();) {
    it = *it == kPhotoModeScreen ? std::next(it) : g_loading_screens.erase(it);
  }
  if (!g_loading_screens.empty()) return;
  g_side_fade = {1.0f, false, Clock::now()};
  g_handover_logged.store(false, std::memory_order_relaxed);
  REXLOG_INFO("[aspect] the session is handed over at render frame {} (world mode {}): wide views at "
              "once, the sides shown (behind the loading screen's fade-out)",
              g_render_frame.load(std::memory_order_relaxed), mode);
}

bool WideViewsActive() {
  const int64_t last = g_last_wide.load(std::memory_order_relaxed);
  // A widened camera sync happens every guest frame (16.7 ms, 33 ms in 30 fps replays); 50 ms
  // keeps the switch back to 16:9 within about a frame of the last one.
  return last && Clock::now().time_since_epoch().count() - last <
                     std::chrono::duration_cast<Clock::duration>(std::chrono::milliseconds(50)).count();
}

float OnCameraSync(const uint8_t* base, uint32_t record) {
  const float previous = t_sync_factor;
  float k = 1.0f;
  const float factor = Factor();
  const uint32_t viewport = record + 8;
  // As the aspect hook decides it (below): a full-screen view, not a panorama's face, not photo
  // mode after this sync's first photo check, not behind a loading screen once the rows are black.
  if (float forced; factor < 0.999f && !fm4::panorama::ForcedAspect(&forced) &&
                    Load32(base, viewport + 8) == 1280 && Load32(base, viewport + 0xC) == 720) {
    const bool photo = PhotoCameraIn(base, viewport) ||
                       (g_photo && g_photo_others + 1 < kPhotoLeaveCalls);
    if (!photo && !CameraAt16x9()) k = factor;
  }
  t_sync_factor = k;
  const uint32_t camera = Load32(base, record + 4);
  if (camera && camera < 0xA0000000u) {
    g_camera_type.store(int32_t(Load32(base, camera + 8)) + 1, std::memory_order_relaxed);
  }
  g_tall_camera_factor.store(k, std::memory_order_relaxed);
  g_tall_camera.store(camera, std::memory_order_relaxed);
  if (k < 0.999f && g_tall_logged.exchange(k, std::memory_order_relaxed) != k && camera &&
      camera < 0xA0000000u) {
    const float fov = std::bit_cast<float>(Load32(base, camera + 0x100));
    constexpr float kDegrees = 57.29578f;
    REXLOG_INFO("[aspect] the taller view at {:.3f}x 16:9: vertical FOV {:.1f} -> {:.1f} degrees",
                k, fov * kDegrees, TallerFov(fov, k) * kDegrees);
  }
  return previous;
}

void OnCameraSyncEnd(float previous) { t_sync_factor = previous; }

}  // namespace fm4::aspect

// The view's FOV, CamMgr+0x100 (r3 = the CamMgr) -> f1: taller for a taller view's reads.
REX_EXTERN(__imp__sub_822EC390);
REX_HOOK_RAW(sub_822EC390) {
  const uint32_t lr = uint32_t(ctx.lr), camera = ctx.r3.u32;
  __imp__sub_822EC390(ctx, base);
  float k = 1.0f;
  if (lr == kSyncFovReads[0] || lr == kSyncFovReads[1]) {
    k = t_sync_factor;
  } else if ((lr == kSceneFovReads[0] || lr == kSceneFovReads[1]) &&
             camera == g_tall_camera.load(std::memory_order_relaxed)) {
    k = g_tall_camera_factor.load(std::memory_order_relaxed);
  }
  if (k < 0.999f) ctx.f1.f64 = double(TallerFov(float(ctx.f1.f64), k));
}

// The camera aspect: viewport width / height (r3 = the viewport {x, y, w, h, ...}); f1 = result.
REX_HOOK_RAW(sub_822B5E08) {
  using namespace fm4::aspect;
  const uint32_t viewport = ctx.r3.u32;
  const uint32_t lr = uint32_t(ctx.lr);
  __imp__sub_822B5E08(ctx, base);
  if (std::find(std::begin(kCameraSyncCalls), std::end(kCameraSyncCalls), lr) ==
      std::end(kCameraSyncCalls)) {
    return;
  }
  // A panorama's face (game\panorama.h): its own aspect, nothing widened.
  if (float forced; fm4::panorama::ForcedAspect(&forced)) {
    ctx.f1.f64 = double(forced);
    return;
  }
  const uint32_t x = Load32(base, viewport), y = Load32(base, viewport + 4);
  const uint32_t w = Load32(base, viewport + 8), h = Load32(base, viewport + 0xC);
  {
    // Which views come through here (the first few of each shape).
    static std::mutex mutex;
    static std::set<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>> seen;
    std::lock_guard lock(mutex);
    if (seen.size() < 32 && seen.insert({lr, x, y, w, h}).second) {
      REXLOG_INFO("[aspect] camera sync {:08X}: viewport {},{} {}x{}", lr, x, y, w, h);
    }
  }
  // Full-screen views only: split-screen halves, mirrors and other targets keep their aspect; and
  // not behind a loading screen once the sides are black.
  if (w != 1280 || h != 720) return;
  // Photo mode in or out (PhotoCameraIn, g_photo).
  {
    const bool photo_camera = PhotoCameraIn(base, viewport);
    g_photo_others = photo_camera ? 0 : g_photo_others + 1;
    if (photo_camera && !g_photo) {
      g_photo = true;
      LoadingScreen(kPhotoModeScreen, true, "(photo mode) entered");
    } else if (g_photo && g_photo_others >= kPhotoLeaveCalls) {
      g_photo = false;
      LoadingScreen(kPhotoModeScreen, false, "(photo mode) left");
    }
  }
  float k = g_photo || CameraAt16x9() ? 1.0f : Factor();
  // Below 16:9 the sync's own factor, which its FOV got (OnCameraSync): the aspect and the FOV of
  // one sync never disagree, also when the factor, a loading screen or photo mode changed since.
  if (k < 0.999f || t_sync_factor < 0.999f) k = t_sync_factor;
  g_game_thread_factor.store(k, std::memory_order_relaxed);
  if (std::abs(k - 1.0f) <= 0.001f) return;
  const float widened = float(ctx.f1.f64) * k;
  ctx.f1.f64 = double(widened);
  g_wide_bits.store(std::bit_cast<uint32_t>(widened), std::memory_order_relaxed);
  g_last_k.store(k, std::memory_order_relaxed);
  g_last_wide.store(Clock::now().time_since_epoch().count(), std::memory_order_relaxed);
  if (!g_handover_logged.exchange(true, std::memory_order_relaxed)) {
    REXLOG_INFO("[aspect] render frame {}: the first wide camera after the hand-over",
                g_render_frame.load(std::memory_order_relaxed));
  }
}

// Camera probes (finding the menu 3D views' cameras): FM4_DEBUG_CAMERA_PROBE=1 logs the
// distinct callers of the deferred camera's SetAspectRatio / SetProjectionTransform / SetFOV
// (game thread; slots 15, 31, 12 of CPresentationCameraDeferred) with their values, and the
// cameras the render thread's SetAspectRatio sees.
namespace {
bool CameraProbe() {
  static const bool on = FM4_DEV_GETENV("FM4_DEBUG_CAMERA_PROBE") != nullptr;
  return on;
}
float LoadFloat(const uint8_t* base, uint32_t address) {
  return std::bit_cast<float>(fm4::aspect::Load32(base, address));
}
void Probe(const char* what, uint32_t lr, uint32_t camera, float value) {
  static std::mutex mutex;
  static std::set<std::tuple<std::string, uint32_t, int>> seen;
  static std::map<std::pair<std::string, uint32_t>, int> per_caller;
  std::lock_guard lock(mutex);
  int& count = per_caller[{what, lr}];
  if (count < 8 && seen.size() < 200 && seen.insert({what, lr, int(value * 1000.0f)}).second) {
    ++count;
    REXLOG_INFO("[camera probe] {} from {:08X}: camera {:08X} value {:.4f}", what, lr, camera, value);
  }
}
}  // namespace

REX_EXTERN(__imp__sub_82388490);
REX_HOOK_RAW(sub_82388490) {
  if (CameraProbe()) Probe("SetAspectRatio", uint32_t(ctx.lr), ctx.r3.u32, float(ctx.f1.f64));
  __imp__sub_82388490(ctx, base);
}
REX_EXTERN(__imp__sub_828D6C20);
REX_HOOK_RAW(sub_828D6C20) {
  if (CameraProbe() && ctx.r4.u32) {
    // The matrix's y scale over its x scale: the aspect it was built for.
    const float x = LoadFloat(base, ctx.r4.u32), y = LoadFloat(base, ctx.r4.u32 + 20);
    Probe("SetProjectionTransform (y/x scale)", uint32_t(ctx.lr), ctx.r3.u32, x != 0 ? y / x : 0);
  }
  __imp__sub_828D6C20(ctx, base);
}
REX_EXTERN(__imp__sub_823882D8);
REX_HOOK_RAW(sub_823882D8) {
  if (CameraProbe()) Probe("SetFOV", uint32_t(ctx.lr), ctx.r3.u32, float(ctx.f1.f64));
  __imp__sub_823882D8(ctx, base);
}

// The menu camera setup itself: once a second, per caller and viewport, how often it ran
// and its FOV / near range - which screens have which view.
REX_EXTERN(__imp__sub_824BBF20);
REX_HOOK_RAW(sub_824BBF20) {
  if (ctx.r4.u32) {
    fm4::game::NoteMenuCamera(base, ctx.r4.u32);  // The clock, off by default
    fm4::debug_camera::OnMenuCamera(base, ctx.r4.u32);  // off by default
    fm4::extreme_camera::OnMenuCamera(ctx, base, ctx.r4.u32);  // Y in three scenes
  }
  if (CameraProbe() && ctx.r4.u32) {
    const uint32_t p = ctx.r4.u32;
    struct Seen {
      int count = 0;
      float fov_min = 1e9f, fov_max = -1e9f, near_min = 1e9f, near_max = -1e9f;
    };
    static std::mutex mutex;
    static std::map<std::tuple<uint32_t, uint32_t, uint32_t>, Seen> seen;
    static auto since = Clock::now();
    std::lock_guard lock(mutex);
    Seen& s = seen[{uint32_t(ctx.lr), fm4::aspect::Load32(base, p + 0x68),
                    fm4::aspect::Load32(base, p + 0x6C)}];
    const float fov = LoadFloat(base, p + 0x50), near_z = LoadFloat(base, p + 0x54);
    ++s.count;
    s.fov_min = std::min(s.fov_min, fov), s.fov_max = std::max(s.fov_max, fov);
    s.near_min = std::min(s.near_min, near_z), s.near_max = std::max(s.near_max, near_z);
    if (Clock::now() - since >= std::chrono::seconds(1)) {
      for (const auto& [key, v] : seen) {
        REXLOG_INFO("[camera probe] menu camera from {:08X} {}x{}: {} calls, fov {:.1f}-{:.1f}, "
                    "near {:.3f}-{:.3f}", std::get<0>(key), std::get<1>(key), std::get<2>(key),
                    v.count, v.fov_min, v.fov_max, v.near_min, v.near_max);
      }
      seen.clear();
      since = Clock::now();
    }
  }
  // Below 16:9: a full-screen menu scene's camera made taller for this call. The call
  // reads the FOV (degrees) at +0x50 (`lfs f1,80(r31)` at 0x824BBF80, passed to the camera's SetFOV,
  // vtable slot 12, returning to 0x824BBF90) before it sets the aspect (SetAspectRatio, returning to
  // 0x824BC044, hooked above); written here after the extreme and debug cameras set theirs, restored
  // after the call. The FOV is the vertical one, read by the call (live, career home at
  // 1280x800 vs 16:9, D3D12 and Vulkan: same width, true shape, sy/sx 1.000). Culling and LOD follow
  // the camera. Not behind a loading screen (CameraAt16x9), nor in the garage photo mode
  // (GaragePhotoMode); a full-screen picture over the scene is zoomed to the taller screen by the
  // renderer, so the picture rule (g_menu_picture_until) is unused.
  // Every menu 3D scene reached live at 1280x800 comes through here, so one rule covers them
  // (camera probe): the career home, the mode select's
  // scene, CCarColorSelect (the dealership's buy view, VIEW CAR, Free Play's car colour; its FREE
  // LOOK and EXTREME CAMERA), Autovista and the garage photo mode - all from 0x822AD830 with a
  // 1280x720 viewport. The render thread's SetAspectRatio saw no other caller with a 16:9 aspect
  // there; the shapes measured against 16:9 were true (sy/sx 0.998-1.000), the player's own Deck
  // shots of the dealership's view too (0.993-0.998).
  const float before_fov = t_menu_fov, before_tall = t_menu_tall;
  uint32_t fov_address = 0, fov_bits = 0, written_bits = 0;
  t_menu_fov = -1.0f;
  t_menu_tall = 1.0f;
  if (ctx.r4.u32 && REXCVAR_GET(fm4_aspect_menu_scenes)) {
    const uint32_t p = ctx.r4.u32;
    fov_bits = fm4::aspect::Load32(base, p + kMenuCameraFov);
    const float fov = std::bit_cast<float>(fov_bits);
    t_menu_fov = fov;
    bool paint = false;
    const float factor = fm4::aspect::Factor();
    if (factor < 0.999f && fov > 0.0f && fov < 170.0f && !CameraAt16x9() && !GaragePhotoMode() &&
        MenuSceneCamera(base, p, fov, &paint)) {
      constexpr float kRadians = 3.14159265f / 180.0f;
      const float taller = TallerFov(fov * kRadians, factor) / kRadians;
      const uint32_t bits = __builtin_bswap32(std::bit_cast<uint32_t>(taller));
      std::memcpy(base + p + kMenuCameraFov, &bits, 4);
      fov_address = p + kMenuCameraFov;
      written_bits = bits;
      t_menu_tall = factor;
      static std::atomic<float> logged{1.0f};
      if (logged.exchange(factor, std::memory_order_relaxed) != factor) {
        REXLOG_INFO("[aspect] menu scenes taller at {:.3f}x 16:9: vertical FOV {:.1f} -> {:.1f} "
                    "degrees", factor, fov, taller);
      }
    }
  }
  __imp__sub_824BBF20(ctx, base);
  if (fov_address) {
    // Back as it was, unless the game wrote the block meanwhile.
    uint32_t now;
    std::memcpy(&now, base + fov_address, 4);
    if (now == written_bits) {
      const uint32_t bits = __builtin_bswap32(fov_bits);
      std::memcpy(base + fov_address, &bits, 4);
    }
  }
  t_menu_fov = before_fov;
  t_menu_tall = before_tall;
}