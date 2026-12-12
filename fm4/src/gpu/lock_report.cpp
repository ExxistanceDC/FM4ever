#include "gpu/lock_report.h"

#include <windows.h>
// psapi.h needs windows.h first.
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/system/interfaces/gpu_observer.h>
#include <rex/system/interfaces/graphics.h>
#include <rex/system/mmio_handler.h>
#include <rex/thread/global_lock_stats.h>

#include "game/copy_announce.h"
#include "game/loop_rate.h"
#include "game/lzx_stats.h"
#include "gpu/thread_profiler.h"

REXCVAR_DEFINE_INT32(fm4_debug_wait_report, 0, "FM4",
                     "Development: every this many frames, log where the game's threads wait - "
                     "the SDK's global lock (who holds it while the game thread waits, the waits' "
                     "lengths; [waits]), the faults on watched pages by guest function ([faults]) and "
                     "the LZX decoder per thread ([lzx-stats]); 0 = off");
REXCVAR_DEFINE_STRING(fm4_debug_fault_query, "records", "FM4",
                      "Development: how a fault on a watched page checks its watch is still there, "
                      "under the SDK's global lock: records (the heap's records, the host asked only "
                      "where they say it is gone), host (VirtualQuery on every fault, as before), "
                      "verify (both, the host deciding; disagreements counted in [faults])");

namespace fm4::gpu::lock_report {
namespace {

using rex::thread::GlobalLockSite;
constexpr int kBuckets = rex::thread::kGlobalLockBuckets;

const char* SiteName(GlobalLockSite site) {
  switch (site) {
    case GlobalLockSite::kGuest:
      return "guest";
    case GlobalLockSite::kGuestCheck:
      return "guest-check";
    case GlobalLockSite::kWriteFault:
      return "write-fault";
    default:
      return "host";
  }
}

// A code address the counters keep is a return address (the call that took the region): the
// function is the call's.
std::string CallerName(const void* address) {
  return address ? CodeName(uint64_t(address) - 1) : std::string("?");
}

std::string Name(uint32_t thread) {
  if (!thread) return "not known";
  std::string name = ThreadName(thread);
  return name.empty() ? fmt::format("thread {}", thread) : name;
}

struct Sum {
  uint64_t count = 0, ns = 0, max_ns = 0, overtaken = 0;
  uint64_t buckets[kBuckets] = {};
  template <typename T>
  void Add(const T& s) {
    count += s.count;
    ns += s.total_ns;
    max_ns = std::max<uint64_t>(max_ns, s.max_ns);
    for (int b = 0; b < kBuckets; ++b) buckets[b] += s.buckets[b];
  }
  std::string Hist() const {
    std::string out;
    for (int b = 0; b < kBuckets; ++b) out += fmt::format("{}{}", b ? "/" : "", buckets[b]);
    return out;
  }
};

double Ms(uint64_t ns) { return double(ns) / 1e6; }

template <typename Map>
std::vector<typename Map::const_iterator> ByTime(const Map& map, size_t top) {
  std::vector<typename Map::const_iterator> v;
  for (auto it = map.begin(); it != map.end(); ++it) v.push_back(it);
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a->second.ns > b->second.ns; });
  if (v.size() > top) v.resize(top);
  return v;
}

void Report(uint32_t window, uint64_t frames) {
  const rex::thread::GlobalLockStats lock = rex::thread::TakeGlobalLockStats();
  const std::vector<rex::runtime::WriteFaultStats> faults = rex::runtime::TakeWriteFaultStats();
  const std::vector<fm4::lzx_stats::ThreadStats> lzx = fm4::lzx_stats::Take();
  const fm4::copy_announce::Stats copies = fm4::copy_announce::Take();
  const uint32_t game = fm4::game::GameLoopThreadId();

  Sum all_waits, game_waits;
  // The game thread's waits by the holder found (thread, site, place) and by where it waited.
  std::map<std::tuple<uint32_t, int, const void*>, Sum> game_by_holder;
  std::map<std::pair<int, const void*>, Sum> game_by_place;
  // The other threads' waits, and the holder each waited for most.
  std::map<uint32_t, Sum> other_by_thread;
  std::map<std::pair<uint32_t, uint32_t>, Sum> other_by_holder;
  for (const auto& w : lock.waits) {
    all_waits.Add(w);
    all_waits.overtaken += w.overtaken;
    if (w.waiter_thread == game) {
      game_waits.Add(w);
      game_waits.overtaken += w.overtaken;
      Sum& h = game_by_holder[{w.holder_thread, int(w.holder_site), w.holder_address}];
      h.Add(w);
      h.overtaken += w.overtaken;
      game_by_place[{int(w.waiter_site), w.waiter_address}].Add(w);
    } else {
      other_by_thread[w.waiter_thread].Add(w);
      other_by_holder[{w.waiter_thread, w.holder_thread}].Add(w);
    }
  }
  uint64_t fault_count = 0, fault_ns = 0, host_queries = 0, host_query_ns = 0, cleared = 0, records = 0,
           mismatches = 0;
  for (const auto& f : faults) {
    fault_count += f.count;
    fault_ns += f.total_ns;
    host_queries += f.host_queries;
    host_query_ns += f.host_query_ns;
    cleared += f.cleared;
    records += f.records_protected;
    mismatches += f.query_mismatches;
  }
  uint64_t lzx_calls = 0;
  for (const auto& l : lzx) lzx_calls += l.calls;

  REXLOG_INFO("[waits] window={} frames={} seconds={:.2f} holds={} waits={} wait_ms={:.1f} faults={} "
              "fault_ms={:.1f} lzx_calls={}",
              window, frames, double(lock.ns) / 1e9, lock.acquisitions, all_waits.count, Ms(all_waits.ns),
              fault_count, Ms(fault_ns), lzx_calls);
  REXLOG_INFO("[waits] game thread={} name='{}' waits={} wait_ms={:.2f} max_ms={:.2f} hist={} "
              "overtaken={:.1f}",
              game, Name(game), game_waits.count, Ms(game_waits.ns), Ms(game_waits.max_ns),
              game_waits.Hist(),
              game_waits.count ? double(game_waits.overtaken) / double(game_waits.count) : 0.0);
  for (const auto& it : ByTime(game_by_holder, 10)) {
    const auto& [holder, site, address] = it->first;
    const Sum& s = it->second;
    REXLOG_INFO("[waits]   holder thread={} name='{}' site={} waits={} wait_ms={:.2f} max_ms={:.2f} "
                "hist={} overtaken={:.1f} at='{}'",
                holder, Name(holder), SiteName(GlobalLockSite(site)), s.count, Ms(s.ns), Ms(s.max_ns),
                s.Hist(), s.count ? double(s.overtaken) / double(s.count) : 0.0, CallerName(address));
  }
  for (const auto& it : ByTime(game_by_place, 6)) {
    const auto& [site, address] = it->first;
    REXLOG_INFO("[waits]   waited_in site={} waits={} wait_ms={:.2f} at='{}'",
                SiteName(GlobalLockSite(site)), it->second.count, Ms(it->second.ns), CallerName(address));
  }
  for (const auto& it : ByTime(other_by_thread, 8)) {
    const uint32_t thread = it->first;
    const Sum& s = it->second;
    uint32_t top_holder = 0;
    uint64_t top_ns = 0;
    for (const auto& [key, h] : other_by_holder) {
      if (key.first == thread && h.ns >= top_ns) {
        top_ns = h.ns;
        top_holder = key.second;
      }
    }
    REXLOG_INFO("[waits] other thread={} name='{}' waits={} wait_ms={:.2f} max_ms={:.2f} hist={} "
                "top_holder={} top_holder_name='{}'",
                thread, Name(thread), s.count, Ms(s.ns), Ms(s.max_ns), s.Hist(), top_holder,
                Name(top_holder));
  }
  // The holds: by site over all threads, then the longest holders.
  Sum by_site[rex::thread::kGlobalLockSiteCount];
  std::map<std::tuple<uint32_t, int, const void*>, Sum> holds;
  for (const auto& h : lock.holds) {
    by_site[int(h.site) % rex::thread::kGlobalLockSiteCount].Add(h);
    holds[{h.thread, int(h.site), h.address}].Add(h);
  }
  std::string sites;
  for (int s = 0; s < rex::thread::kGlobalLockSiteCount; ++s) {
    sites += fmt::format("{}{}={}/{:.1f}ms/{}", s ? " " : "", SiteName(GlobalLockSite(s)), by_site[s].count,
                         Ms(by_site[s].ns), by_site[s].Hist());
  }
  REXLOG_INFO("[waits] holds_by_site {}", sites);
  for (const auto& it : ByTime(holds, 10)) {
    const auto& [thread, site, address] = it->first;
    const Sum& s = it->second;
    REXLOG_INFO("[waits] hold thread={} name='{}' site={} holds={} hold_ms={:.2f} max_ms={:.2f} hist={} "
                "at='{}'",
                thread, Name(thread), SiteName(GlobalLockSite(site)), s.count, Ms(s.ns), Ms(s.max_ns),
                s.Hist(), CallerName(address));
  }

  // records = faults the heap's records answered "still watched"; host_query_us = the host queries' time each;
  // mismatches = fm4_debug_fault_query = verify's disagreements (the records watched, the host accessible).
  REXLOG_INFO("[faults] window={} frames={} faults={} per_frame={:.1f} ms={:.1f} us_each={:.1f} "
              "host_queries={} cleared={} records={} host_query_us={:.2f} mismatches={}",
              window, frames, fault_count, frames ? double(fault_count) / double(frames) : 0.0, Ms(fault_ns),
              fault_count ? double(fault_ns) / 1e3 / double(fault_count) : 0.0, host_queries, cleared, records,
              host_queries ? double(host_query_ns) / 1e3 / double(host_queries) : 0.0, mismatches);
  std::vector<const rex::runtime::WriteFaultStats*> top;
  for (const auto& f : faults) top.push_back(&f);
  std::sort(top.begin(), top.end(), [](const auto* a, const auto* b) { return a->count > b->count; });
  if (top.size() > 12) top.resize(12);
  for (const auto* f : top) {
    // The guest frame is the faulting instruction itself or a return address on the stack.
    const uint64_t guest = f->guest_frame ? uint64_t(f->guest_frame) - (f->guest_frame == f->pc ? 0 : 1) : 0;
    const uint64_t caller = f->caller ? uint64_t(f->caller) - 1 : 0;
    REXLOG_INFO("[faults]   thread={} name='{}' kind={} faults={} ms={:.2f} max_us={:.0f} host_queries={} "
                "guest='{}' guest_at='{}' caller='{}' caller_at='{}' pc='{}' pc_at='{}'",
                f->thread, Name(f->thread), f->is_write ? "write" : "read", f->count, Ms(f->total_ns),
                double(f->max_ns) / 1e3, f->host_queries, guest ? CodeName(guest) : std::string("none"),
                guest ? CodeModuleOffset(guest) : std::string(""),
                caller ? CodeName(caller) : std::string("none"), caller ? CodeModuleOffset(caller) : std::string(""),
                CodeName(uint64_t(f->pc)), CodeModuleOffset(uint64_t(f->pc)));
  }

  // The copies announced before they ran (game\copy_announce.cpp): per routine the copies into a physical
  // view, those with a watched page (one lock hold each), their pages and time; verify mode's checks.
  REXLOG_INFO("[copy-announce] window={} copy={}/{}/{}/{:.1f}ms short_copy={}/{}/{}/{:.1f}ms (copies/announced/"
              "pages/time) verify_watched={} verify_missed={} verify_left={} verify_extra={}",
              window, copies.copies[0], copies.announced[0], copies.pages[0], Ms(copies.ns[0]), copies.copies[1],
              copies.announced[1], copies.pages[1], Ms(copies.ns[1]), copies.verify_watched, copies.verify_missed,
              copies.verify_left, copies.verify_extra);

  if (lzx_calls) {
    uint64_t in = 0, out = 0, decode = 0, scan = 0;
    for (const auto& l : lzx) {
      in += l.bytes_in;
      out += l.bytes_out;
      decode += l.decode_ns;
      scan += l.scan_ns;
    }
    REXLOG_INFO("[lzx-stats] window={} calls={} in_kb={:.0f} out_kb={:.0f} decode_ms={:.1f} scan_ms={:.1f}",
                window, lzx_calls, double(in) / 1024, double(out) / 1024, Ms(decode), Ms(scan));
    for (const auto& l : lzx) {
      REXLOG_INFO("[lzx-stats]   thread={} name='{}' calls={} in_kb={:.0f} out_kb={:.0f} decode_ms={:.1f} "
                  "scan_ms={:.1f}",
                  l.thread, Name(l.thread), l.calls, double(l.bytes_in) / 1024, double(l.bytes_out) / 1024,
                  Ms(l.decode_ns), Ms(l.scan_ns));
    }
  }
}

// The reporter: a thread of its own (the names can take seconds the first time), woken by the frame
// count.
std::mutex g_mutex;
std::condition_variable g_wake, g_done;
bool g_installed = false;
uint64_t g_requested = 0;  // frames at the last window's end asked for
bool g_finish = false, g_finished = false;
uint32_t g_period = 0;
std::atomic<uint64_t> g_frames{0};

class FrameCounter : public rex::system::IGpuObserver {
 public:
  void OnSwap(const rex::system::GpuSwapInfo&) override {
    const uint64_t frames = g_frames.fetch_add(1, std::memory_order_relaxed) + 1;
    if (frames % g_period) return;
    {
      std::lock_guard lock(g_mutex);
      g_requested = frames;
    }
    g_wake.notify_one();
  }
};

std::vector<std::pair<uintptr_t, uintptr_t>> GuestCodeRanges();

void Reporter() {
  uint64_t reported = 0;
  uint32_t window = 0;
  size_t modules = 0;
  for (;;) {
    bool finishing = false;
    {
      std::unique_lock lock(g_mutex);
      g_wake.wait(lock, [&] { return g_finish || g_requested > reported; });
      finishing = g_finish;
    }
    // The facades load after start-up: the faults' guest code ranges again when modules came.
    if (auto ranges = GuestCodeRanges(); ranges.size() != modules) {
      modules = ranges.size();
      REXLOG_INFO("[faults] game code modules: {}", modules);
      rex::runtime::SetWriteFaultGuestCode(std::move(ranges));
    }
    const uint64_t frames = g_frames.load(std::memory_order_relaxed);
    Report(++window, frames - reported);
    reported = frames;
    if (finishing) {
      {
        std::lock_guard lock(g_mutex);
        g_finished = true;
      }
      g_done.notify_all();
      return;
    }
  }
}

// The recompiled game code's modules (fm4_game.dll and the facades), for the faults' guest frames.
std::vector<std::pair<uintptr_t, uintptr_t>> GuestCodeRanges() {
  std::vector<std::pair<uintptr_t, uintptr_t>> ranges;
  HMODULE modules[1024];
  DWORD needed = 0;
  if (!K32EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) return ranges;
  for (DWORD i = 0; i < std::min<DWORD>(needed / sizeof(HMODULE), 1024); ++i) {
    wchar_t file[MAX_PATH];
    const DWORD n = K32GetModuleBaseNameW(GetCurrentProcess(), modules[i], file, MAX_PATH);
    const std::wstring name(file, n);
    if (name.size() < 8 || _wcsnicmp(name.c_str(), L"fm4_", 4) != 0 ||
        _wcsicmp(name.c_str() + name.size() - 4, L".dll") != 0) {
      continue;
    }
    MODULEINFO info;
    if (!K32GetModuleInformation(GetCurrentProcess(), modules[i], &info, sizeof(info))) continue;
    ranges.emplace_back(uintptr_t(info.lpBaseOfDll), uintptr_t(info.lpBaseOfDll) + info.SizeOfImage);
  }
  return ranges;
}

}  // namespace

void Install(rex::system::IGraphicsSystem* graphics) {
  {
    const std::string mode = REXCVAR_GET(fm4_debug_fault_query);
    if (mode == "host") {
      rex::runtime::SetWatchQueryMode(rex::runtime::WatchQueryMode::kHost);
    } else if (mode == "verify") {
      rex::runtime::SetWatchQueryMode(rex::runtime::WatchQueryMode::kVerify);
    } else if (mode != "records") {
      REXLOG_WARN("[faults] fm4_debug_fault_query = '{}' is not records / host / verify; left records", mode);
    }
    if (mode == "host" || mode == "verify") {
      REXLOG_INFO("[faults] the watched-page faults' check: {}", mode);
    }
  }
  const int32_t period = REXCVAR_GET(fm4_debug_wait_report);
  if (period <= 0 || !graphics) return;
  static FrameCounter counter;
  g_period = uint32_t(period);
  auto ranges = GuestCodeRanges();
  const size_t modules = ranges.size();
  rex::thread::EnableGlobalLockStats();
  rex::runtime::EnableWriteFaultStats(std::move(ranges));
  fm4::lzx_stats::Enable();
  fm4::copy_announce::Enable();
  graphics->AddObserver(&counter);
  {
    std::lock_guard lock(g_mutex);
    g_installed = true;
  }
  std::thread(Reporter).detach();
  REXLOG_INFO("[waits] counting the global lock's holders and waits, the watched-page faults ({} game code "
              "modules) and the LZX decoder; a report every {} frames ([waits], [faults], [lzx-stats])",
              modules, period);
}

void Finish() {
  std::unique_lock lock(g_mutex);
  if (!g_installed || g_finished) return;
  g_finish = true;
  g_wake.notify_one();
  g_done.wait_for(lock, std::chrono::seconds(20), [] { return g_finished; });
}

}  // namespace fm4::gpu::lock_report
