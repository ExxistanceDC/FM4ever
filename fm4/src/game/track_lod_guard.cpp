// A crash in FM4's own texture LOD pass for track models
// (base port). All addresses default.xex 0.0.4.8.
//
// sub_829626A8(track presentation r3, r4, &model id r5, section r6, record r7, r8, r9) is the per-frame walk of
// one visible track model's texture slots (CTrackPresentation slot 56 sub_82962CC8 -> sub_82962BF0 ->
// sub_82962B48 -> here, inside the presentation's update sub_8237CDF0 under its critical section +0xC7C). The
// model is [section + 0x10], a CTrackRenderModel_Unified (vtable 0x82003464, constructor sub_82965D18). When it
// is done loading (its slot 3 sub_82965B20: handle [+0x40] state +0x24 is 6, or 4 with target +0x28 4) the walk
// loops over its model record's slot ids ([+4] + 0x50 / + 0x54, u32 each) and, when a slot's streamed level
// changes, writes the slot's 48-byte entry in the vector at +0x70 and zeroes its u32 in the vector at +0xA0
// (stwx at 0x82962B0C). Both vectors are sized to the slot count only by the bind (slot 34 sub_829668D8:
// sub_829649C8 / sub_82965418, then bound generation +0x6C = generation +0xE), which the game runs from its
// pending queue (sub_822D85A0) after this walk in the same frame, and only once the model is done loading;
// the load completes on the streamer's thread at any time. So a model that finished loading between its bind
// attempt and the next frame's walk is walked unbound. [V: the Deck's 0.7.7 crash, fm4_game.so+0x2355C8A =
// __imp__sub_829626A8's store to guest 0 with r10 = [model + 0xA0] = 0 at slot 0; three earlier Windows test
// boots on Tokyo at the same lr 82962A14, "write to 0x8" = slot 2.] The same race exists on the Xbox 360.
//
// The fix: before the walk, a done-loading CTrackRenderModel_Unified whose two vectors do not cover its slot
// count (track_lod_guard_rules.h) is not walked this frame; its bind is queued as the game's own "still
// loading" branch does (0x82962750-0x82962770: sub_8292D318(r3, &id, section, record, 1, 1, 1), deduplicated by
// the queue's bit set), and the bind sizes the vectors and runs the walk itself (sub_829668D8 ends
// with a call here). Every other call runs the original unchanged. No setting: a crash fix of the base game.
#include <atomic>
#include <chrono>
#include <cstdint>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "game/guest_call.h"
#include "game/track_lod_guard_rules.h"

REX_EXTERN(__imp__sub_829626A8);
REX_EXTERN(sub_8292D318);  // queue a model's bind (the presentation's pending list)

namespace {

using fm4::guest::Load32;
namespace rules = fm4::track_lod_guard;

constexpr uint32_t kRenderModelVtable = 0x82003464;  // Presentation_Unified::CTrackRenderModel_Unified

std::atomic<uint32_t> g_skipped{0};
std::atomic<int64_t> g_last_log_ms{0};

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// The model the walk would write unbound, or 0 when the original may run.
uint32_t UnboundModel(const uint8_t* base, uint32_t section) {
  if (section == 0) return 0;
  const uint32_t model = Load32(base, section + 0x10);
  if (model == 0 || Load32(base, model) != kRenderModelVtable) return 0;
  const uint32_t handle = Load32(base, model + 0x40);
  if (handle == 0 || !rules::DoneLoading(Load32(base, handle + 0x24), Load32(base, handle + 0x28))) return 0;
  const uint32_t record = Load32(base, model + 4);
  if (record == 0) return 0;
  rules::Model m;
  m.ids_begin = Load32(base, record + 0x50);
  m.ids_end = Load32(base, record + 0x54);
  m.entries_begin = Load32(base, model + 0x70);
  m.entries_end = Load32(base, model + 0x74);
  m.words_begin = Load32(base, model + 0xA0);
  m.words_end = Load32(base, model + 0xA4);
  return rules::WalkUnsafe(m) ? model : 0;
}

}  // namespace

REX_HOOK_RAW(sub_829626A8) {
  const uint32_t model = UnboundModel(base, ctx.r6.u32);
  if (model == 0) {
    __imp__sub_829626A8(ctx, base);
    return;
  }
  // The game's own re-queue, on the thread's registers as the original would make it (sub_8292D318 only
  // reads the id, so the caller's id pointer stands in for the original's stack copy of it).
  const uint32_t presentation = ctx.r3.u32, id = ctx.r5.u32, section = ctx.r6.u32, record = ctx.r7.u32;
  ctx.r3.u64 = presentation;
  ctx.r4.u64 = id;
  ctx.r5.u64 = section;
  ctx.r6.u64 = record;
  ctx.r7.u64 = 1;
  ctx.r8.u64 = 1;
  ctx.r9.u64 = 1;
  sub_8292D318(ctx, base);

  const uint32_t n = g_skipped.fetch_add(1) + 1;
  const int64_t now = NowMs();
  int64_t last = g_last_log_ms.load();
  if (n == 1 || (now - last >= 5000 && g_last_log_ms.compare_exchange_strong(last, now))) {
    if (n == 1) g_last_log_ms.store(now);
    REXLOG_INFO("[track lod] a track model's texture walk before its bind skipped ({} so far; model {:08X})", n,
                model);
  }
}
