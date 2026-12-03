// The game's badge / title unlock toast, and a development-build test aid that shows it.
//
// Guest pieces (default.xex 0.0.4.8, FM4ever's own analysis):
//   sub_823CB180  unlock (unlocks, unlock id, flags): when the id is not unlocked yet (sub_823BF310),
//                 flag 2 writes the row (INSERT INTO <prefix>BadgeTitleUnlocks), flag 1 queues the
//                 toast (sub_823C3668). `unlocks` is the profile + 0x28 (sub_823CF7B0: r5 + 0x28;
//                 its +0 is the profile).
//   sub_823C3668  queue the toast (unlocks, unlock id): reads the row's UnlockTitleString and
//                 UnlockBadgeTexture from List_BadgeAndTitleUnlocks and hands them to sub_823B7B60
//                 (unlocks + 0x24 = profile + 0x4C: counts of new badges (+6) and titles (+4), the
//                 last one's name, the time). Nothing is written to the save.
//   sub_8262EAD0  CBadgeTitleUnlockControl (vtable 0x8204CE24 slot 4), every frame its scene
//                 (032_D_POP_MESSAGE, the BADGE_TITLE_UNLOCK contract) runs: the profile from its data
//                 source (this+0xBC, vtable +0x48); with the bytes 0x82DDE041 and 0x82DDED32 clear
//                 and unless a toast is up (vtable +0x2C), takes the
//                 queue 500 ms after its last entry (sub_823B7AB0) and shows NEW BADGE UNLOCKED and
//                 the like, for FLOAT_TOAST_ANIM_DURATION (this+0x118).
// The hook is in every build (the game code's hook set is the same in both); the test aid is the
// development build's only.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "game/guest_call.h"
#if FM4EVER_DEV_TOOLS
#include "gpu/shadow_capture.h"
#endif

#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_INT32(fm4_debug_badge_toast, 0, "FM4",
                     "Test aid (development build): show the game's badge unlock toast "
                     "every this many seconds once a profile is loaded, over whatever screen shows; "
                     "nothing is unlocked or saved (0 = off)")
    .range(0, 3600);
REXCVAR_DEFINE_INT32(fm4_debug_badge_toast_unlock, 63, "FM4",
                     "Test aid: the badge / title row the test toast shows "
                     "(List_BadgeAndTitleUnlocks.UnlockId; 63 = Sunday Driver)")
    .range(1, 100000);
REXCVAR_DEFINE_STRING(fm4_debug_badge_toast_dumps, "", "FM4",
                      "Test aid: one frame written per test toast, as F10 does, this many "
                      "milliseconds after it is queued: the first toast's at the first number, "
                      "and so on (\"550,600,700\"; the toast shows 500 ms after it is queued); "
                      "with fm4_renderer_capture and fm4_renderer_dump_on_f10; empty = none");
REXCVAR_DEFINE_INT32(fm4_debug_badge_toast_sequence, 0, "FM4",
                     "Test aid: the test toast (1 = the first) whose queueing starts a frame "
                     "sequence as Shift+F10 does (fm4_renderer_sequence_seconds long; with "
                     "fm4_renderer_capture and fm4_renderer_sequence_on_key); 0 = none")
    .range(0, 1000);
REXCVAR_DEFINE_INT32(fm4_debug_badge_toast_count, 0, "FM4",
                     "Test aid: stop after this many test toasts (0 = no limit)")
    .range(0, 1000);
#endif

REX_EXTERN(__imp__sub_8262EAD0);  // CBadgeTitleUnlockControl: per-frame update
REX_EXTERN(sub_823C3668);         // queue a badge / title toast (unlocks, unlock id)

namespace fm4::badge_toast {
namespace {

#if FM4EVER_DEV_TOOLS
using Clock = std::chrono::steady_clock;

constexpr uint32_t kDataSource = 0xBC;      // CBadgeTitleUnlockControl: its data source
constexpr uint32_t kSourceProfile = 0x48;   // the data source's vtable: the profile
constexpr uint32_t kProfileUnlocks = 0x28;  // the profile: its badge / title unlocks
constexpr uint32_t kProfileToastQueue = 0x4C;  // ... and the toasts waiting (unlocks + 0x24)
// Bytes sub_8262EAD0 requires to be 0 before it shows a toast (not traced further: no toast shows
// on the replay's loading screen or in its replay while one is set).
constexpr uint32_t kGateA = 0x82DDE041, kGateB = 0x82DDED32;

Clock::time_point g_next{};
int g_shown = 0;

std::vector<int> DumpOffsets() {
  std::vector<int> offsets;
  const std::string spec = REXCVAR_GET(fm4_debug_badge_toast_dumps);
  for (size_t at = 0; at < spec.size();) {
    const size_t comma = spec.find(',', at);
    const std::string item = spec.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
    if (!item.empty()) offsets.push_back(std::atoi(item.c_str()));
    if (comma == std::string::npos) break;
    at = comma + 1;
  }
  return offsets;
}

void TestToast(PPCContext& ctx, uint8_t* base) {
  const int seconds = REXCVAR_GET(fm4_debug_badge_toast);
  if (seconds <= 0) return;
  const int limit = REXCVAR_GET(fm4_debug_badge_toast_count);
  if (limit > 0 && g_shown >= limit) return;
  const Clock::time_point now = Clock::now();
  if (g_next == Clock::time_point{}) g_next = now + std::chrono::seconds(seconds);
  if (now < g_next) return;
  // Only where the control shows a toast now (its gates, below), and with none waiting: one test
  // toast at a time, never several merged into MULTIPLE NEW BADGES.
  if (base[kGateA] || base[kGateB]) return;
  const uint32_t source = fm4::guest::Load32(base, ctx.r3.u32 + kDataSource);
  if (!source) return;
  fm4::guest::Guest g(ctx, base);
  const uint32_t profile = g.CallVirtual(source, kSourceProfile, {source});
  if (!profile) return;
  const uint32_t queue = profile + kProfileToastQueue;
  if (fm4::guest::Load32(base, queue + 4)) return;  // its badge / title counts (+4, +6)
  g_next = now + std::chrono::seconds(seconds);
  const uint32_t unlock = uint32_t(REXCVAR_GET(fm4_debug_badge_toast_unlock));
  g.Call(sub_823C3668, {profile + kProfileUnlocks, unlock});
  ++g_shown;
  if (g_shown == REXCVAR_GET(fm4_debug_badge_toast_sequence)) {
    REXLOG_INFO("[badge toast] test toast {}: recording a frame sequence", g_shown);
    fm4::gpu::RequestFrameSequence();
  }
  // One frame per toast: a frame written stalls the game for a second, so a second one would not
  // be the moment asked for.
  const std::vector<int> offsets = DumpOffsets();
  const int ms = g_shown <= int(offsets.size()) ? offsets[size_t(g_shown - 1)] : -1;
  REXLOG_INFO("[badge toast] test toast {}: unlock {} queued (profile {:08X}){}", g_shown, unlock,
              profile, ms >= 0 ? fmt::format("; its frame written after {} ms", ms) : std::string());
  if (ms < 0) return;
  std::thread([ms, start = now] {
    std::this_thread::sleep_until(start + std::chrono::milliseconds(ms));
    REXLOG_INFO("[badge toast] {} ms after the test toast: writing the next frame", ms);
    fm4::gpu::RequestFrameDump();
  }).detach();
}
#endif

}  // namespace
}  // namespace fm4::badge_toast

REX_HOOK_RAW(sub_8262EAD0) {
#if FM4EVER_DEV_TOOLS
  fm4::badge_toast::TestToast(ctx, base);
#endif
  __imp__sub_8262EAD0(ctx, base);
}
