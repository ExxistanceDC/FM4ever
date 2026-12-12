// The profile save's timing line; see save_timing.h.
//
// Guest pieces (default.xex 0.0.4.8,
// FM4ever's own analysis, -2.3):
//   sub_8242CBA8  the profile database's save (r3 = profile): sub_82418A00 marks the pending change-log rows
//                 ("UPDATE ...ChangeTracking SET TransactionId = ... WHERE _rowid_ IN (SELECT ... LIMIT n)"), the
//                 database's save slot (vtable) runs sub_82858DF0, then sub_8242AE50 ("SELECT * FROM ...ChangeTracking
//                 WHERE TransactionId = ...") and sub_82418CA8 ("UPDATE ... SET TransactionId = 0 ...") hand them on.
//   sub_82435128  the profile file's save (r3 = profile, r4 = commit): if saving is on (+0x1A) and the profile is
//                 dirty (+0x18), sub_8242C7F0 writes ForzaProfile, then [profile+0xC] vtable +0x9C / +0x98 commits
//                 the content package. Most callers run it right after sub_8242CBA8.
//   sub_82858DF0  ATTACH a fresh tmpdb, copy the prefixed tables into it (the object's vtable +0x34), sub_828582E8,
//                 DETACH; under the database's critical section.
//   sub_828582E8  opens the temporary database's file, puts a CSecurityStream (sub_8296D3E8) and a CCompressionStream
//                 (sub_82971F20) on the output stream, streams the file through them (vtable +0xD0), releases them.
//   sub_82CA7DB8  CCompressionStream's write (sub_8296A070) compresses each chunk with it (method 0; sub_82C84238 is
//                 method 1), then writes [u32 compressed][u32 raw][data] to the security stream.
//   sub_8296E360  CSecurityStream's finish (its destructor's): XeKeysAesCbcUsingKey, the HMAC (sub_8275DBC8,
//                 sub_82693768), then the digest, header and ciphertext written to the file stream.
//   sub_82968FE0  the file stream's zero fill to the slot's end. Its writes (sub_8296A2C8) and close
//                 (sub_8296B2A0) are game\garage.cpp's hooks, timed through Scope.
#include "game/save_timing.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include <fmt/format.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/system/thread.h>

#include "app/dev_tools.h"
#include "game/block_deflate.h"
#include "game/garage.h"
#include "game/offline_achievements.h"
#include "game/sql_probe.h"
#include "game/stutter_log.h"

FM4_DEV_CVAR_BOOL(fm4_debug_save_timing_off, false, "FM4",
                  "Test aid: the profile save's timing hooks pass straight through (no clock, "
                  "no line), to compare saved bytes with and without them "
                  "(fm4_debug_save_check)")
    .debug_only();

REX_EXTERN(__imp__sub_8242CBA8);
REX_EXTERN(__imp__sub_82435128);
REX_EXTERN(__imp__sub_82418A00);
REX_EXTERN(__imp__sub_8242AE50);
REX_EXTERN(__imp__sub_82418CA8);
REX_EXTERN(__imp__sub_8242C7F0);
REX_EXTERN(__imp__sub_82858DF0);
REX_EXTERN(__imp__sub_828582E8);
REX_EXTERN(__imp__sub_82CA7DB8);
REX_EXTERN(__imp__sub_82C84238);
REX_EXTERN(__imp__sub_8296D3E8);
REX_EXTERN(__imp__sub_8296E360);
REX_EXTERN(__imp__sub_82968FE0);

namespace fm4::save_timing {
namespace {

using Clock = std::chrono::steady_clock;

double NowMs() { return std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count(); }

// One save part on its thread (the database's or the profile file's), then the line's record.
struct Record {
  StageClock clock;
  bool database = false;  // sub_82858DF0 ran: the database file was written
  uint32_t writes = 0;    // file stream writes
  uint64_t database_bytes = 0;
  int64_t cars = -1, parts = -1, changes = -1;
  double count_ms = 0.0;
  uint32_t profile = 0;
  std::thread::id thread;
  bool game_thread = false;
  std::string thread_name;
  double end_ms = 0.0;
};

thread_local Record t_record;

// fm4_debug_save_timing_off: every hook passes straight through (the end-user build: never).
bool Off() {
  static const bool off = REXCVAR_GET(fm4_debug_save_timing_off);
  return off;
}

// A database part waiting for the profile file part that usually follows it (one line for both).
std::mutex g_pending_mutex;
Record g_pending;
bool g_has_pending = false;  // under the mutex
std::atomic<bool> g_pending_flag{false};
constexpr double kMergeMs = 2000.0, kFlushMs = 500.0;

std::string ThreadName() {
  auto* thread = rex::runtime::Thread::GetCurrentThread();
  return thread ? thread->thread_name() : std::string();
}

void Emit(const Record& r) {
  const std::string rows =
      r.cars >= 0 || r.parts >= 0 || r.changes >= 0
          ? fmt::format("{} cars, {} parts, {} change-log rows (counted in {:.1f} ms, before the save)", r.cars,
                        r.parts, r.changes, r.count_ms)
          : std::string("rows not counted");
  const std::string bytes = r.database_bytes ? fmt::format("; database {} bytes", r.database_bytes)
                            : r.database     ? std::string()
                                             : std::string("; database not saved");
  const std::string named = r.thread_name.empty() ? std::string() : fmt::format(" '{}'", r.thread_name);
  const std::string where = r.game_thread ? fmt::format("on the game thread{}", named)
                                          : fmt::format("on another thread{} (not the game thread)", named);
  REXLOG_INFO("[garage] profile save: total {:.1f} ms ({}); {}{}; {}", r.clock.total_ms(), r.clock.List(), rows,
              bytes, where);
  fm4::stutter::NoteProfileSave(r.clock.total_ms());
}

// The record this thread completed, taken (and the thread's own cleared).
Record Take() {
  Record r = std::move(t_record);
  t_record = Record{};
  r.thread = std::this_thread::get_id();
  r.game_thread = fm4::stutter::OnGameThread();
  r.thread_name = ThreadName();
  r.end_ms = NowMs();
  return r;
}

bool Wrote(const Record& r) { return r.database || r.writes > 0; }

// A stage inside a save on this thread; outside one (or switched off) the call passes straight through.
void Nested(Stage stage, PPCFunc* original, PPCContext& ctx, uint8_t* base) {
  if (Off() || t_record.clock.depth() == 0) {
    original(ctx, base);
    return;
  }
  const bool entered = t_record.clock.Enter(stage, NowMs());
  original(ctx, base);
  if (entered) t_record.clock.Leave(NowMs());
}

// A save function that may be the outermost: true when this call was (its record is then complete). `counted`: the
// rows counted before it, for the outermost's record.
bool Outer(Stage stage, uint32_t profile, PPCFunc* original, PPCContext& ctx, uint8_t* base,
           const Record* counted = nullptr) {
  if (Off()) {
    original(ctx, base);
    return false;
  }
  const bool outer = t_record.clock.depth() == 0;
  if (outer) {
    t_record = Record{};
    t_record.profile = profile;
    if (counted) {
      t_record.cars = counted->cars;
      t_record.parts = counted->parts;
      t_record.changes = counted->changes;
      t_record.count_ms = counted->count_ms;
    }
  }
  const bool entered = t_record.clock.Enter(stage, NowMs());
  original(ctx, base);
  if (entered) t_record.clock.Leave(NowMs());
  return outer && entered;
}

void StorePending(Record&& r) {
  std::lock_guard lock(g_pending_mutex);
  if (g_has_pending) Emit(g_pending);
  g_pending = std::move(r);
  g_has_pending = true;
  g_pending_flag.store(true, std::memory_order_relaxed);
}

// The profile file part ended: one line with the database part before it (same thread and profile, just before),
// else each on its own.
void FinishProfileFile(Record&& r) {
  std::lock_guard lock(g_pending_mutex);
  if (g_has_pending && g_pending.thread == r.thread && g_pending.profile == r.profile &&
      r.end_ms - g_pending.end_ms < kMergeMs) {
    if (Wrote(r)) {
      g_pending.clock.Add(r.clock);
      g_pending.writes += r.writes;
    }
    Emit(g_pending);
    g_has_pending = false;
    g_pending_flag.store(false, std::memory_order_relaxed);
    return;
  }
  if (Wrote(r)) Emit(r);
}

}  // namespace

Scope::Scope(Stage stage) {
  if (Off() || t_record.clock.depth() == 0) return;
  open_ = t_record.clock.Enter(stage, NowMs());
  if (stage == kWrite) ++t_record.writes;
}

Scope::~Scope() {
  if (open_) t_record.clock.Leave(NowMs());
}

void NoteDatabaseBytes(uint64_t bytes) {
  if (!Off() && t_record.clock.depth() > 0) t_record.database_bytes = bytes;
}

void FlushPending() {
  if (!g_pending_flag.load(std::memory_order_relaxed)) return;
  std::lock_guard lock(g_pending_mutex);
  if (!g_has_pending || NowMs() - g_pending.end_ms < kFlushMs) return;
  Emit(g_pending);
  g_has_pending = false;
  g_pending_flag.store(false, std::memory_order_relaxed);
}

bool TimingOff() { return Off(); }

}  // namespace fm4::save_timing

using namespace fm4::save_timing;

// The database's save (r3 = profile): the outermost part of a save. Its rows are counted just before it, outside its
// time, when it will save (saving on: profile+0x1A, the function's own first test) and the line will be written.
REX_HOOK_RAW(sub_8242CBA8) {
  fm4::offline_achievements::BeforeProfileSave(ctx, base);  // a race end's rule pushes first
  const uint32_t profile = ctx.r3.u32;
  Record counted;
  const auto* logger = rex::GetLoggerRaw(rex::log::core());
  if (!Off() && t_record.clock.depth() == 0 && profile && base[profile + 0x1A] != 0 && logger &&
      logger->should_log(spdlog::level::info)) {
    const double start = NowMs();
    fm4::garage::CountRows(ctx, base, profile, &counted.cars, &counted.parts, &counted.changes);
    counted.count_ms = NowMs() - start;
  }
  if (!Outer(kRest, profile, __imp__sub_8242CBA8, ctx, base, &counted)) return;
  Record r = Take();
  if (Wrote(r)) StorePending(std::move(r));
}

// The profile file's save (r3 = profile): after the database's, the same line.
REX_HOOK_RAW(sub_82435128) {
  fm4::offline_achievements::BeforeProfileSave(ctx, base);  // a race end's rule pushes first
  const uint32_t profile = ctx.r3.u32;
  if (!Outer(kRest, profile, __imp__sub_82435128, ctx, base)) return;
  FinishProfileFile(Take());
}

// The database file written (attach, copy, detach; the serialisation inside it is its own stage).
REX_HOOK_RAW(sub_82858DF0) {
  if (!Off()) t_record.database = true;
  if (!Outer(kTables, 0, __imp__sub_82858DF0, ctx, base)) return;
  Record r = Take();  // saved outside sub_8242CBA8: a line of its own
  r.database = true;
  Emit(r);
}

REX_HOOK_RAW(sub_828582E8) { Nested(kSerialise, __imp__sub_828582E8, ctx, base); }
// (The development build's fm4_debug_sql_timing also sums every deflate call by its guest caller, game\sql_probe.h.)
// A race-time database block is deflated natively instead (game\block_deflate.h); the save's chunks never
// are, so they keep the game's deflate and bytes.
REX_HOOK_RAW(sub_82CA7DB8) {
  fm4::sql_probe::Compression probe(ctx, base);
  if (fm4::block_deflate::Deflate(ctx, base)) return;
  Nested(kDeflate, __imp__sub_82CA7DB8, ctx, base);
}
REX_HOOK_RAW(sub_82C84238) {
  fm4::sql_probe::Compression probe(ctx, base);
  Nested(kDeflate, __imp__sub_82C84238, ctx, base);
}
REX_HOOK_RAW(sub_8296D3E8) { Nested(kEncrypt, __imp__sub_8296D3E8, ctx, base); }
REX_HOOK_RAW(sub_8296E360) { Nested(kEncrypt, __imp__sub_8296E360, ctx, base); }
REX_HOOK_RAW(sub_82968FE0) { Nested(kWrite, __imp__sub_82968FE0, ctx, base); }
REX_HOOK_RAW(sub_82418A00) { Nested(kChangeLog, __imp__sub_82418A00, ctx, base); }
REX_HOOK_RAW(sub_8242AE50) { Nested(kChangeLog, __imp__sub_8242AE50, ctx, base); }
REX_HOOK_RAW(sub_82418CA8) { Nested(kChangeLog, __imp__sub_82418CA8, ctx, base); }
REX_HOOK_RAW(sub_8242C7F0) { Nested(kProfileFile, __imp__sub_8242C7F0, ctx, base); }
