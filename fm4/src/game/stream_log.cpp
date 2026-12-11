// Track texture streaming log (development build only).
//
// Why a texture slot that the current visibility section lists still draws its 32-pixel resident tile:
// never requested, failed (no room in streamingGPU, file not found), or loaded and dropped again. Off by
// default; fm4_debug_track_streaming = true (fm4.user.toml) turns it on. Lines start "[stream]", t = seconds
// since the track's stream objects were made.
//
// What the game does [V, disassembly]:
//   - The .pvs object is track+0x91C: sections at track+0x920 (0x54 bytes each; +0x10 C, the streamed slots,
//     u32 with the slot in the low 24 bits; +0x20 D, a flag byte per C entry), texture slots at track+0x930
//     (28 bytes: u32 id, ..., +24 u32 kind; kind bit 0 = resident tile only, bit 2 = a .bix pair).
//   - Two views (track+0xA58 and +0xAE4, 0x8C bytes, updated by sub_82924268 from sub_822A83C0): +4 the
//     waypoint, +20 the view's section (sub_822A74E8, waypoint / 25), +28 the section sub_822D85A0 applies,
//     +52/+56/+60 the sections it streams (s-1, s, s+1, or s and +12), +64 how many.
//   - One stream object per slot (table at track+2232, sub_8292F918). A streamed file is a resource
//     (TCommonTrackTextureResource, 152 bytes, from the pool at 0x82DFEE54: blocks of 600, grown on demand),
//     loaded by sub_82868370 (.bix: block at texture+0) or sub_828684F0 (.bin: block at texture+4), both
//     allocating the data from streamingGPU (sub_822B1850 tag 0x20; heap 0x82D9BA2C). Freed through
//     sub_82AABB18(r3, tag r4, block r5).
//
// Logged: the views' sections when they change; every failed load (why, size, the pool); a loaded block of
// a listed slot freed (or its pointer cleared) while its slot is still listed (a burst of these when a track
// unloads is the unload); once per slot and listing, a .bix slot (kind bit 2) listed for 5 s with no block
// (what happened to it so far, its place in each streaming section's list, its stream object's first bytes;
// other streamed slots are only counted); a summary every 15 s and at each section change.
// fm4_debug_track_streaming_watch = "145 1411" logs every event of those slots too (and their resources'
// bytes and the loader's call stack). Capped so a long session stays small. Test aid:
// fm4_debug_track_streaming_fail = <texture id> makes the first fm4_debug_track_streaming_fail_count loads of
// that texture fail as if streamingGPU had no room (stream_retry.cpp then asks again).
#include "game/stream_log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>

#include "app/dev_tools.h"
#include "game/guest_debug.h"
#include "game/stream_retry.h"

FM4_DEV_CVAR_BOOL(fm4_debug_track_streaming, false, "FM4",
                  "Test runs: log the track's texture streaming (the visibility sections in use, failed, "
                  "dropped and never-loaded texture slots, the streaming pool)");
FM4_DEV_CVAR_STRING(fm4_debug_track_streaming_watch, "", "FM4",
                    "Test runs, with fm4_debug_track_streaming: texture slots (numbers, space or comma separated) "
                    "whose every load, free and status is logged");
FM4_DEV_CVAR_INT32(fm4_debug_track_streaming_fail, -1, "FM4",
                   "Test runs: a track texture id whose first fm4_debug_track_streaming_fail_count loads "
                   "fail as if streamingGPU had no room; -1 = none");
FM4_DEV_CVAR_INT32(fm4_debug_track_streaming_fail_count, 1, "FM4",
                   "Test runs, with fm4_debug_track_streaming_fail: how many loads of that texture fail");

REX_EXTERN(__imp__sub_828684F0);
REX_EXTERN(__imp__sub_82AABB18);

#if FM4EVER_DEV_TOOLS

namespace {

constexpr uint32_t kSections = 0x920, kSlots = 0x930, kTable = 2232;
constexpr uint32_t kSectionSize = 0x54, kSlotSize = 28;
constexpr uint32_t kViews[2] = {0xA58, 0xAE4};  // sub_822A83C0 passes track+2648 / +2788 to sub_82924268
constexpr uint32_t kStreamHeap = 0x82D9BA2C;    // streamingGPU (guest_memory.cpp)
constexpr uint32_t kResourcePool = 0x82DFEE54;  // the 152-byte resources' pool (sub_8292F5B8)
constexpr double kStuckSeconds = 5.0, kSummarySeconds = 15.0;
constexpr uint32_t kMaxFailLines = 80, kMaxDropLines = 120, kMaxStuckLines = 400, kStuckPerCheck = 25;

uint32_t Load32(const uint8_t* base, uint32_t a) { return rex::memory::load_and_swap<uint32_t>(base + a); }
double MB(uint64_t b) { return static_cast<double>(b) / (1024.0 * 1024.0); }

bool On() { return REXCVAR_GET(fm4_debug_track_streaming); }

std::atomic<int64_t> g_t0{0};
int64_t NowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
double Now() {
  int64_t t0 = g_t0.load();
  if (!t0) {
    int64_t expected = 0;
    g_t0.compare_exchange_strong(expected, NowNs());
    t0 = g_t0.load();
  }
  return static_cast<double>(NowNs() - t0) * 1e-9;
}

std::string Pool(const uint8_t* base) {
  const uint32_t h = kStreamHeap;
  std::string s = fmt::format("streamingGPU used {:.1f} of {:.1f} MB (peak {:.1f}), failed {} (fragmented {})",
                              MB(Load32(base, h + 0x34)), MB(Load32(base, h + 0x28)), MB(Load32(base, h + 0x2C)),
                              Load32(base, h + 0x3C), Load32(base, h + 0x40));
  const uint32_t b = Load32(base, kResourcePool), e = Load32(base, kResourcePool + 4);
  if (e >= b && (e - b) % 20 == 0 && (e - b) / 20 < 64) {
    uint32_t used = 0;
    for (uint32_t p = b; p < e; p += 20) used += Load32(base, p + 12);
    s += fmt::format("; resources {} of {}", used, (e - b) / 20 * 600);
  }
  return s;
}

struct Tex {
  uint32_t requests = 0, loads = 0, fails = 0, frees = 0, held = 0;
  uint64_t held_bytes = 0;
  double first_request = -1, last_request = -1, last_load = -1, last_fail = -1, last_free = -1;
  std::string last_fail_why, last_free_why;
  bool in_flight = false;
};

struct Block {
  uint32_t id, size, texture;
  bool whole_file;
  std::string file;
};

struct State {
  std::mutex m;
  uint32_t track = 0, sections = 0, slots = 0;
  std::vector<uint32_t> slot_id, slot_kind;
  std::unordered_map<uint32_t, std::vector<uint32_t>> id_slots;
  std::unordered_map<uint32_t, Tex> tex;
  std::unordered_map<uint32_t, Block> blocks;  // by block address
  std::vector<double> listed_since;            // -1 = not listed now
  std::vector<uint8_t> reported;
  std::vector<uint32_t> watch;
  std::vector<int32_t> streams;  // sections streamed now (both views)
  std::string views;
  double next_check = 0, next_summary = 0;
  uint32_t fail_lines = 0, drop_lines = 0, stuck_lines = 0, stuck_total = 0;
  uint32_t requests = 0, loads = 0, fails = 0, drops = 0;  // since the last summary
  uint32_t stacks = 0;
  int32_t injected = 0;
};
State g;

struct CurrentLoad {
  bool active = false, whole_file = false;
  uint32_t id = 0, texture = 0, n_allocs = 0;
  uint32_t alloc_size[8] = {}, alloc_result[8] = {};  // the load's streamingGPU allocations
  std::string file;
};
thread_local CurrentLoad t_load;

bool Watched(uint32_t id) {
  auto it = g.id_slots.find(id);
  if (it == g.id_slots.end()) return false;
  for (uint32_t s : it->second) {
    if (std::find(g.watch.begin(), g.watch.end(), s) != g.watch.end()) return true;
  }
  return false;
}

std::string SlotsOf(uint32_t id) {
  auto it = g.id_slots.find(id);
  if (it == g.id_slots.end()) return "slot ?";
  std::string s = it->second.size() > 1 ? "slots" : "slot";
  for (size_t i = 0; i < it->second.size() && i < 4; ++i) s += fmt::format(" {}", it->second[i]);
  return s;
}

bool Listed(uint32_t id) {
  auto it = g.id_slots.find(id);
  if (it == g.id_slots.end()) return false;
  for (uint32_t s : it->second) {
    if (s < g.listed_since.size() && g.listed_since[s] >= 0) return true;
  }
  return false;
}

std::string StreamsText() {
  std::string s;
  for (int32_t x : g.streams) s += fmt::format("{}{}", s.empty() ? "" : " ", x);
  return s;
}

std::string TexText(const Tex& t) {
  auto at = [](double v) { return v < 0 ? std::string("-") : fmt::format("{:.1f}", v); };
  std::string s = fmt::format("requests {} (first t={}, last t={}), loads {} (last t={}), fails {}", t.requests,
                              at(t.first_request), at(t.last_request), t.loads, at(t.last_load), t.fails);
  if (t.fails) s += fmt::format(" (last t={}: {})", at(t.last_fail), t.last_fail_why);
  s += fmt::format(", frees {}", t.frees);
  if (t.frees) s += fmt::format(" (last t={}: {})", at(t.last_free), t.last_free_why);
  s += fmt::format(", held {} block(s) {:.2f} MB{}", t.held, MB(t.held_bytes), t.in_flight ? ", loading now" : "");
  return s;
}

// The slot's place in each streamed section's C list, with its D flag ("49#1234 d1"), or "-".
std::string PlaceText(const uint8_t* base, uint32_t track, uint32_t slot) {
  std::string s;
  const uint32_t secs = Load32(base, track + kSections);
  for (int32_t sec : g.streams) {
    if (sec < 0 || static_cast<uint32_t>(sec) >= g.sections) continue;
    const uint32_t p = secs + static_cast<uint32_t>(sec) * kSectionSize;
    const uint32_t c = Load32(base, p + 0x10), c_end = Load32(base, p + 0x14), d = Load32(base, p + 0x20);
    const uint32_t n = c_end >= c ? (c_end - c) / 4 : 0;
    for (uint32_t i = 0; i < n; ++i) {
      if ((Load32(base, c + 4 * i) & 0xFFFFFF) != slot) continue;
      s += fmt::format("{}{}#{}/{} d{}", s.empty() ? "" : ", ", sec, i, n, base[d + i]);
      break;
    }
  }
  return s.empty() ? "-" : s;
}

std::string ObjectBytes(const uint8_t* base, uint32_t track, uint32_t slot) {
  const uint32_t table = Load32(base, track + kTable);
  if (!table) return "?";
  const uint32_t o = Load32(base, table + 4 * slot);
  if (!o || !fm4::GuestReadable(base, o, 0x40)) return fmt::format("{:08X} ?", o);
  std::string s = fmt::format("{:08X}:", o);
  for (uint32_t i = 0; i < 0x40; i += 4) s += fmt::format(" {:08X}", Load32(base, o + i));
  return s;
}

void ReadWatch() {
  g.watch.clear();
  const std::string w = REXCVAR_GET(fm4_debug_track_streaming_watch);
  const char* p = w.c_str();
  while (*p) {
    char* end = nullptr;
    const unsigned long v = std::strtoul(p, &end, 10);
    if (end == p) {
      ++p;
      continue;
    }
    g.watch.push_back(static_cast<uint32_t>(v));
    p = end;
  }
}

// The two views' sections and the sections they stream.
std::vector<int32_t> ReadViews(const uint8_t* base, uint32_t track, std::string* text, std::string* key) {
  std::vector<int32_t> streams;
  for (int v = 0; v < 2; ++v) {
    const uint32_t view = track + kViews[v];
    const int32_t sec = static_cast<int32_t>(Load32(base, view + 20));
    const uint32_t count = Load32(base, view + 64);
    std::vector<int32_t> own;
    if (count >= 1 && count <= 3) {
      for (uint32_t i = 0; i < count; ++i) own.push_back(static_cast<int32_t>(Load32(base, view + 52 + 4 * i)));
    } else if (sec >= 0) {
      own = {sec - 1, sec, sec + 1};  // not seen filled; the game's rule
    }
    *text += fmt::format("{}view {} section {} (applied {}, waypoint {}) streams", v ? "; " : "", v, sec,
                         static_cast<int32_t>(Load32(base, view + 28)), static_cast<int32_t>(Load32(base, view + 4)));
    *key += fmt::format("|{} {}:", sec, static_cast<int32_t>(Load32(base, view + 28)));
    for (int32_t s : own) {
      *text += fmt::format(" {}", s);
      *key += fmt::format(" {}", s);
      if (s >= 0 && static_cast<uint32_t>(s) < g.sections &&
          std::find(streams.begin(), streams.end(), s) == streams.end()) {
        streams.push_back(s);
      }
    }
  }
  std::sort(streams.begin(), streams.end());
  return streams;
}

void Check(const uint8_t* base, uint32_t track, double now) {
  std::string views, key;
  std::vector<int32_t> streams = ReadViews(base, track, &views, &key);
  const bool changed = key != g.views;  // sections only, not the waypoint
  if (changed) {
    g.views = key;
    REXLOG_INFO("[stream] t={:.1f} {}", now, views);
  }
  g.streams = streams;

  // Listed slots now.
  std::vector<uint8_t> listed(g.slots, 0);
  const uint32_t secs = Load32(base, track + kSections);
  for (int32_t sec : streams) {
    const uint32_t p = secs + static_cast<uint32_t>(sec) * kSectionSize;
    const uint32_t c = Load32(base, p + 0x10), c_end = Load32(base, p + 0x14);
    if (c_end < c || (c_end - c) / 4 > 200000) continue;
    for (uint32_t a = c; a < c_end; a += 4) {
      const uint32_t slot = Load32(base, a) & 0xFFFFFF;
      if (slot < g.slots) listed[slot] = 1;
    }
  }
  for (uint32_t s = 0; s < g.slots; ++s) {
    if (listed[s] && g.listed_since[s] < 0) {
      g.listed_since[s] = now;
    } else if (!listed[s] && g.listed_since[s] >= 0) {
      g.listed_since[s] = -1;
      g.reported[s] = 0;
    }
  }

  // Blocks whose resource no longer points at them (freed or reused without sub_82AABB18 seeing it).
  for (auto it = g.blocks.begin(); it != g.blocks.end();) {
    const Block& b = it->second;
    if (Load32(base, b.texture + (b.whole_file ? 4 : 0)) == it->first) {
      ++it;
      continue;
    }
    Tex& t = g.tex[b.id];
    if (t.held) --t.held;
    t.held_bytes -= std::min<uint64_t>(t.held_bytes, b.size);
    ++t.frees;
    t.last_free = now;
    t.last_free_why = "the resource no longer points at it";
    if (Listed(b.id)) {
      ++g.drops;
      if (g.drop_lines++ < kMaxDropLines || Watched(b.id)) {
        REXLOG_INFO("[stream] t={:.1f} DROPPED while listed: {} id {:#x} {} ({:.2f} MB): resource no longer points "
                    "at it; streams {}; {}",
                    now, SlotsOf(b.id), b.id, b.file, MB(b.size), StreamsText(), Pool(base));
      }
    }
    it = g.blocks.erase(it);
  }

  // Listed streamed slots with no block.
  uint32_t n_listed = 0, n_held = 0, n_missing = 0, n_stuck = 0, n_stuck_other = 0, this_check = 0;
  uint64_t held_bytes = 0;
  for (uint32_t s = 0; s < g.slots; ++s) {
    if (!listed[s] || (g.slot_kind[s] & 1)) continue;
    ++n_listed;
    const uint32_t id = g.slot_id[s];
    auto it = g.tex.find(id);
    if (it != g.tex.end() && it->second.held) {
      ++n_held;
      held_bytes += it->second.held_bytes;
      continue;
    }
    ++n_missing;
    if (now - g.listed_since[s] < kStuckSeconds) continue;
    ++n_stuck;
    // Slots without kind bit 2 (no .bix pair): on stock Amalfi Coast they are listed and never requested
    // [V, benchmark replay]; counted, not itemised, so they do not crowd out the .bix slots.
    if (!(g.slot_kind[s] & 4)) {
      ++n_stuck_other;
      continue;
    }
    if (g.reported[s]) continue;
    g.reported[s] = 1;
    ++g.stuck_total;
    const bool watched = std::find(g.watch.begin(), g.watch.end(), s) != g.watch.end();
    if (!watched && (g.stuck_lines >= kMaxStuckLines || this_check >= kStuckPerCheck)) continue;
    ++g.stuck_lines;
    ++this_check;
    const Tex t = it != g.tex.end() ? it->second : Tex{};
    const char* what = !t.requests                ? "NEVER REQUESTED"
                       : t.in_flight              ? "STILL LOADING"
                       : t.fails && !t.loads      ? "FAILED"
                       : t.loads && t.frees       ? "LOADED THEN DROPPED"
                                                  : "NOT LOADED";
    REXLOG_INFO("[stream] t={:.1f} NOT LOADED slot {} id {:#x} kind {}: {} - listed since t={:.1f} by {}; {}; "
                "object {}",
                now, s, id, g.slot_kind[s], what, g.listed_since[s], PlaceText(base, track, s), TexText(t),
                ObjectBytes(base, track, s));
  }

  if (changed || now >= g.next_summary) {
    g.next_summary = now + kSummarySeconds;
    REXLOG_INFO("[stream] t={:.1f} summary: streams {}; {} streamed slots listed, {} loaded ({:.1f} MB), {} not "
                "({} for {:.0f} s+, of them {} without a .bix pair; {} .bix slots reported so far); since last: {} "
                "requests, {} loads, {} fails, {} dropped while listed; {}",
                now, StreamsText(), n_listed, n_held, MB(held_bytes), n_missing, n_stuck, kStuckSeconds,
                n_stuck_other, g.stuck_total, g.requests, g.loads, g.fails, g.drops, Pool(base));
    g.requests = g.loads = g.fails = g.drops = 0;
    for (uint32_t s : g.watch) {
      if (s >= g.slots) continue;
      auto it = g.tex.find(g.slot_id[s]);
      REXLOG_INFO("[stream] t={:.1f} watch slot {} id {:#x} kind {}: {}{}; in {}; {}; object {}", now, s,
                  g.slot_id[s], g.slot_kind[s], listed[s] ? "listed" : "NOT listed",
                  listed[s] ? fmt::format(" since t={:.1f}", g.listed_since[s]) : std::string(),
                  PlaceText(base, track, s), TexText(it != g.tex.end() ? it->second : Tex{}),
                  ObjectBytes(base, track, s));
    }
  }
}

uint32_t ParseId(const std::string& path, std::string* file) {
  const size_t slash = path.find_last_of("\\/");
  *file = slash == std::string::npos ? path : path.substr(slash + 1);
  const size_t p = file->find("_0x");
  if (p == std::string::npos) return 0xFFFFFFFF;
  return static_cast<uint32_t>(std::strtoul(file->c_str() + p + 3, nullptr, 16));
}

}  // namespace

namespace fm4::stream_log {

void OnTrackLoad(const uint8_t* base, uint32_t track) {
  if (!On()) return;
  std::lock_guard lock(g.m);
  g_t0.store(NowNs());
  const uint32_t secs = Load32(base, track + kSections), secs_end = Load32(base, track + kSections + 4);
  const uint32_t slots = Load32(base, track + kSlots), slots_end = Load32(base, track + kSlots + 4);
  g.track = track;
  g.sections = secs_end > secs ? (secs_end - secs) / kSectionSize : 0;
  g.slots = slots_end > slots ? (slots_end - slots) / kSlotSize : 0;
  g.slot_id.assign(g.slots, 0);
  g.slot_kind.assign(g.slots, 0);
  g.id_slots.clear();
  for (uint32_t i = 0; i < g.slots; ++i) {
    g.slot_id[i] = Load32(base, slots + i * kSlotSize);
    g.slot_kind[i] = Load32(base, slots + i * kSlotSize + 24);
    g.id_slots[g.slot_id[i]].push_back(i);
  }
  g.tex.clear();
  g.blocks.clear();
  g.listed_since.assign(g.slots, -1.0);
  g.reported.assign(g.slots, 0);
  g.streams.clear();
  g.views.clear();
  g.next_check = g.next_summary = 0;
  g.fail_lines = g.drop_lines = g.stuck_lines = g.stuck_total = 0;
  g.requests = g.loads = g.fails = g.drops = 0;
  g.stacks = 0;
  g.injected = 0;
  ReadWatch();
  uint32_t streamed = 0;
  for (uint32_t k : g.slot_kind) streamed += (k & 1) ? 0 : 1;
  REXLOG_INFO("[stream] t=0.0 track {:08X}: {} sections, {} texture slots ({} streamed); watching {} slot(s); {}",
              track, g.sections, g.slots, streamed, g.watch.size(), Pool(base));
}

void OnVisibility(const uint8_t* base, uint32_t track) {
  if (!On()) return;
  const double now = Now();
  std::lock_guard lock(g.m);
  if (track != g.track || !g.slots || now < g.next_check) return;
  g.next_check = now + 1.0;
  Check(base, track, now);
}

void OnLoadBegin(const uint8_t* base, uint32_t texture, uint32_t path, bool whole_file, const PPCContext& ctx) {
  if (!On() || !path) return;
  t_load = CurrentLoad{};
  t_load.active = true;
  t_load.whole_file = whole_file;
  t_load.texture = texture;
  t_load.id = ParseId(fm4::GuestString(base, path), &t_load.file);
  const double now = Now();
  std::lock_guard lock(g.m);
  Tex& t = g.tex[t_load.id];
  ++t.requests;
  ++g.requests;
  if (t.first_request < 0) t.first_request = now;
  t.last_request = now;
  t.in_flight = true;
  if (Watched(t_load.id)) {
    REXLOG_INFO("[stream] t={:.1f} watch: load {} ({} id {:#x}), listed {}", now, t_load.file, SlotsOf(t_load.id),
                t_load.id, Listed(t_load.id) ? "yes" : "no");
  }
  if (Watched(t_load.id) || g.stacks < 2) {
    ++g.stacks;
    std::string res;
    const uint32_t r = texture - 136;  // the resource (TCommonTrackTextureResource, 152 bytes)
    for (uint32_t i = 0; i < 152 && fm4::GuestReadable(base, r + i, 4); i += 4) {
      res += fmt::format(" {:08X}", Load32(base, r + i));
    }
    REXLOG_INFO("[stream] t={:.1f} load {} from {}; resource {:08X}:{}", now, t_load.file,
                fm4::GuestCallStack(ctx, base, 12), r, res);
  }
}

bool InjectFailure(const uint8_t* base, uint32_t path) {
  if (!t_load.active) return false;
  const int32_t want = REXCVAR_GET(fm4_debug_track_streaming_fail);
  if (want < 0 || t_load.id != static_cast<uint32_t>(want)) return false;
  {
    std::lock_guard lock(g.m);
    if (g.injected >= REXCVAR_GET(fm4_debug_track_streaming_fail_count)) return false;
    ++g.injected;
    REXLOG_INFO("[stream] t={:.1f} test: {} fails as if streamingGPU had no room ({} of {})", Now(), t_load.file,
                g.injected, REXCVAR_GET(fm4_debug_track_streaming_fail_count));
  }
  t_load.n_allocs = 1;
  t_load.alloc_size[0] = 0;
  t_load.alloc_result[0] = 0;
  fm4::stream_retry::NoteNoRoom(0);
  (void)base;
  (void)path;
  return true;
}

void OnLoadEnd(const uint8_t* base, uint32_t result) {
  if (!t_load.active) return;
  CurrentLoad cur = t_load;
  t_load.active = false;
  const uint32_t block = Load32(base, cur.texture + (cur.whole_file ? 4 : 0));
  const bool ok = (result & 0xFF) != 0 && block != 0;
  const double now = Now();
  std::lock_guard lock(g.m);
  Tex& t = g.tex[cur.id];
  t.in_flight = false;
  if (Watched(cur.id)) {
    std::string res;
    const uint32_t r = cur.texture - 136;
    for (uint32_t i = 0; i < 152; i += 4) res += fmt::format(" {:08X}", Load32(base, r + i));
    REXLOG_INFO("[stream] t={:.1f} watch: {} returned {}; resource {:08X}:{}", now, cur.file, result & 0xFF, r, res);
  }
  const uint32_t n = std::min<uint32_t>(cur.n_allocs, 8);
  if (ok) {
    ++t.loads;
    ++g.loads;
    t.last_load = now;
    uint32_t size = 0;
    for (uint32_t i = 0; i < n; ++i) {
      if (cur.alloc_result[i] == block) size = cur.alloc_size[i];
    }
    auto old = g.blocks.find(block);
    if (old == g.blocks.end()) {
      ++t.held;
      t.held_bytes += size;
    }
    g.blocks[block] = Block{cur.id, size, cur.texture, cur.whole_file, cur.file};
    if (Watched(cur.id)) {
      REXLOG_INFO("[stream] t={:.1f} watch: loaded {} at {:08X}, {:.2f} MB; {}", now, cur.file, block, MB(size),
                  Pool(base));
    }
    return;
  }
  ++t.fails;
  ++g.fails;
  t.last_fail = now;
  int failed_alloc = -1;
  for (uint32_t i = 0; i < n; ++i) {
    if (!cur.alloc_result[i]) failed_alloc = static_cast<int>(i);
  }
  t.last_fail_why = failed_alloc >= 0
                        ? fmt::format("no room for {:.2f} MB in streamingGPU", MB(cur.alloc_size[failed_alloc]))
                    : !n ? std::string("file not opened or not a texture (no allocation made)")
                         : std::string("loader returned 0 after its allocation");
  if (g.fail_lines++ < kMaxFailLines || Watched(cur.id)) {
    REXLOG_WARN("[stream] t={:.1f} LOAD FAILED {} ({} id {:#x}, listed {}): {}; {}", now, cur.file,
                SlotsOf(cur.id), cur.id, Listed(cur.id) ? "yes" : "no", t.last_fail_why, Pool(base));
  }
}

void OnAlloc(uint32_t tag, uint32_t size, uint32_t result) {
  if (!t_load.active || (tag & 0x3F) != 0x20) return;
  const uint32_t i = t_load.n_allocs++;
  if (i >= 8) return;
  t_load.alloc_size[i] = size;
  t_load.alloc_result[i] = result;
}

}  // namespace fm4::stream_log

#endif  // FM4EVER_DEV_TOOLS

// sub_828684F0(texture, path, &archive): reads a whole track texture file (.bin); size at texture+0, block at
// texture+4.
REX_HOOK_RAW(sub_828684F0) {
#if FM4EVER_DEV_TOOLS
  const uint32_t texture = ctx.r3.u32, path = ctx.r4.u32;
  fm4::stream_log::OnLoadBegin(base, texture, path, true, ctx);
  if (fm4::stream_log::InjectFailure(base, path)) {
    rex::memory::store_and_swap<uint32_t>(base + texture + 4, 0);
    ctx.r3.u64 = 0;
  } else {
    __imp__sub_828684F0(ctx, base);
  }
  fm4::stream_log::OnLoadEnd(base, ctx.r3.u32);
#else
  __imp__sub_828684F0(ctx, base);
#endif
}

// sub_82AABB18(r3, tag r4, block r5): frees a block of the tag's heap.
REX_HOOK_RAW(sub_82AABB18) {
#if FM4EVER_DEV_TOOLS
  if (On()) {
    const uint32_t block = ctx.r5.u32;
    std::lock_guard lock(g.m);
    auto it = g.blocks.find(block);
    if (it != g.blocks.end()) {
      const Block b = it->second;
      g.blocks.erase(it);
      Tex& t = g.tex[b.id];
      const double now = Now();
      if (t.held) --t.held;
      t.held_bytes -= std::min<uint64_t>(t.held_bytes, b.size);
      ++t.frees;
      t.last_free = now;
      t.last_free_why = "freed";
      const bool listed = Listed(b.id);
      if (listed) ++g.drops;
      if ((listed && g.drop_lines++ < kMaxDropLines) || Watched(b.id)) {
        REXLOG_INFO("[stream] t={:.1f} {} {} id {:#x} {} ({:.2f} MB) freed; streams {}; {}", now,
                    listed ? "DROPPED while listed:" : "watch:", SlotsOf(b.id), b.id, b.file, MB(b.size),
                    StreamsText(), Pool(base));
      }
    }
  }
#endif
  __imp__sub_82AABB18(ctx, base);
}
