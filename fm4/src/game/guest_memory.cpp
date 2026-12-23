// The guest's memory: FM4's heap categories
// and the physical memory under them.
//
// FM4 manages its memory as on the Xbox 360. At start-up sub_826D1E78 sizes six heap categories from
// CForzaCommandLineParameters (static 0x82DC4570, defaults set by its constructor sub_823EA4A0, dev
// command-line names in sub_82403A80) and takes them from two XPhysicalAlloc blocks (sub_82AA93C8 ->
// sub_8275EC10 -> MmAllocatePhysicalMemoryEx):
//   - the file cache, filecachesize (+0x67C, 56 MB);
//   - the categories (laid out by sub_82AA9820): fixed (d3dfixedsize +0x688, 116 MB, plus +0xB64 2 MB),
//     pregame (streamsize +0x668 x streamfragmentationmultiple +0x66C: 124 MB x 1.08), nui
//     (nuiheapsize +0x68C, 41 MB), audio (about 2 MB), then sub_824382E0's shared render memory.
// The category table is 0x82D9B910, 6 entries of 0x22C bytes: +0 name, +4 base, +8 size, +0xC the
// category whose memory it shares (6 = none), a CPU heap at +0x10 and a GPU heap at +0x11C
// (Memory::CHeap / CXMemHeapCollection::CXMemHeap, 0x10C bytes: +0x24 base, +0x28 size, +0x2C peak
// used, +0x34 used, +0x38 requested, +0x3C failed allocations, +0x40 of them failed with enough free
// bytes (fragmentation), +0xE4 the config: name, fourcc, +0xEC the tag tried when an allocation fails
// (6 = none, 8 = the system heap), +0xF0 the tag used while the category is inactive), +0x228 active.
// A tag is 0x10 (CPU) or 0x20 (GPU) | the category index; 7 = the thread's default.
// "streaming" (0) shares pregame's (1) memory: the race's streaming heaps replace the front end's
// (sub_826DF288: CPU = the track's .pvs figure x 1.08, GPU = the rest; sub_826D2D58 back).
// Streamed track textures and render objects' command buffers both come from streamingGPU (tag 0x20,
// heap 0x82D9BA2C), which has no fallback.
//
// The bigger streaming pool (base port). In the recompilation only physical allocations take
// from the 512 MB (the SDK keeps the virtual heaps 0x00000000 / 0x40000000 apart, and the system's
// share is not reserved): in a race 390 MB are in use and 121.9 MB are free in one run [V, in game,
// fm4_debug_guest_memory]. streamsize grows by kStreamExtraMb, 72 MB (x 1.08 = 77.8 MB), so the
// pregame / streaming region is 211.7 MB instead of 133.9 and the race's streamingGPU heap is that less
// the track's streamingCPU (New York 201.2 MB instead of 123.5; the front end's pregame heap grows with
// it, as it shares the memory).
//   - 72 MB: FM3's New York with its full texture lists (up to 91.5 MB a section)
//     peaks at 167-173 MB, no failed allocation (with the old pool the lists had to be cut to 28 MB a
//     section: 116.8 MB peak); FM4's own tracks peak where they did and lose their occasional
//     fragmentation failures (stock Le Mans: two 0.5 MB track textures at the old size).
//   - 100 MB: for ported tracks with denser sections; it left 14 MB of
//     physical memory free, too little for a 16-car race (below). A test run sets that size with
//     fm4_debug_stream_pool_extra_mb=100 and fm4_debug_fixed_pool_extra_mb=0.
// Stock tracks peak where they did (the game sizes nothing from the pool, a bigger heap only removes
// failures).
//
// The bigger fixed GPU heap (base port). A race's cars load into nuiGPU, then fixedGPU; when both are
// full, XMemAlloc takes loose physical memory, a 4 KB page or more for every block (most are 1-2 KB). A
// 16-car race fills both and takes 26-45 MB loose [V, in game]: with 14 MB free it ran out and the game
// stopped as the race view started; with 44 MB free it still came down to 4 MB, one request refused.
// d3dfixedsize grows by kFixedExtraMb, 24 MB, where the same blocks cost their own size; about 20 MB of
// physical memory stay free for the rest. The other heaps keep
// their sizes.
//
// fm4_debug_guest_memory (test runs) logs the set-up, every final allocation failure (sub_822B1850 /
// sub_82AAB950 returning 0, with tag, size and caller; not XMemAlloc's first try, which falls back by
// itself) and, every fm4_debug_guest_memory_period seconds, the twelve heaps and the physical memory in
// use. fm4_debug_pvs_section_file moves the visibility section (a fly-through streams the whole lap
// with the car standing), fm4_debug_stream_pool_extra_mb and fm4_debug_fixed_pool_extra_mb set the two
// sizes for A/B runs.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

#include "game/guest_debug.h"
#include "app/dev_tools.h"
#include "game/ai_field_probe.h"
#include "game/pvs_counts.h"
#include "game/stream_log.h"
#include "game/stream_retry.h"
#include "game/title_skip.h"

FM4_DEV_CVAR_BOOL(fm4_debug_guest_memory, false, "FM4",
                  "Test runs: log FM4's heap set-up, allocation failures and, periodically, the heaps "
                  "and physical memory in use");
FM4_DEV_CVAR_STRING(fm4_debug_pvs_section_file, "", "FM4",
                    "Test aid: a file whose first line is a .pvs section number; the track's "
                    "visibility then uses that section (one per 50 m of the AI line) wherever the car "
                    "is, so a camera fly-through streams the whole lap. Empty or a negative number = the game's");
FM4_DEV_CVAR_INT32(fm4_debug_stream_pool_extra_mb, -1, "FM4",
                   "Test runs: megabytes added to the streaming pool (streamsize) instead of the "
                   "built-in amount; -1 = built in, 0 = the Xbox 360's 124 MB");
FM4_DEV_CVAR_INT32(fm4_debug_fixed_pool_extra_mb, -1, "FM4",
                   "Test runs: megabytes added to the fixed GPU heap (d3dfixedsize) instead of the "
                   "built-in amount; -1 = built in, 0 = the Xbox 360's 116 MB");
FM4_DEV_CVAR_INT32(fm4_debug_guest_memory_period, 15, "FM4",
                   "Test runs, with fm4_debug_guest_memory: seconds between heap reports");

REX_EXTERN(__imp__sub_826D1E78);
REX_EXTERN(__imp__sub_826DF288);
REX_EXTERN(__imp__sub_826D2D58);
REX_EXTERN(__imp__sub_822B1850);
REX_EXTERN(__imp__sub_8275EC10);
REX_EXTERN(__imp__sub_82AAB950);
REX_EXTERN(__imp__sub_822D85A0);
REX_EXTERN(__imp__sub_822A74E8);
REX_EXTERN(__imp__sub_823EA4A0);
REX_EXTERN(__imp__sub_82AAD728);

namespace {

constexpr uint32_t kParams = 0x82DC4570;      // CForzaCommandLineParameters
constexpr uint32_t kCategories = 0x82D9B910;  // 6 x 0x22C
constexpr uint32_t kCategorySize = 0x22C;
constexpr int32_t kStreamExtraMb = 72;  // see the top of the file
constexpr int32_t kFixedExtraMb = 24;

uint32_t Load32(const uint8_t* base, uint32_t a) { return rex::memory::load_and_swap<uint32_t>(base + a); }
float LoadF(const uint8_t* base, uint32_t a) { return rex::memory::load_and_swap<float>(base + a); }
double MB(uint64_t b) { return static_cast<double>(b) / (1024.0 * 1024.0); }

std::atomic<const uint8_t*> g_base{nullptr};
std::atomic<uint32_t> g_failures{0};
std::atomic<uint32_t> g_failures_by_tag[64];
std::once_flag g_reporter;

bool Debug() { return REXCVAR_GET(fm4_debug_guest_memory); }

// The call stack at a hook's entry (lr, r1 saved there; the rest of the context is not needed), without
// copying the whole context on every allocation.
std::string CallerStack(const PPCContext& now, uint64_t lr, uint64_t r1, const uint8_t* base, int frames) {
  PPCContext c = now;
  c.lr = lr;
  c.r1.u64 = r1;
  return fm4::GuestCallStack(c, base, frames);
}

std::string GuestName(const uint8_t* base, uint32_t p) {
  return (p >= 0x82000000 && p < 0x83000000) ? fm4::GuestString(base, p, 32) : std::string("?");
}

void ReportHeaps(const uint8_t* base, const char* why) {
  uint64_t used_total = 0, size_total = 0;
  for (uint32_t c = 0; c < 6; ++c) {
    const uint32_t e = kCategories + c * kCategorySize;
    const uint32_t shares = Load32(base, e + 0xC);
    REXLOG_INFO("[guestmem] {} category {} {}: base {:08X} size {:.1f} MB{} active {}", why, c,
                GuestName(base, Load32(base, e)), Load32(base, e + 4), MB(Load32(base, e + 8)),
                shares != 6 ? fmt::format(" (shares {})", shares) : std::string(), base[e + 0x228]);
    for (uint32_t h : {e + 0x10u, e + 0x11Cu}) {
      const uint32_t size = Load32(base, h + 0x28);
      if (!size && !Load32(base, h + 0x3C)) continue;
      const uint32_t used = Load32(base, h + 0x34);
      if (base[e + 0x228]) {
        used_total += used;
        size_total += size;
      }
      REXLOG_INFO("[guestmem]   {:<13} {:08X} size {:7.2f} used {:7.2f} peak {:7.2f} MB, failed {} "
                  "(fragmented {}), fallback {:#x}",
                  GuestName(base, Load32(base, h + 0xE4)), Load32(base, h + 0x24), MB(size), MB(used),
                  MB(Load32(base, h + 0x2C)), Load32(base, h + 0x3C), Load32(base, h + 0x40),
                  Load32(base, h + 0xEC));
    }
  }
  std::string tags;
  for (uint32_t t = 0; t < 64; ++t) {
    if (uint32_t n = g_failures_by_tag[t].load()) tags += fmt::format(" {:#x}:{}", t, n);
  }
  REXLOG_INFO("[guestmem] {} active heaps used {:.1f} of {:.1f} MB; final allocation failures {}{}", why,
              MB(used_total), MB(size_total), g_failures.load(), tags);
}

// The physical memory (512 MB) in use, from the three physical views' page tables (64 KB, 16 MB
// and 4 KB pages; the 4 KB view sits 0x1000 above its physical address).
void ReportPhysical(bool list) {
  auto* memory = REX_KERNEL_MEMORY();
  if (!memory) return;
  constexpr uint32_t kPages = 0x20000000 / 4096;
  std::vector<uint8_t> used(kPages, 0);
  struct View {
    uint32_t start, end, phys_offset;
  };
  const View views[] = {{0xA0000000, 0xC0000000, 0},
                        {0xC0000000, 0xE0000000, 0},
                        {0xE0000000, 0xFFD00000, 0x1000}};
  struct Block {
    uint32_t address, size;
  };
  std::vector<Block> blocks;
  for (const View& v : views) {
    auto* heap = memory->LookupHeap(v.start);
    if (!heap) continue;
    uint32_t a = v.start;
    while (a < v.end) {
      rex::memory::HeapAllocationInfo info{};
      if (!heap->QueryRegionInfo(a, &info) || !info.region_size) break;
      if (info.state & rex::memory::kMemoryAllocationReserve) {
        const uint32_t phys = (a - v.start) + v.phys_offset;
        for (uint32_t p = phys / 4096; p < (phys + info.region_size) / 4096 && p < kPages; ++p) used[p] = 1;
        if (info.base_address == info.allocation_base) blocks.push_back({a, info.allocation_size});
      }
      if (a + info.region_size <= a) break;
      a += info.region_size;
    }
  }
  uint64_t in_use = 0;
  uint32_t run = 0, best = 0, best_at = 0;
  for (uint32_t p = 0; p < kPages; ++p) {
    if (used[p]) {
      ++in_use;
      run = 0;
    } else if (++run > best) {
      best = run;
      best_at = p + 1 - run;
    }
  }
  REXLOG_INFO("[guestmem] physical: {:.1f} MB in use, {:.1f} MB free, largest free run {:.1f} MB at {:08X}",
              MB(in_use * 4096), MB((kPages - in_use) * 4096), MB(uint64_t(best) * 4096), best_at * 4096);
  if (!list) return;
  std::sort(blocks.begin(), blocks.end(), [](const Block& x, const Block& y) { return x.size > y.size; });
  uint64_t small = 0;
  size_t n_small = 0;
  for (const Block& b : blocks) {
    if (b.size >= (1u << 20)) {
      REXLOG_INFO("[guestmem]   physical block {:08X} {:.2f} MB", b.address, MB(b.size));
    } else {
      small += b.size;
      ++n_small;
    }
  }
  REXLOG_INFO("[guestmem]   + {} blocks under 1 MB: {:.2f} MB", n_small, MB(small));
  for (uint32_t v : {0x00000000u, 0x40000000u}) {
    if (auto* heap = memory->LookupHeap(v)) {
      REXLOG_INFO("[guestmem] virtual heap {:08X}: {:.1f} MB reserved (not physical memory here)", v,
                  MB(uint64_t(heap->reserved_page_count()) * heap->page_size()));
    }
  }
}

// Who allocates from nuiGPU (Kinect's heap, full in every race; its overflow goes to fixedGPU): the
// callers of the heap's allocations, by call stack, with fm4_debug_guest_memory.
constexpr uint32_t kNuiGpuHeap = kCategories + 3 * kCategorySize + 0x11C;  // 0x82D9C0B0
struct NuiUse {
  uint32_t count = 0, failed = 0;
  uint64_t bytes = 0;
};
std::mutex g_nui_mutex;
std::map<std::string, NuiUse> g_nui_callers;

void ReportNui() {
  std::vector<std::pair<std::string, NuiUse>> v;
  {
    std::lock_guard lock(g_nui_mutex);
    v.assign(g_nui_callers.begin(), g_nui_callers.end());
  }
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second.bytes > b.second.bytes; });
  for (size_t i = 0; i < v.size() && i < 16; ++i) {
    REXLOG_INFO("[guestmem] nuiGPU caller {}: {} allocations ({} failed), {:.2f} MB requested", v[i].first,
                v[i].second.count, v[i].second.failed, MB(v[i].second.bytes));
  }
}

void StartReporter() {
  std::call_once(g_reporter, [] {
    std::thread([] {
      int n = 0;
      for (;;) {
        const int period = std::max(2, static_cast<int>(REXCVAR_GET(fm4_debug_guest_memory_period)));
        std::this_thread::sleep_for(std::chrono::seconds(period));
        const uint8_t* base = g_base.load();
        if (!base || !Debug()) continue;
        ReportHeaps(base, "periodic");
        if (n % 4 == 0) ReportNui();
        ReportPhysical(n++ % 8 == 0);
      }
    }).detach();
  });
}

}  // namespace

// CForzaCommandLineParameters' constructor sets the defaults the heap set-up reads (sub_823EA4A0:
// streamsize +0x668 = 0x07C00000, 124 MB; d3dfixedsize +0x688, 116 MB). The pool grows by kStreamExtraMb
// and the fixed GPU heap by kFixedExtraMb (see the top of the file).
REX_HOOK_RAW(sub_823EA4A0) {
  const uint32_t params = ctx.r3.u32;
  __imp__sub_823EA4A0(ctx, base);
  fm4::title_skip::OnParams(base, params);  // Disablesplashintro
  fm4::ai_field_probe::OnParams(base, params);  // The field-size probe (development build)
  const auto grow = [&](uint32_t offset, int32_t test_mb, int32_t built_in_mb) {
    const uint32_t extra = static_cast<uint32_t>(test_mb < 0 ? built_in_mb : test_mb) << 20;
    if (extra) rex::memory::store_and_swap<uint32_t>(base + params + offset, Load32(base, params + offset) + extra);
  };
  grow(0x668, REXCVAR_GET(fm4_debug_stream_pool_extra_mb), kStreamExtraMb);
  grow(0x688, REXCVAR_GET(fm4_debug_fixed_pool_extra_mb), kFixedExtraMb);
}

// sub_826D1E78: the heap set-up at start-up (see the top of the file).
REX_HOOK_RAW(sub_826D1E78) {
  g_base.store(base);
  const uint32_t mgr = ctx.r3.u32;
  if (Debug()) {
    const uint32_t p = kParams;
    REXLOG_INFO("[guestmem] params: streamsize {:#x} x {} (streamfragmentationmultiple), "
                "overridestreamingcpuheapsize {:#x}, pregamecpusize {:#x}, filecachesize {:#x}, "
                "filechunksize {:#x}, sharedmemorylargepages {}, d3dfixedsize {:#x}, nuiheapsize {:#x}, "
                "compheapsize {:#x}, commandbuffersize {:#x}, +0xB64 {:#x}",
                Load32(base, p + 0x668), LoadF(base, p + 0x66C), Load32(base, p + 0x670),
                Load32(base, p + 0x678), Load32(base, p + 0x67C), Load32(base, p + 0x680), base[p + 0x684],
                Load32(base, p + 0x688), Load32(base, p + 0x68C), Load32(base, p + 0x690),
                Load32(base, p + 0x694), Load32(base, p + 0xB64));
  }
  __imp__sub_826D1E78(ctx, base);
  if (Debug()) {
    REXLOG_INFO("[guestmem] set-up: file cache {:08X}, categories {:08X}..{:08X} ({:.1f} MB)",
                Load32(base, mgr + 0x22C), Load32(base, mgr + 0x234), Load32(base, mgr + 0x238),
                MB(Load32(base, mgr + 0x238) - Load32(base, mgr + 0x234)));
    ReportHeaps(base, "set-up");
    ReportPhysical(true);
    StartReporter();
  }
}

// sub_826DF288: the race's streaming heaps (sized from the track's .pvs) replace the front end's.
REX_HOOK_RAW(sub_826DF288) {
  __imp__sub_826DF288(ctx, base);
  if (Debug()) ReportHeaps(base, "streaming");
}

// sub_826D2D58: back to the front end's heaps.
REX_HOOK_RAW(sub_826D2D58) {
  if (Debug()) ReportHeaps(base, "leaving race");
  __imp__sub_826D2D58(ctx, base);
}

// sub_822B1850(r3, tag r4, size r5, alignment r6, flags r7): allocates from the tag's heap, then its
// fallbacks (heap +0xEC; 8 = the system heap); 0 when every one is full.
REX_HOOK_RAW(sub_822B1850) {
  const uint32_t tag = ctx.r4.u32, size = ctx.r5.u32, align = ctx.r6.u32;
  const uint64_t in_lr = ctx.lr, in_r1 = ctx.r1.u64;
  __imp__sub_822B1850(ctx, base);
  fm4::stream_log::OnAlloc(tag, size, ctx.r3.u32);  // development build
  fm4::stream_retry::OnAlloc(tag, size, ctx.r3.u32);  // A track texture with no room is asked for again
  if (ctx.r3.u32 != 0) return;
  // XMemAlloc (sub_822B1620) asks the thread's default heap first and falls back by itself (the
  // system heap, then the XDK's own physical allocator): not a lost allocation.
  if (static_cast<uint32_t>(in_lr) == 0x822B17D4) return;
  const uint32_t n = g_failures.fetch_add(1);
  g_failures_by_tag[tag & 63].fetch_add(1);
  if (Debug() && n < 200) {
    REXLOG_WARN("[guestmem] allocation FAILED tag {:#x} size {:#x} ({:.2f} MB) align {:#x}; {}", tag, size,
                MB(size), align, CallerStack(ctx, in_lr, in_r1, base, 6));
  }
}

// sub_82AAB950(r3, tag r4, size r5, alignment r6, flags r7): the other allocation entry (61 callers:
// track textures, command buffers, the cube-map prefilter, ...): the tag's heap, then the system heap
// only when the heap's fallback is 8.
// sub_82AAD728(heap, size r4, alignment r5, r6, flags r7): Memory::CHeap's allocation (every heap; the
// small-block path aside).
REX_HOOK_RAW(sub_82AAD728) {
  const uint32_t heap = ctx.r3.u32, size = ctx.r4.u32;
  if (heap != kNuiGpuHeap || !Debug()) {
    __imp__sub_82AAD728(ctx, base);
    return;
  }
  const uint64_t in_lr = ctx.lr, in_r1 = ctx.r1.u64;
  __imp__sub_82AAD728(ctx, base);
  const std::string key = CallerStack(ctx, in_lr, in_r1, base, 5);
  std::lock_guard lock(g_nui_mutex);
  NuiUse& u = g_nui_callers[key];
  ++u.count;
  u.bytes += size;
  if (!ctx.r3.u32) ++u.failed;
}

REX_HOOK_RAW(sub_82AAB950) {
  const uint32_t tag = ctx.r4.u32, size = ctx.r5.u32, align = ctx.r6.u32;
  const uint64_t in_lr = ctx.lr, in_r1 = ctx.r1.u64;
  __imp__sub_82AAB950(ctx, base);
  if (ctx.r3.u32 != 0) return;
  const uint32_t n = g_failures.fetch_add(1);
  g_failures_by_tag[tag & 63].fetch_add(1);
  if (Debug() && n < 200) {
    REXLOG_WARN("[guestmem] allocation FAILED (by tag) tag {:#x} size {:#x} ({:.2f} MB) align {:#x}; {}", tag,
                size, MB(size), align, CallerStack(ctx, in_lr, in_r1, base, 6));
  }
}

// sub_822D85A0(track, f1): the track's per-frame visibility. For each of two views (track+0xA58 and
// +0xAE4, 0x8C bytes each) it takes the view's .pvs section (+0x1C; -1 = none; sections vector
// track+0x920, 0x54 bytes each) and applies its instance and texture lists. Logged with
// fm4_debug_guest_memory; fm4_debug_pvs_section_file (test runs) overrides the section.
std::atomic<int> g_section_override{-1};
std::once_flag g_section_poller;

void StartSectionPoller() {
  std::call_once(g_section_poller, [] {
    std::thread([] {
      for (;;) {
        const std::string path = REXCVAR_GET(fm4_debug_pvs_section_file);
        int s = -1;
        if (FILE* f = std::fopen(path.c_str(), "r")) {
          if (std::fscanf(f, "%d", &s) != 1) s = -1;
          std::fclose(f);
        }
        g_section_override.store(s);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
      }
    }).detach();
  });
}

REX_HOOK_RAW(sub_822D85A0) {
  const uint32_t track = ctx.r3.u32;
  if (!REXCVAR_GET(fm4_debug_pvs_section_file).empty()) StartSectionPoller();
  static std::atomic<int64_t> last_log{0};
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch())
                          .count();
  if (Debug() && now - last_log.load() > 2000) {
    last_log.store(now);
    std::string v;
    for (uint32_t o = 0; o < 0x2C; o += 4) {
      v += fmt::format(" {:x}", Load32(base, track + 0xA58 + o));
    }
    v += " |";
    for (uint32_t o = 0; o < 0x2C; o += 4) {
      v += fmt::format(" {:x}", Load32(base, track + 0xAE4 + o));
    }
    REXLOG_INFO("[guestmem] pvs views of {} sections:{}",
                (Load32(base, track + 0x924) - Load32(base, track + 0x920)) / 0x54, v);
  }
  const bool counts = fm4::pvs_counts::On();  // development build
  if (counts) fm4::pvs_counts::Before(ctx, base);
  __imp__sub_822D85A0(ctx, base);
  if (counts) fm4::pvs_counts::After(base, track);
  fm4::stream_log::OnVisibility(base, track);  // development build
  fm4::stream_retry::Update(ctx, base);
}

// sub_822A74E8(pvs, waypoint r4, reversed r5, waypoint count r6): a view's .pvs section from the
// followed car's AI waypoint: (reversed ? count - waypoint - 1 : waypoint) / pvs+2 (25 waypoints, about
// 50 m, a section). Called by the views' update (sub_822A83C0, sub_82924268). With
// fm4_debug_pvs_section_file set, the file's section is returned instead.
REX_HOOK_RAW(sub_822A74E8) {
  const uint32_t pvs = ctx.r3.u32;
  __imp__sub_822A74E8(ctx, base);
  const int s = g_section_override.load();
  if (s < 0 || static_cast<int32_t>(ctx.r3.u32) < 0) return;
  const uint32_t n = (Load32(base, pvs + 8) - Load32(base, pvs + 4)) / 0x54;  // sections: track+0x920
  if (n) ctx.r3.u64 = static_cast<uint32_t>(s) % n;
}

// sub_8275EC10 (XPhysicalAlloc(size r3, max address r4, alignment r5, protect r6)).
REX_HOOK_RAW(sub_8275EC10) {
  const uint32_t size = ctx.r3.u32, protect = ctx.r6.u32;
  const uint64_t in_lr = ctx.lr, in_r1 = ctx.r1.u64;
  __imp__sub_8275EC10(ctx, base);
  if (Debug() && size >= (256u << 10)) {
    REXLOG_INFO("[guestmem] XPhysicalAlloc {:.2f} MB protect {:#x} -> {:08X}; {}", MB(size), protect,
                ctx.r3.u32, CallerStack(ctx, in_lr, in_r1, base, 4));
  }
}
