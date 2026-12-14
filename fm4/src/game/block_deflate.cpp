// The race-time database blocks deflated natively; see block_deflate.h.
//
// Guest pieces (default.xex 0.0.4.8, FM4ever's own analysis):
//   sub_82CA7DB8  the deflate of CCompressionStream (method 0): r3 its state, r4 the input, r5 its length, r6 the
//                 output, r7 -> u32 (in: the output's room, out: the bytes written), r8 0x1000, r9 2, r10 0; returns 1
//                 when the whole input is one complete raw deflate stream in the output. Its only caller is
//                 sub_8296A070 (the bl at 0x8296A1B4, so the return address 0x8296A1B8), which puts each chunk's state
//                 in place first (sub_82CA7D38: a fresh coroutine) and then writes [u32 compressed][u32 raw][stream].
//   sub_828542C0  packs one database block (the block store's file, block, ...): a CCompressionStream on a memory
//                 stream, the block written through its vtable +0x34 = sub_8296A070 (the bctrl at 0x82854380, so the
//                 return address 0x82854384 in sub_8296A070's frame). Called only by the block store: sub_828543D0
//                 (a slot taken for another block), sub_828550D0 (the race load's four packing jobs), sub_8285ADB0.
//   The inflater (sub_82CA8BA0, state sub_82CA8A68 / sub_82CA9848) keeps a 0x8000-byte window.
#include "game/block_deflate.h"

#include <atomic>
#include <chrono>
#include <cstdint>

#include <rex/cvar.h>
#include <rex/logging.h>

#include "app/dev_tools.h"
#include "game/block_deflate_core.h"
#include "game/guest_call.h"

REXCVAR_DEFINE_BOOL(fm4_native_block_deflate, true, "FM4",
                    "The race-time database blocks deflated natively, each checked before use (the wait after "
                    "a race with a big garage); false = the game's own deflate");
FM4_DEV_CVAR_INT32(fm4_debug_native_block_deflate_fail_every, 0, "FM4",
                   "Test aid: every Nth native block is made to fail its check, so the game's own "
                   "deflate packs it instead (the fallback path); 0 = off");
FM4_DEV_CVAR_INT32(fm4_debug_native_block_deflate_level, 0, "FM4",
                   "Test aid: miniz's level for the native race-time blocks, 1-9; 0 = the built-in one");

namespace fm4::block_deflate {
namespace {

using fm4::guest::Load32;
using fm4::guest::Store32;
using Clock = std::chrono::steady_clock;

constexpr uint32_t kDeflateReturn = 0x8296A1B8;  // sub_8296A070, after its bl sub_82CA7DB8
constexpr uint32_t kBlockWrite = 0x82854384;     // sub_828542C0, after its call of the stream's write
constexpr uint32_t kMaxBlock = 0x100000;         // the blocks are 0x20000; anything over 1 MB is not one of them

bool Plausible(uint32_t p) { return p >= 0x00100000u && p < 0xE0000000u; }

std::atomic<uint64_t> g_blocks{0}, g_bytes_in{0}, g_bytes_out{0}, g_us{0}, g_fallbacks{0};
std::atomic<uint64_t> g_logged_blocks{0}, g_logged_fallbacks{0};
std::atomic<int> g_fallback_lines{0};

}  // namespace

bool Deflate(PPCContext& ctx, uint8_t* base) {
  if (!REXCVAR_GET(fm4_native_block_deflate)) return false;
  // The call path: sub_8296A070's call, and sub_8296A070 called by sub_828542C0. sub_8296A070 saved its return
  // address (mflr r12, then the save helper stores it at -8 from the caller's stack pointer) before its stwu, so it
  // is at [back chain] - 8.
  if (static_cast<uint32_t>(ctx.lr) != kDeflateReturn) return false;
  const uint32_t frame = ctx.r1.u32;
  if (!Plausible(frame)) return false;
  const uint32_t back = Load32(base, frame);
  if (!Plausible(back) || Load32(base, back - 8) != kBlockWrite) return false;
  // The call's own constants, as sub_8296A070 passes them.
  if (ctx.r8.u32 != 0x1000 || ctx.r9.u32 != 2 || ctx.r10.u32 != 0) return false;
  const uint32_t src = ctx.r4.u32, dst = ctx.r6.u32, room_at = ctx.r7.u32;
  const int32_t n = static_cast<int32_t>(ctx.r5.u32);
  if (n <= 0 || static_cast<uint32_t>(n) > kMaxBlock || !Plausible(src) || !Plausible(dst) || !Plausible(room_at)) {
    return false;
  }
  const uint32_t room = Load32(base, room_at);
  if (!room || room > 2 * kMaxBlock) return false;

  const Clock::time_point start = Clock::now();
  bool corrupt = false;
  if (const int32_t every = REXCVAR_GET(fm4_debug_native_block_deflate_fail_every); every > 0) {
    corrupt = (g_blocks.load(std::memory_order_relaxed) + g_fallbacks.load(std::memory_order_relaxed) + 1) % every == 0;
  }
  size_t out = 0;
  const Result r = Compress(base + src, static_cast<size_t>(n), base + dst, room, &out, corrupt,
                            REXCVAR_GET(fm4_debug_native_block_deflate_level));
  if (r != Result::kOk) {
    g_fallbacks.fetch_add(1, std::memory_order_relaxed);
    if (g_fallback_lines.fetch_add(1, std::memory_order_relaxed) < 8) {
      REXLOG_WARN("[database] a race-time block ({} bytes) packed by the game's own deflate: the native one {}", n,
                  ResultName(r));
    }
    return false;  // the original runs and writes its own stream over this one
  }
  Store32(base, room_at, static_cast<uint32_t>(out));
  ctx.r3.u64 = 1;
  g_blocks.fetch_add(1, std::memory_order_relaxed);
  g_bytes_in.fetch_add(static_cast<uint64_t>(n), std::memory_order_relaxed);
  g_bytes_out.fetch_add(out, std::memory_order_relaxed);
  g_us.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - start).count()),
                 std::memory_order_relaxed);
  return true;
}

void LogSummary() {
  const uint64_t blocks = g_blocks.load(std::memory_order_relaxed);
  const uint64_t fallbacks = g_fallbacks.load(std::memory_order_relaxed);
  if (blocks == g_logged_blocks.load(std::memory_order_relaxed) &&
      fallbacks == g_logged_fallbacks.load(std::memory_order_relaxed)) {
    return;
  }
  g_logged_blocks.store(blocks, std::memory_order_relaxed);
  g_logged_fallbacks.store(fallbacks, std::memory_order_relaxed);
  const double in_mb = double(g_bytes_in.load(std::memory_order_relaxed)) / (1024.0 * 1024.0);
  const double out_mb = double(g_bytes_out.load(std::memory_order_relaxed)) / (1024.0 * 1024.0);
  const double ms = double(g_us.load(std::memory_order_relaxed)) / 1000.0;
  REXLOG_INFO("[database] race-time blocks packed natively so far: {} ({:.1f} MB to {:.1f} MB) in {:.1f} ms, {:.2f} ms "
              "a block; {} by the game's own deflate",
              blocks, in_mb, out_mb, ms, blocks ? ms / double(blocks) : 0.0, fallbacks);
}

}  // namespace fm4::block_deflate

#if FM4EVER_DEV_TOOLS
// fm4_debug_sql_timing: the block store's bring-ins and packs timed. sub_828543D0(store r3, block r4):
// with the store in compressed mode (its byte +0x40) and none of its slots ([+0x44, +0x48), 16 bytes each, the
// block at +8) holding the block, the call takes a slot and brings the block in. Observe only.
#include <rex/hook.h>

#include "game/sql_probe.h"

REXCVAR_DECLARE(bool, fm4_debug_sql_timing);
REX_EXTERN(__imp__sub_828543D0);
REX_EXTERN(__imp__sub_828542C0);

namespace {
bool BlockMissing(const uint8_t* base, uint32_t store, uint32_t block) {
  using fm4::guest::Load32;
  if (store < 0x00100000u || store >= 0xE0000000u || base[store + 0x40] == 0) return false;
  const uint32_t begin = Load32(base, store + 0x44), end = Load32(base, store + 0x48);
  if (end < begin || end - begin > 0x10000) return false;
  for (uint32_t s = begin; s < end; s += 16) {
    if (Load32(base, s + 8) == block) return false;
  }
  return true;
}
}  // namespace

REX_HOOK_RAW(sub_828543D0) {
  if (!REXCVAR_GET(fm4_debug_sql_timing) || !BlockMissing(base, ctx.r3.u32, ctx.r4.u32)) {
    __imp__sub_828543D0(ctx, base);
    return;
  }
  fm4::sql_probe::BlockLoad probe;
  __imp__sub_828543D0(ctx, base);
}

REX_HOOK_RAW(sub_828542C0) {
  fm4::sql_probe::BlockPack probe;
  __imp__sub_828542C0(ctx, base);
}
#endif
// The race-time budget (GitHub issue 50; every build). While a race loads, the game puts its database file
// into compressed mode with a budget of 0x80000 (sub_826E0968 -> sub_8285CA98 -> the job sub_8285C2A8 ->
// sub_8285BC38(store r3, budget r4)): the file's 128 KB blocks are packed, and budget / 128 KB of them (4) stay
// unpacked in slots, the least recently used slot taken for the next block, packed again first when written. With a
// big profile a race-end write touches about 5 blocks, so every statement unpacks and repacks blocks (about 40 ms a
// statement, about a second for the race end's 45-50 on the reporter's profile). The
// budget goes to 2 MB (16 slots): the race end's statements then stay in unpacked blocks (57 / 42 / under 40 ms
// measured). The price is 1.5 MB more guest memory while a race is loaded (the slots are allocated as used; no
// allocation failed, the heaps at most 234 of 397 MB). The data, the statements and the saves are the game's; only how
// much of the file stays unpacked changes. Only the game's own 0x80000 is raised; fm4_debug_race_db_budget_kb
// (development build) sets any budget, 512 for the game's.
#include <rex/hook.h>

REX_EXTERN(__imp__sub_8285BC38);

FM4_DEV_CVAR_INT32(fm4_debug_race_db_budget_kb, 0, "FM4",
                   "Test: the race-time database's unpacked budget in KB (its blocks are 128 KB: the budget "
                   "/ 128 slots stay unpacked); 512 = the game's own; 0 = FM4ever's 2048");

namespace {
constexpr uint32_t kGameRaceBudget = 0x80000;      // 512 KB, sub_826E0968's
constexpr uint32_t kRaceBudget = 2048u * 1024u;    // 2 MB
std::atomic<int64_t> g_race_budget_at{0};          // steady clock ticks of the last call with a budget; 0 = none
}  // namespace

double fm4::block_deflate::SecondsSinceRaceBudget() {
  const int64_t at = g_race_budget_at.load(std::memory_order_relaxed);
  if (!at) return -1.0;
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch() -
                                       std::chrono::steady_clock::duration(at))
      .count();
}

REX_HOOK_RAW(sub_8285BC38) {
  const uint32_t game = ctx.r4.u32;
  if (game != 0) {
    g_race_budget_at.store(std::chrono::steady_clock::now().time_since_epoch().count(), std::memory_order_relaxed);
  }
  uint32_t budget = game;
  if (const int32_t kb = REXCVAR_GET(fm4_debug_race_db_budget_kb); kb > 0 && game != 0) {
    budget = uint32_t(kb) * 1024u;
  } else if (game == kGameRaceBudget) {
    budget = kRaceBudget;
  }
  if (budget != game) {
    static std::atomic<int> lines{0};
    if (lines.fetch_add(1, std::memory_order_relaxed) < 20) {
      REXLOG_INFO("[database] race-time budget {} KB (the game's {} KB): {} blocks stay unpacked", budget / 1024,
                  game / 1024, (budget + 0x1FFFFu) / 0x20000u);
    }
    ctx.r4.u64 = budget;
  }
  __imp__sub_8285BC38(ctx, base);
}
