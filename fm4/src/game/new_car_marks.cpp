// The make tiles' "new car" answers kept between steps; see new_car_marks.h.
#include "game/new_car_marks.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/dev_tools.h"
#include "game/guest_debug.h"
#include "game/new_car_marks_core.h"

REXCVAR_DEFINE_BOOL(fm4_new_car_mark_cache, true, "FM4",
                    "The make tiles' \"new car\" answers kept while nothing they read changes (slow "
                    "scrolling through the makes with a big garage); false = the game's query on every ask");
FM4_DEV_CVAR_BOOL(fm4_debug_new_car_mark_verify, false, "FM4",
                  "Test aid: every make tile's \"new car\" ask runs the game's query and is compared with the "
                  "kept answer; disagreements are counted and logged ([new-car marks]), with a summary every "
                  "10 s while the tiles ask and each statement that drops the kept answers");

REX_EXTERN(__imp__sub_8240B4C0);  // (make id) -> unseen DLC cars of the make
REX_EXTERN(__imp__sub_828540C8);  // the game's other statement runner (prepare, step, finalize)
REX_EXTERN(__imp__sub_82420B40);  // rebuild the content table the car functions read
REX_EXTERN(__imp__sub_82C15FA0);  // sqlite3_step
REX_EXTERN(__imp__sub_82C158A8);  // sqlite3_open
REX_EXTERN(__imp__sub_82C08000);  // sqlite3_close

namespace fm4::new_car_marks {
namespace {

constexpr size_t kMaxStatement = 0x10000;  // longer texts are treated as writes

Cache g_cache;

// Inside one of the game's two statement runners on this thread (CDatabase::Query, sub_828540C8).
thread_local int t_runner = 0;

// Counts since the last scene line.
std::atomic<uint64_t> g_asks{0}, g_kept{0}, g_reads{0}, g_writes{0}, g_other_runs{0}, g_rebuilds{0};
std::atomic<uint64_t> g_outside_steps{0}, g_connections{0};
std::atomic<uint64_t> g_compared{0}, g_wrong{0}, g_changed{0};
std::atomic<int> g_wrong_lines{0}, g_write_lines{0};
std::atomic<int64_t> g_last_summary{0};  // steady_clock ticks of the last verify summary

// The last answer read for each make, whatever its generation: counts the asks whose fresh answer differs from the
// previous one (a change the generation caught).
std::mutex g_last_mutex;
std::unordered_map<uint32_t, uint64_t> g_last;

void NoteRead(uint32_t make, uint64_t value) {
  std::lock_guard lock(g_last_mutex);
  const auto [it, added] = g_last.try_emplace(make, value);
  if (!added && it->second != value) {
    g_changed.fetch_add(1, std::memory_order_relaxed);
    it->second = value;
  }
}

// The counts since the last line, logged under `head`.
void Summary(const std::string& head) {
  const uint64_t asks = g_asks.exchange(0, std::memory_order_relaxed);
  const uint64_t kept = g_kept.exchange(0, std::memory_order_relaxed);
  const uint64_t reads = g_reads.exchange(0, std::memory_order_relaxed);
  const uint64_t writes = g_writes.exchange(0, std::memory_order_relaxed);
  const uint64_t other = g_other_runs.exchange(0, std::memory_order_relaxed);
  const uint64_t rebuilds = g_rebuilds.exchange(0, std::memory_order_relaxed);
  const uint64_t compared = g_compared.exchange(0, std::memory_order_relaxed);
  const uint64_t wrong = g_wrong.exchange(0, std::memory_order_relaxed);
  const uint64_t changed = g_changed.exchange(0, std::memory_order_relaxed);
  const uint64_t outside = g_outside_steps.exchange(0, std::memory_order_relaxed);
  const uint64_t connections = g_connections.exchange(0, std::memory_order_relaxed);
  g_write_lines.store(0, std::memory_order_relaxed);
  if (!asks) return;
  const std::string moved = fmt::format("generation moved by {} writes, {} other statements, {} content rebuilds, {} "
                                        "steps outside the runners, {} database opens / closes",
                                        writes, other, rebuilds, outside, connections);
  if (REXCVAR_GET(fm4_debug_new_car_mark_verify)) {
    REXLOG_INFO("[new-car marks] {}: {} asks, every one read (verify); {} had a kept answer, {} disagreed; {} fresh "
                "answers changed; {}",
                head, asks, compared, wrong, changed, moved);
  } else {
    REXLOG_INFO("[new-car marks] {}: {} asks, {} answered from the kept answers, {} read; {} fresh answers changed; {}",
                head, asks, kept, reads, changed, moved);
  }
}

}  // namespace

Statement::Statement(const PPCContext& ctx, const uint8_t* base) {
  ++t_runner;
  const uint32_t text = ctx.r5.u32;
  write_ = !text || !IsPlainSelect(reinterpret_cast<const char*>(base + text), kMaxStatement);
  if (!write_) return;
  g_writes.fetch_add(1, std::memory_order_relaxed);
  g_cache.Bump();
  // Verify mode: the statements that drop kept answers, once the tiles have asked (at most 40 a summary).
  if (REXCVAR_GET(fm4_debug_new_car_mark_verify) && text && g_asks.load(std::memory_order_relaxed) &&
      g_write_lines.fetch_add(1, std::memory_order_relaxed) < 40) {
    REXLOG_INFO("[new-car marks] dropped by: {}", fm4::GuestString(base, text, 160));
  }
}

Statement::~Statement() {
  if (write_) g_cache.Bump();
  --t_runner;
}

void OnScene() {
  g_cache.Bump();
  Summary("since the last scene");
}

}  // namespace fm4::new_car_marks

using namespace fm4::new_car_marks;

// The make tile's "new car" count (r3 = make id; returns the count in r3).
REX_HOOK_RAW(sub_8240B4C0) {
  if (!REXCVAR_GET(fm4_new_car_mark_cache)) {
    __imp__sub_8240B4C0(ctx, base);
    return;
  }
  const uint32_t make = ctx.r3.u32;
  const bool verify = REXCVAR_GET(fm4_debug_new_car_mark_verify);
  g_asks.fetch_add(1, std::memory_order_relaxed);
  uint64_t kept = 0;
  const bool have = g_cache.Lookup(make, &kept);
  if (have && !verify) {
    g_kept.fetch_add(1, std::memory_order_relaxed);
    ctx.r3.u64 = kept;
    return;
  }
  const uint64_t started = g_cache.Generation();
  __imp__sub_8240B4C0(ctx, base);
  const uint64_t value = ctx.r3.u64;
  g_reads.fetch_add(1, std::memory_order_relaxed);
  if (have) {
    g_compared.fetch_add(1, std::memory_order_relaxed);
    if (value != kept) {
      g_wrong.fetch_add(1, std::memory_order_relaxed);
      if (g_wrong_lines.fetch_add(1, std::memory_order_relaxed) < 20) {
        REXLOG_WARN("[new-car marks] verify: make {} kept {} but the game's query gave {}", make, kept, value);
      }
    }
  }
  NoteRead(make, value);
  g_cache.Store(make, value, started);
  if (verify) {
    // A summary every 10 s while the tiles ask (a scroll stays in one scene; "back" is no go-to-scene call).
    const int64_t now = std::chrono::steady_clock::now().time_since_epoch().count();
    int64_t last = g_last_summary.load(std::memory_order_relaxed);
    if (!last) {
      g_last_summary.compare_exchange_strong(last, now, std::memory_order_relaxed);
    } else if (std::chrono::steady_clock::duration(now - last) >= std::chrono::seconds(10) &&
               g_last_summary.compare_exchange_strong(last, now, std::memory_order_relaxed)) {
      Summary("the last 10 s");
    }
  }
}

// The game's other statement runner: may write, so the generation moves before and after it.
REX_HOOK_RAW(sub_828540C8) {
  g_other_runs.fetch_add(1, std::memory_order_relaxed);
  g_cache.Bump();
  ++t_runner;
  __imp__sub_828540C8(ctx, base);
  --t_runner;
  g_cache.Bump();
}

// sqlite3_step: the game steps statements only inside its two runners (sub_8285DC68, sub_828540C8; SQLite's own
// sqlite3_exec and VACUUM run inside them). A step anywhere else is not known to read only, so it moves the
// generation before and after.
REX_HOOK_RAW(sub_82C15FA0) {
  if (t_runner) {
    __imp__sub_82C15FA0(ctx, base);
    return;
  }
  g_outside_steps.fetch_add(1, std::memory_order_relaxed);
  g_cache.Bump();
  __imp__sub_82C15FA0(ctx, base);
  g_cache.Bump();
}

// sqlite3_open / sqlite3_close: a database connection made or ended (the game opens its databases with them).
REX_HOOK_RAW(sub_82C158A8) {
  g_connections.fetch_add(1, std::memory_order_relaxed);
  g_cache.Bump();
  __imp__sub_82C158A8(ctx, base);
  g_cache.Bump();
}

REX_HOOK_RAW(sub_82C08000) {
  g_connections.fetch_add(1, std::memory_order_relaxed);
  g_cache.Bump();
  __imp__sub_82C08000(ctx, base);
  g_cache.Bump();
}

// The content table rebuild: the car functions' answers may change.
REX_HOOK_RAW(sub_82420B40) {
  g_rebuilds.fetch_add(1, std::memory_order_relaxed);
  g_cache.Bump();
  __imp__sub_82420B40(ctx, base);
  g_cache.Bump();
}
