// Track textures whose load failed for lack of room are
// asked for again (base port, an original-game bug fix).
//
// The fault [V, the player's run on Rally di Positano route A and a forced failure on the benchmark replay]:
// a track texture is a resource of the game's streamer ([0x82DC3888]). A request (sub_82A7EA58 ->
// sub_82A7E820) sets the resource's target state +0x28 to 4 and queues it; the streamer's thread
// (sub_82A7E798 -> sub_82A7E1A8 -> sub_82A7DD90 for the main list, sub_82A7D848 for the fast lists) loads a
// resource whose state +0x24 is 0 and target 4 (state 3 while it loads) through the resource's load
// (vtable +72, sub_82865A10 -> sub_82964620 -> sub_82868370 for a .bix, sub_828684F0 for a .bin). When that
// returns 0 - as it does when streamingGPU (sub_822B1850, tag 0x20) has no room for the texture - the
// thread sets state 6 and nothing ever asks again: sub_82A7EA58 returns at once for a resource whose target is already 4, and the track's stream
// object keeps holding the failed resource for as long as a streamed section lists the slot. The slot then
// draws its 32-pixel resident tile for that whole stretch of the track. On Positano route A the pre-race pan
// held section 62's 106 MB when the race started; the race's first sections were asked for on top, the
// 180.5 MB pool filled and 72 loads failed in one tick (40 textures, the town backdrop's among them); a
// second later 53 MB were free, and none of them was asked for again in the following 40 s.
//
// The fix: a load that failed in streamingGPU (an allocation failure inside sub_82865A10 for a track texture
// path) is noted; on the game thread, after the track's visibility update, a noted resource that is still
// wanted (state 6, target 4, the same file) is put back to state 0 / target 0 under its own lock and
// requested again through the game's own sub_82A7EA58 (priority 0x7FFFFFFE, "soon", as stripe_fix.cpp
// uses), when it is due (0.25 s after the failure, then 0.5, 1, every 2 s) and when the free bytes of
// streamingGPU cover it (plus 1 MB). A successful load is untouched; a load that failed for another reason
// (file not found) is left failed, as the game has it. fm4_debug_no_stream_retry (test runs) turns it off.
#include "game/stream_retry.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/dev_tools.h"
#include "game/guest_call.h"
#include "game/guest_debug.h"
#include "game/stream_retry_policy.h"

FM4_DEV_CVAR_BOOL(fm4_debug_no_stream_retry, false, "FM4",
                  "Test runs: leave track textures that failed to load for lack of room failed, as the "
                  "game did (no second request)");

REX_EXTERN(__imp__sub_82865A10);
REX_EXTERN(sub_82A7EA58);  // the streamer's request(streamer, resource, priority)
REX_EXTERN(__imp__RtlEnterCriticalSection);
REX_EXTERN(__imp__RtlLeaveCriticalSection);

namespace {

using fm4::guest::Load32;
using fm4::guest::Store32;

constexpr uint32_t kStreamer = 0x82DC3888;      // [kStreamer] = the resource streamer (stripe_fix.cpp)
constexpr uint32_t kStreamHeap = 0x82D9BA2C;    // streamingGPU (guest_memory.cpp): +0x28 size, +0x34 used
constexpr uint32_t kResourceLock = 0x04;        // a resource's critical section
constexpr uint32_t kResourceState = 0x24, kResourceTarget = 0x28;
constexpr uint32_t kResourcePath = 0x68, kResourcePathCapacity = 0x7C;  // std::string (sub_82925AD8)
constexpr uint32_t kStateNone = 0, kStateLoaded = 2, kStateLoading = 3, kStateReady = 4, kStateFailed = 6;
constexpr uint32_t kRequestSoon = 0x7FFFFFFE;
constexpr uint64_t kMargin = 1u << 20;

thread_local uint32_t t_resource = 0;  // the resource sub_82A7DD90 loads on this thread
thread_local bool t_no_room = false;
thread_local uint32_t t_need = 0;

struct Entry {
  uint32_t resource;
  std::string path;
  fm4::stream_retry::Pending p;
  bool asked = false;  // asked again, waiting for the outcome
};

std::mutex g_mutex;
std::vector<Entry> g_entries;
std::atomic<uint32_t> g_count{0};
uint32_t g_asked = 0, g_loaded = 0;  // since the last log line
double g_last_update = -1.0, g_last_log = -1e9;

double Now() {
  using namespace std::chrono;
  static const steady_clock::time_point t0 = steady_clock::now();
  return duration<double>(steady_clock::now() - t0).count();
}

std::string ResourcePath(const uint8_t* base, uint32_t resource) {
  const uint32_t s = resource + kResourcePath;
  const uint32_t text = Load32(base, resource + kResourcePathCapacity) >= 16 ? Load32(base, s) : s;
  return text ? fm4::GuestString(base, text, 200) : std::string();
}

// game:\Media\tracks\<env>\bin\_0x<id>.bix / _B.bix / .bin (sub_8291E208) or patch_bin\.
bool TrackTexturePath(std::string p) {
  for (char& c : p) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (p.find("\\tracks\\") == std::string::npos || p.find("\\_0x") == std::string::npos) return false;
  return p.size() > 4 && (p.compare(p.size() - 4, 4, ".bix") == 0 || p.compare(p.size() - 4, 4, ".bin") == 0);
}

}  // namespace

namespace fm4::stream_retry {

void OnAlloc(uint32_t tag, uint32_t size, uint32_t result) {
  if (!t_resource || result != 0 || (tag & 0x3F) != 0x20) return;
  t_no_room = true;
  t_need = std::max(t_need, size);
}

void NoteNoRoom(uint32_t size) {
  if (!t_resource) return;
  t_no_room = true;
  t_need = std::max(t_need, size);
}

void Clear() {
  std::lock_guard lock(g_mutex);
  g_entries.clear();
  g_count.store(0);
}

void Update(PPCContext& ctx, uint8_t* base) {
  if (!g_count.load(std::memory_order_relaxed)) return;
  const double now = Now();
  std::lock_guard lock(g_mutex);
  if (now - g_last_update < 0.1) return;
  g_last_update = now;

  // Outcomes of the second requests, and entries no longer wanted.
  for (auto it = g_entries.begin(); it != g_entries.end();) {
    const uint32_t r = it->resource;
    const uint32_t state = Load32(base, r + kResourceState), target = Load32(base, r + kResourceTarget);
    if (it->asked && (state == kStateReady || state == kStateLoaded)) {
      ++g_loaded;
      it = g_entries.erase(it);
      continue;
    }
    if (it->asked && state == kStateFailed) {  // failed again, not for lack of room (else noted again)
      it = g_entries.erase(it);
      continue;
    }
    // Asked again and queued or loading; or just failed, the streamer thread setting state 6 after the load.
    const bool waiting = (it->asked && state != kStateFailed) || (!it->asked && state == kStateLoading);
    if (!waiting && (state != kStateFailed || target != kStateReady || ResourcePath(base, r) != it->path)) {
      it = g_entries.erase(it);  // released, reused or loaded by the game itself
      continue;
    }
    ++it;
  }

  std::vector<Pending> due;
  std::vector<size_t> index;
  for (size_t i = 0; i < g_entries.size(); ++i) {
    if (g_entries[i].asked) continue;
    due.push_back(g_entries[i].p);
    index.push_back(i);
  }
  const uint64_t size = Load32(base, kStreamHeap + 0x28), used = Load32(base, kStreamHeap + 0x34);
  const std::vector<size_t> picked = PickRetries(due, now, size > used ? size - used : 0, kMargin);
  if (!picked.empty()) {
    fm4::guest::Guest g(ctx, base);
    const uint32_t streamer = Load32(base, kStreamer);
    for (size_t k : picked) {
      Entry& e = g_entries[index[k]];
      const uint32_t r = e.resource;
      if (!streamer) break;
      g.Call(__imp__RtlEnterCriticalSection, {r + kResourceLock});
      const bool still = Load32(base, r + kResourceState) == kStateFailed &&
                         Load32(base, r + kResourceTarget) == kStateReady;
      if (still) {
        Store32(base, r + kResourceState, kStateNone);
        Store32(base, r + kResourceTarget, kStateNone);
      }
      g.Call(__imp__RtlLeaveCriticalSection, {r + kResourceLock});
      if (!still) continue;
      g.Call(sub_82A7EA58, {streamer, r, kRequestSoon});
      e.asked = true;
      ++e.p.tries;
      ++g_asked;
    }
  }
  g_count.store(static_cast<uint32_t>(g_entries.size()));
  if ((g_asked || g_loaded) && now - g_last_log >= 5.0) {
    g_last_log = now;
    REXLOG_INFO("[stream] track textures that failed for lack of room: {} asked for again, {} loaded since; "
                "{} waiting; streamingGPU used {:.1f} of {:.1f} MB",
                g_asked, g_loaded, g_entries.size(), static_cast<double>(used) / 1048576.0,
                static_cast<double>(size) / 1048576.0);
    g_asked = g_loaded = 0;
  }
}

}  // namespace fm4::stream_retry

// sub_82865A10(resource): a resource's load (its vtable +72), called by both of the streamer thread's paths
// (sub_82A7DD90 for the main list, sub_82A7D848 for the fast lists); 0 = failed, and the caller then sets
// state 6.
REX_HOOK_RAW(sub_82865A10) {
  const uint32_t resource = ctx.r3.u32;
  t_resource = resource;
  t_no_room = false;
  t_need = 0;
  __imp__sub_82865A10(ctx, base);
  t_resource = 0;
  if (!t_no_room || (ctx.r3.u32 & 0xFF) != 0 || REXCVAR_GET(fm4_debug_no_stream_retry)) return;
  std::string path = ResourcePath(base, resource);
  if (!TrackTexturePath(path)) return;
  const double now = Now();
  std::lock_guard lock(g_mutex);
  for (Entry& e : g_entries) {
    if (e.resource != resource) continue;
    e.path = std::move(path);
    e.asked = false;
    e.p.need = t_need;
    e.p.next_try = now + fm4::stream_retry::RetryDelay(e.p.tries);
    return;
  }
  Entry e{resource, std::move(path), {}, false};
  e.p.need = t_need;
  e.p.next_try = now + fm4::stream_retry::RetryDelay(0);
  g_entries.push_back(std::move(e));
  g_count.store(static_cast<uint32_t>(g_entries.size()));
}
