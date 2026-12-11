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
