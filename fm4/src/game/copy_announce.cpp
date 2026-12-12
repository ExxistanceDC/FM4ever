// The game's memory copies into watched physical memory, announced before they run.
//
// The renderer versions guest physical memory through the SDK's write watches: a page it has read is
// write-protected, and the first guest write to it faults; the fault handler takes the SDK's global
// lock, tells the invalidation callbacks (renderer\capture\memory_tracker.cpp stamps the page, keeps
// its old bytes for draws still queued) and unprotects the page. While scrolling the car makes, one
// worker thread's copies took about 240 such faults a step, one 4 KB page each, and the game thread
// waited for the lock behind them (about 3 ms a step).
//
// The copies are the game's memcpy: sub_8275D350 (r3 destination, r4 source, r5 length; returns r3)
// copies under 256 bytes with sub_827659B0, otherwise a head up to the next 128 bytes and the tail with
// sub_827659B0 and the 128-byte body between with sub_82762ED4 / sub_82762BB0. sub_827659B0 (the same
// arguments) is also called on its own from about 2,300 places. Both write every byte of
// [destination, destination + length) and nothing else, so the pages a copy will fault on are known
// at its start: the hooks below tell the callbacks of the destination's watched pages there, in one
// lock hold, exactly as the SDK's file reads do (xfile.cpp: TriggerCallbacks over the buffer before
// the read). The copy then runs without faulting.
//
// Why the result is the same:
//   - The same pages: a write fault tells the callbacks of the page written; the copy writes every
//     page of its range, so each watched page in it would have faulted. The callbacks are told of the
//     range (whole host pages, as a fault's), the watches of exactly that range are cleared, and only
//     in the destination's own view (a fault unprotects only the view it came through).
//   - Before the bytes change: the announcement comes before the first write, as a fault does, so the
//     tracker's copies for queued draws hold the old bytes, and a resolve's expected write-back
//     (page_quiet_) is handled by the same code a fault runs.
//   - Read-watched pages (data still to come from the GPU) get their data first, without the lock, as
//     the file reads do; a fault would have waited for it at the first touch.
//   - A page watched again after the announcement (the renderer reading it meanwhile) faults on the
//     copy's write as before.
//   - Pages the tracker had not armed may be stamped too (a range is stamped whole); an unarmed page is
//     stamped again when anything next versions it, so no extra reload follows.
// Destinations outside the physical views (most copies) cost one comparison. The check for a watched
// page reads the heap's records without the lock, as a hint: a page found unwatched that is watched
// meanwhile faults as before, one found watched is checked again under the lock.
//
// fm4_debug_copy_announce (development build): on, off (the faults as before, to compare in one build),
// verify (each announcement checked under the lock: every page watched before it reached the
// callbacks, none is left watched, none outside the copy was told of; counted in [copy-announce]).
#include "game/copy_announce.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>
#include <rex/thread/mutex.h>
#include "app/dev_tools.h"

FM4_DEV_CVAR_STRING(fm4_debug_copy_announce, "on", "FM4",
                    "Development: the game's memory copies into watched physical memory announced "
                    "before they run, one lock hold instead of a fault per page: on, off (the faults "
                    "as before), verify (each announcement checked; [copy-announce] with "
                    "fm4_debug_wait_report)");

REX_EXTERN(__imp__sub_8275D350);
REX_EXTERN(__imp__sub_827659B0);

namespace {

using rex::memory::PageAccess;

enum class Mode { kOff, kOn, kVerify };

Mode CurrentMode() {
#if FM4EVER_DEV_TOOLS
  static const Mode mode = [] {
    const std::string value = REXCVAR_GET(fm4_debug_copy_announce);
    if (value == "off") return Mode::kOff;
    if (value == "verify") return Mode::kVerify;
    if (value != "on") {
      REXLOG_WARN("[copy-announce] fm4_debug_copy_announce = '{}' is not on / off / verify; left on", value);
    }
    return Mode::kOn;
  }();
  return mode;
#else
  return Mode::kOn;
#endif
}

#if FM4EVER_DEV_TOOLS
std::atomic<bool> g_counting{false};
// The counters (copy_announce.h), as atomics: no lock on the copies' path.
struct Counters {
  std::atomic<uint64_t> copies[2], announced[2], pages[2], ns[2];
  std::atomic<uint64_t> verify_watched{0}, verify_missed{0}, verify_left{0}, verify_extra{0};
};
Counters g_stats;

uint64_t NowNs() {
  return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                      std::chrono::steady_clock::now().time_since_epoch())
                      .count());
}

// Verify mode: the ranges the invalidation callbacks are told of while this thread announces.
thread_local std::vector<std::pair<uint32_t, uint32_t>>* t_told = nullptr;

std::pair<uint32_t, uint32_t> TellCallback(void*, uint32_t physical_address, uint32_t length, bool) {
  if (t_told) t_told->emplace_back(physical_address, length);
  return {0, UINT32_MAX};  // no say in what is unwatched
}

void RegisterTellCallback(rex::memory::Memory* memory) {
  static std::once_flag once;
  std::call_once(once, [memory] {
    memory->RegisterPhysicalMemoryInvalidationCallback(TellCallback, nullptr);
    REXLOG_INFO("[copy-announce] verify: every announcement checked under the lock");
  });
}
#endif

// The start of the next host page of `heap`'s view after guest address `v` (the 4 KB view sits
// 0x1000 off its host pages).
uint64_t NextHostPage(uint64_t v, uint32_t page, uint32_t offset) {
  return ((v + offset) & ~uint64_t(page - 1)) + page - offset;
}

// Whether a host page of [address, end) may be watched (or read-watched) in `heap`'s view. The heap's
// records, read without the lock: a hint (see the top).
bool MayBeWatched(const rex::memory::PhysicalHeap* heap, uint32_t address, uint64_t end, uint32_t page) {
  const uint32_t offset = heap->host_address_offset();
  for (uint64_t v = address; v < end; v = NextHostPage(v, page, offset)) {
    if (heap->ExpectedHostAccess(uint32_t(v)) != PageAccess::kReadWrite) return true;
  }
  return false;
}

#if FM4EVER_DEV_TOOLS
// Verify mode: the announcement, checked (the caller holds the lock around it).
void AnnounceVerified(rex::memory::PhysicalHeap* heap, uint32_t address, uint64_t end, uint32_t page) {
  const uint32_t offset = heap->host_address_offset();
  std::vector<uint32_t> watched;  // physical addresses of the pages watched before
  for (uint64_t v = address; v < end; v = NextHostPage(v, page, offset)) {
    if (heap->ExpectedHostAccess(uint32_t(v)) == PageAccess::kReadOnly) {
      watched.push_back(heap->GetPhysicalAddress(uint32_t(v)));
    }
  }
  std::vector<std::pair<uint32_t, uint32_t>> told;
  t_told = &told;
  heap->TriggerCallbacks(rex::thread::global_critical_region::AcquireDirect(), address,
                         uint32_t(end - address), true, true);
  t_told = nullptr;
  uint64_t missed = 0, left = 0, extra = 0;
  for (const uint32_t p : watched) {
    const bool reached = std::any_of(told.begin(), told.end(), [p](const auto& r) {
      return p >= r.first && uint64_t(p) < uint64_t(r.first) + r.second;
    });
    missed += reached ? 0 : 1;
  }
  for (uint64_t v = address; v < end; v = NextHostPage(v, page, offset)) {
    left += heap->ExpectedHostAccess(uint32_t(v)) == PageAccess::kReadOnly ? 1 : 0;
  }
  const uint32_t first = heap->GetPhysicalAddress(address) / page;
  const uint32_t last = heap->GetPhysicalAddress(uint32_t(end - 1)) / page;
  for (const auto& [at, length] : told) {
    if (!length) continue;
    const uint32_t told_first = at / page, told_last = uint32_t((uint64_t(at) + length - 1) / page);
    extra += uint64_t(told_first < first ? first - told_first : 0) + (told_last > last ? told_last - last : 0);
  }
  static std::atomic<uint32_t> logged{0};
  if ((missed || extra) && logged.fetch_add(1, std::memory_order_relaxed) < 20) {
    REXLOG_ERROR("[copy-announce] verify: copy to {:08X}+{:X}: {} watched pages not told of, {} told of "
                 "outside it",
                 address, uint32_t(end - address), missed, extra);
  }
  g_stats.verify_watched.fetch_add(watched.size(), std::memory_order_relaxed);
  g_stats.verify_missed.fetch_add(missed, std::memory_order_relaxed);
  g_stats.verify_left.fetch_add(left, std::memory_order_relaxed);
  g_stats.verify_extra.fetch_add(extra, std::memory_order_relaxed);
}
#endif

// Tells the invalidation callbacks of the watched pages of [address, address + length) before a copy
// writes them (`routine`: 0 the copy, 1 the short copy, for the counters).
void Announce(uint32_t address, uint32_t length, int routine) {
  if (!length || address < 0xA0000000u) return;  // the physical views are 0xA0000000 and up
  const Mode mode = CurrentMode();
  if (mode == Mode::kOff) return;
  rex::memory::Memory* memory = REX_KERNEL_MEMORY();
  if (!memory) return;
  rex::memory::BaseHeap* base_heap = memory->LookupHeap(address);
  if (!base_heap || base_heap->heap_type() != rex::memory::HeapType::kGuestPhysical) return;
  auto* heap = static_cast<rex::memory::PhysicalHeap*>(base_heap);
  // The part in this view (a copy running past its end faults there as before).
  const uint64_t end =
      std::min<uint64_t>(uint64_t(address) + length, uint64_t(heap->heap_base()) + heap->heap_size());
  const uint32_t page = uint32_t(rex::memory::page_size());
#if FM4EVER_DEV_TOOLS
  const bool counting = g_counting.load(std::memory_order_relaxed);
  const uint64_t start_ns = counting ? NowNs() : 0;
#endif
  const bool watched = MayBeWatched(heap, address, end, page);
  if (watched) {
    // Data still to come from the GPU first, without the lock (it may wait).
    memory->ProvidePhysicalMemory(heap->GetPhysicalAddress(address), uint32_t(end - address));
#if FM4EVER_DEV_TOOLS
    if (mode == Mode::kVerify) {
      RegisterTellCallback(memory);
      auto lock = rex::thread::global_critical_region::AcquireDirect();
      AnnounceVerified(heap, address, end, page);
    } else
#endif
    {
      heap->TriggerCallbacks(rex::thread::global_critical_region::AcquireDirect(), address,
                             uint32_t(end - address), true, true);
    }
  }
#if FM4EVER_DEV_TOOLS
  if (counting) {
    const uint64_t ns = watched ? NowNs() - start_ns : 0;
    uint64_t pages = 0;
    if (watched) {
      for (uint64_t v = address; v < end; v = NextHostPage(v, page, heap->host_address_offset())) ++pages;
    }
    g_stats.copies[routine].fetch_add(1, std::memory_order_relaxed);
    if (watched) {
      g_stats.announced[routine].fetch_add(1, std::memory_order_relaxed);
      g_stats.pages[routine].fetch_add(pages, std::memory_order_relaxed);
      g_stats.ns[routine].fetch_add(ns, std::memory_order_relaxed);
    }
  }
#else
  (void)routine;
#endif
}

}  // namespace

#if FM4EVER_DEV_TOOLS
namespace fm4::copy_announce {

void Enable() { g_counting.store(true, std::memory_order_relaxed); }

Stats Take() {
  Stats out;
  for (int r = 0; r < 2; ++r) {
    out.copies[r] = g_stats.copies[r].exchange(0, std::memory_order_relaxed);
    out.announced[r] = g_stats.announced[r].exchange(0, std::memory_order_relaxed);
    out.pages[r] = g_stats.pages[r].exchange(0, std::memory_order_relaxed);
    out.ns[r] = g_stats.ns[r].exchange(0, std::memory_order_relaxed);
  }
  out.verify_watched = g_stats.verify_watched.exchange(0, std::memory_order_relaxed);
  out.verify_missed = g_stats.verify_missed.exchange(0, std::memory_order_relaxed);
  out.verify_left = g_stats.verify_left.exchange(0, std::memory_order_relaxed);
  out.verify_extra = g_stats.verify_extra.exchange(0, std::memory_order_relaxed);
  return out;
}

}  // namespace fm4::copy_announce
#endif

// memcpy(r3 destination, r4 source, r5 length) -> r3.
REX_HOOK_RAW(sub_8275D350) {
  Announce(ctx.r3.u32, ctx.r5.u32, 0);
  __imp__sub_8275D350(ctx, base);
}

// The short copy, the same arguments (also the copy's head, tail and short case: already announced
// there, so its pages are found unwatched).
REX_HOOK_RAW(sub_827659B0) {
  Announce(ctx.r3.u32, ctx.r5.u32, 1);
  __imp__sub_827659B0(ctx, base);
}
