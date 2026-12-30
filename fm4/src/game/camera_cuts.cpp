#include "game/camera_cuts.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <mutex>
#include <set>

#include <rex/hook.h>
#include <rex/logging.h>

#include "game/aspect.h"
#include "game/benchmark.h"

REX_EXTERN(__imp__sub_82687860);
REX_EXTERN(__imp__sub_826910F8);
REX_EXTERN(__imp__sub_82689198);
REX_EXTERN(__imp__sub_822BC278);

namespace {
using Clock = std::chrono::steady_clock;

constexpr uint32_t kManagerView = 0xC0;     // CamMgr: the view matrix the sync pushes
constexpr uint32_t kTvCameraManager = 0xA0;  // CTSCCamera: its camera manager
constexpr uint32_t kTvCameraBlended = 0x2B1;  // CTSCCamera: the switch is a blended move
constexpr uint32_t kCameraView = 0x10;        // CPresentationCamera: the view it was given
constexpr uint32_t kFrameSlots = 16;

uint32_t Load32(const uint8_t* base, uint32_t address) {
  uint32_t v;
  std::memcpy(&v, base + address, 4);
  return __builtin_bswap32(v);
}

struct PushedCut {
  std::array<uint8_t, 64> view;
  Clock::time_point when;
};

std::mutex g_mutex;
std::set<uint32_t> g_pending;    // camera managers with a cut not pushed yet
std::deque<PushedCut> g_pushed;  // views pushed with a cut, not seen by the render thread yet
std::atomic<bool> g_any_pushed{false};
// By render frame: frame + 1 when that render frame took a cut's view.
std::atomic<uint32_t> g_cut_frames[kFrameSlots];

void Pending(uint32_t manager, const char* what) {
  if (!manager) return;
  std::lock_guard lock(g_mutex);
  if (g_pending.insert(manager).second) {
    REXLOG_DEBUG("[cuts] {} (camera manager {:08X})", what, manager);
  }
}
}  // namespace

// CamMgr::SetActiveCamera (r3 manager, r4 camera type, r5 target): a camera switch. The benchmark's
// replay shows the chase camera instead of the TV cameras (game\benchmark.cpp).
REX_HOOK_RAW(sub_82687860) {
  ctx.r4.u64 = fm4::benchmark::ReplayCamera(ctx.r4.u32);
  Pending(ctx.r3.u32, "camera switch");
  __imp__sub_82687860(ctx, base);
}

// CTSCCamera::SwitchTrackCamera: a replay TV camera change, a cut unless blended.
REX_HOOK_RAW(sub_826910F8) {
  const uint32_t camera = ctx.r3.u32;
  __imp__sub_826910F8(ctx, base);
  if (base[camera + kTvCameraBlended] == 0) {
    Pending(Load32(base, camera + kTvCameraManager), "TV camera cut");
  }
}

// CamMgr::Update: with snap (r6 = 1) the camera jumps - the replay's jump.
REX_HOOK_RAW(sub_82689198) {
  if (ctx.r6.u32 & 0xFF) Pending(ctx.r3.u32, "camera snap");
  __imp__sub_82689198(ctx, base);
}

void fm4::camera_cuts::NoteCut(uint32_t manager) { Pending(manager, "camera jump"); }

void fm4::camera_cuts::OnCameraSync(uint8_t* base, uint32_t view) {
  const uint32_t manager = Load32(base, view + 4);
  std::lock_guard lock(g_mutex);
  if (g_pending.empty() || !g_pending.erase(manager)) return;
  PushedCut cut;
  std::memcpy(cut.view.data(), base + manager + kManagerView, cut.view.size());
  cut.when = Clock::now();
  g_pushed.push_back(cut);
  // Views the render thread never took (another renderer path): keep only recent ones.
  while (!g_pushed.empty() &&
         (g_pushed.size() > 8 || Clock::now() - g_pushed.front().when > std::chrono::seconds(2))) {
    g_pushed.pop_front();
  }
  g_any_pushed.store(true, std::memory_order_release);
}

// CPresentationCamera::SetViewTransform (render thread): a view pushed with a cut makes the frame
// being built a cut.
REX_HOOK_RAW(sub_822BC278) {
  const uint32_t camera = ctx.r3.u32;
  __imp__sub_822BC278(ctx, base);
  if (!g_any_pushed.load(std::memory_order_acquire)) return;
  std::lock_guard lock(g_mutex);
  for (auto it = g_pushed.begin(); it != g_pushed.end(); ++it) {
    if (std::memcmp(it->view.data(), base + camera + kCameraView, it->view.size()) != 0) continue;
    const uint32_t frame = fm4::aspect::RenderFrame();
    g_cut_frames[frame % kFrameSlots].store(frame + 1, std::memory_order_release);
    REXLOG_INFO("[cuts] render frame {}: a camera cut", frame);
    g_pushed.erase(g_pushed.begin(), it + 1);
    break;
  }
  g_any_pushed.store(!g_pushed.empty(), std::memory_order_release);
}

bool fm4::camera_cuts::FrameIsCut() {
  uint32_t frame;
  return fm4::aspect::GpuRenderFrame(&frame) &&
         g_cut_frames[frame % kFrameSlots].load(std::memory_order_acquire) == frame + 1;
}
