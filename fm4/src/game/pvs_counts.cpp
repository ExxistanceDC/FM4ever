// Per-section object counters (development build only).
//
// How many of a visibility section's listed objects become drawable and are drawn, and what stops the
// rest. Off by default; fm4_debug_pvs_counts = true logs a summary a second ("[pvs counts]" lines):
// per view the section, its counts and the per-frame "ready to draw" refresh; the draw lists and the
// pass gate per view id; the streaming pool. With the setting off every hook here only calls through.
//
// What the game does [V, disassembly of default.xex 0.0.4.8]:
//   - sub_822D85A0(track r3, budget f1), from sub_8237CDF0 (0x8237CF74), once a frame on the game thread;
//     f1 = [[track + 4] + 0x1F68], times [+ 0x1F6C] unless [0x82D8C184] is 1. Two views (track + 0xA58 and
//     + 0xAE4, 0x8C bytes): + 4 the followed car's waypoint, + 0x14 its section, + 0x1C the section whose
//     entries are being built (-1 once built and swapped in), + 0x20 how many of them are built,
//     + 0x58 / 0x5C the applied instance ids (u16),
//     + 0x68 + 16 x [+ 0x88] the 256-byte entries drawn now (begin, end). An entry draws when its flags
//     (+ 0xA) hold 0x8000 (set up), 0x2000 (model loaded) and 0x1000 (model bound).
//   - Its time is read by the stopwatch sub_822D8DF8 (seconds since its start, f1), compared with the
//     budget (f31). The return addresses tell the phases apart:
//       0x822D880C  building the next section's entries (view r21, entry r27 of r25); over budget = stop;
//       0x822D89A4  after the patched objects: over 1 ms (0.001 at 0x82D93A88) skips the refresh, over
//                   the budget skips the bind queue and the refresh;
//       0x822D8A84  the bind queue (one bound model a call); over budget = stop;
//       0x822D8B9C  after the bind queue: over budget skips the refresh;
//       0x822D8C9C  the refresh (0x822D8BB8-0x822D8CC0): from entry 0 every frame (view + 0x58 in r30,
//                   entry r29 of r26), sub_82925688 on each entry not yet drawable; over budget = the next
//                   view (or the end).
//   - sub_8292EB40(job r3): a cull job (from sub_8292F060): + 0x1C its view ids (u32), + 0x74 how many,
//     + 0x1B98 the entries vector it culls (a view's + 0x68 / + 0x78).
//   - sub_823147E8(track r3, ?, r5, kind r6, flags r7, ?, view object r9): a per-pass draw (CTrackPresentation
//     slot 41) of list track + 0xCE8 + 16 x (r5 x 5 + r6) (12-byte entries: instance, key, word); the view
//     object's + 0x1BC is its mode. In the loop of kinds 0-2 (0x823152B8, entry index r26) entries whose model
//     is not loaded or not bound (sub_82314798, model vtable + 0x14) are skipped; the rest go to the pass gate.
//   - sub_82314680(?, pass r4, ?, slot r6, ?, instance r8, ?, r10): render model [[r8 + 0x10] + 0x68]; not
//     drawn when its byte + 0x114 is 0; r10's low byte 0 = sub_8235C160's path; else the command buffer
//     holder [model + 0x44] + 128 x (pass x 3 + slot) (count model + 0x40): empty = not drawn.
//   - streamingGPU (heap 0x82D9BA2C, guest_memory.cpp): + 0x28 size, + 0x2C peak, + 0x34 used, + 0x3C failed
//     allocations, + 0x40 of them with enough bytes free.
#include "game/pvs_counts.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>

#include "app/dev_tools.h"

FM4_DEV_CVAR_BOOL(fm4_debug_pvs_counts, false, "FM4",
                  "Test runs: log once a second how many of the visibility section's objects are drawable "
                  "and drawn, where the per-frame readiness refresh stops and why, the draw lists and pass "
                  "gate per view id, and the streaming pool");

REX_EXTERN(__imp__sub_822D8DF8);
REX_EXTERN(__imp__sub_823147E8);
REX_EXTERN(__imp__sub_82314680);
REX_EXTERN(__imp__sub_8292EB40);

#if FM4EVER_DEV_TOOLS

namespace {

constexpr uint32_t kViews[2] = {0xA58, 0xAE4};
constexpr uint32_t kViewSize = 0x8C;
constexpr uint32_t kSections = 0x920, kSectionSize = 0x54;
constexpr uint32_t kDrawLists = 0xCE8;
constexpr uint32_t kStreamHeap = 0x82D9BA2C;  // streamingGPU
constexpr uint32_t kBudgetMode = 0x82D8C180;  // + 4: 1 = the budget is not scaled
constexpr uint32_t kSettings = 0x70;          // TrackSettings, inline (getter sub_82316010)
constexpr uint32_t kLrBuild = 0x822D880C, kLrGate = 0x822D89A4, kLrBind = 0x822D8A84, kLrBindEnd = 0x822D8B9C,
                   kLrRefresh = 0x822D8C9C;

uint32_t Load32(const uint8_t* base, uint32_t a) { return rex::memory::load_and_swap<uint32_t>(base + a); }
uint16_t Load16(const uint8_t* base, uint32_t a) { return rex::memory::load_and_swap<uint16_t>(base + a); }
float LoadF(const uint8_t* base, uint32_t a) { return rex::memory::load_and_swap<float>(base + a); }
double MB(uint64_t b) { return static_cast<double>(b) / (1024.0 * 1024.0); }

struct ViewFrame {
  int32_t section = -1, pending = -1, waypoint = -1;
  uint32_t instances = 0, models = 0;
  uint32_t built = 0, build_left = 0;  // entries built this frame; left after
  bool build_stop = false;
  uint32_t visited = 0, count = 0, last = 0;  // the refresh
  bool refresh_stop = false;
  uint32_t entries = 0, drawable = 0, first_stuck = UINT32_MAX, no_setup = 0, no_load = 0, no_bind = 0;
};

struct Frame {
  double budget = 0, gate = -1, after_bind = -1, host_ms = 0;
  uint32_t binds = 0;
  bool bind_stop = false;
  ViewFrame v[2];
};

uint32_t g_track = 0;
int64_t g_t0 = 0, g_next = 0;
int64_t g_start_ns = 0;
Frame g_frame;
thread_local Frame* t_frame = nullptr;
std::vector<Frame> g_frames;
uint32_t g_pool_failed = 0;
std::string g_budget_key, g_settings_key;

// One per-pass draw call: its list's entries' outcomes at the gate (0 = never reached it: model not loaded or not
// bound; 1 = drawn; 2 = no command buffer or not ready), by list position (the loop of kinds 0-2, 0x823152B8).
struct DrawAcc {
  uint32_t gate = 0, drew = 0, nocb = 0, notready = 0, other = 0, passes = 0;
  std::vector<uint8_t> state;
};
struct DrawRec {
  uint32_t listed = 0;
  DrawAcc acc;
};
// Calls told apart by the view object (r9) and the flags (r7) they draw for.
struct DrawSig {
  std::vector<DrawRec> recs;
  uint32_t passes = 0, mode = 0;
};
using DrawKey = std::map<std::pair<uint32_t, uint32_t>, DrawSig>;
constexpr uint32_t kLrGateLoop = 0x823153A4;  // the pass gate's call in that loop (entry index in r26)
thread_local DrawAcc* t_draw = nullptr;
std::mutex g_draw_m;
std::map<uint32_t, DrawKey> g_draw;  // list: r5 x 5 + r6
std::set<std::string> g_jobs;
std::atomic<uint32_t> g_track_atomic{0};

int64_t NowNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// min / median / max
std::string Mmm(std::vector<uint32_t> v) {
  if (v.empty()) return "-";
  std::sort(v.begin(), v.end());
  return fmt::format("{}/{}/{}", v.front(), v[v.size() / 2], v.back());
}
std::string Mmm(std::vector<double> v) {
  if (v.empty()) return "-";
  std::sort(v.begin(), v.end());
  return fmt::format("{:.3f}/{:.3f}/{:.3f}", v.front(), v[v.size() / 2], v.back());
}

int ViewOf(uint32_t track, uint32_t view) {
  for (int i = 0; i < 2; ++i) {
    if (view == track + kViews[i]) return i;
  }
  return -1;
}

std::string Pool(const uint8_t* base) {
  const uint32_t h = kStreamHeap, failed = Load32(base, h + 0x3C);
  const std::string s =
      fmt::format("streamingGPU used {:.1f} of {:.1f} MB (peak {:.1f}), failed allocations {} (+{} this period, "
                  "{} with enough bytes free)",
                  MB(Load32(base, h + 0x34)), MB(Load32(base, h + 0x28)), MB(Load32(base, h + 0x2C)), failed,
                  failed - std::min(failed, g_pool_failed), Load32(base, h + 0x40));
  g_pool_failed = failed;
  return s;
}

// The budget's inputs and the track's TrackSettings values, logged when they change.
void LogSources(const uint8_t* base, uint32_t track, double budget) {
  const uint32_t scene = Load32(base, track + 4);
  const std::string b = fmt::format("budget {:.3f} ms = [[track+4]+0x1F68] {} x [+0x1F6C] {} (mode [0x82D8C184] {}; "
                                    "[track+4] {:08X}, vtable {:08X})",
                                    budget * 1000.0, LoadF(base, scene + 0x1F68), LoadF(base, scene + 0x1F6C),
                                    Load32(base, kBudgetMode + 4), scene, Load32(base, scene));
  if (b != g_budget_key) {
    g_budget_key = b;
    REXLOG_INFO("[pvs counts] {}", b);
  }
  const uint32_t s = track + kSettings;
  const std::string t = fmt::format(
      "TrackSettings (track+0x70): CommandBufferRecording TimeAllowed {} NumTextureFixupsAllowed {} "
      "NumGraphsAllowed {} PrerecordNextZone {}; Cubemap MeshSizeThreshold {} MeshLimit {} LimitPerFace {} "
      "FacesPerFrame {} FarDistance {}",
      LoadF(base, s + 0x564), Load32(base, s + 0x568), Load32(base, s + 0x56C), base[s + 0x570],
      LoadF(base, s + 0x154), Load32(base, s + 0x158), base[s + 0x15C], Load32(base, s + 0x160),
      LoadF(base, s + 0x164));
  if (t != g_settings_key) {
    g_settings_key = t;
    REXLOG_INFO("[pvs counts] {}", t);
  }
}

void ReportViews() {
  const double t = static_cast<double>(NowNs() - g_start_ns) * 1e-9;
  std::vector<double> budget, host, gate;
  std::vector<uint32_t> binds;
  uint32_t bind_stops = 0;
  for (const Frame& f : g_frames) {
    budget.push_back(f.budget * 1000.0);
    host.push_back(f.host_ms);
    if (f.gate >= 0) gate.push_back(f.gate * 1000.0);
    binds.push_back(f.binds);
    bind_stops += f.bind_stop ? 1 : 0;
  }
  REXLOG_INFO("[pvs counts] t={:.0f} {} frames; budget {} ms; sub_822D85A0 {} ms (host); time before the refresh "
              "{} ms; models bound {} a frame ({} frames stopped on the budget)",
              t, g_frames.size(), Mmm(budget), Mmm(host), Mmm(gate), Mmm(binds),
              bind_stops);
  for (int i = 0; i < 2; ++i) {
    std::vector<uint32_t> drawable, stuck, first, visited, stop_at, built;
    uint32_t frames = 0, reached = 0, stops = 0, skip_gate = 0, skip_budget = 0, building = 0, build_stops = 0;
    uint32_t no_setup = 0, no_load = 0, no_bind = 0;
    std::set<int32_t> sections, pendings;
    const ViewFrame* last = nullptr;
    const Frame* last_frame = nullptr;
    for (const Frame& f : g_frames) {
      const ViewFrame& v = f.v[i];
      if (v.section < 0) continue;
      ++frames;
      last = &v;
      last_frame = &f;
      sections.insert(v.section);
      if (v.pending >= 0) pendings.insert(v.pending);
      drawable.push_back(v.drawable);
      stuck.push_back(v.entries - std::min(v.entries, v.drawable));
      if (v.first_stuck != UINT32_MAX) first.push_back(v.first_stuck);
      no_setup = std::max(no_setup, v.no_setup);
      no_load = std::max(no_load, v.no_load);
      no_bind = std::max(no_bind, v.no_bind);
      if (v.built || v.build_left) {
        ++building;
        built.push_back(v.built);
        build_stops += v.build_stop ? 1 : 0;
      }
      if (v.visited) {
        visited.push_back(v.visited);
        if (v.refresh_stop) {
          ++stops;
          stop_at.push_back(v.last);
        } else if (v.visited >= v.count) {
          ++reached;
        }
      } else if (v.count || v.entries) {
        if (f.gate > 0.001) {
          ++skip_gate;
        } else {
          ++skip_budget;
        }
      }
    }
    if (!frames || !last) continue;
    std::string secs;
    for (int32_t s : sections) secs += fmt::format("{}{}", secs.empty() ? "" : ",", s);
    if (!pendings.empty()) {
      secs += " (built:";
      for (int32_t s : pendings) secs += fmt::format(" {}", s);
      secs += ")";
    }
    REXLOG_INFO("[pvs counts] t={:.0f} view {}: section {} (waypoint {}), {} instances / {} models listed, {} entries; "
                "drawable {}; not drawable {} (first at #{}; most: no model yet {}, not bound {}, not set up {}); "
                "refresh in {} of {} frames: reached the end {}, stopped on the budget {} (at #{}), visited {}; "
                "skipped {} (over 1 ms before it) + {} (budget spent before it); building the next section in {} "
                "frames (+{} entries a frame, {} stopped on the budget, {} left)",
                t, i, secs, last->waypoint, last->instances, last->models, last->entries, Mmm(drawable), Mmm(stuck),
                Mmm(first), no_load, no_bind, no_setup, visited.size(), frames, reached, stops, Mmm(stop_at),
                Mmm(visited), skip_gate, skip_budget, building, Mmm(built), build_stops,
                last_frame ? last_frame->v[i].build_left : 0);
  }
}

void ReportDraws(double t) {
  std::map<uint32_t, DrawKey> draw;
  std::set<std::string> jobs;
  {
    std::lock_guard lock(g_draw_m);
    draw.swap(g_draw);
    jobs.swap(g_jobs);
  }
  for (auto& [key, sigs] : draw) {
    const uint32_t r5 = key / 5, kind = key % 5;
    for (auto& [sig, d] : sigs) {
      std::vector<uint32_t> listed, drew, gated, undrawn, first;
      uint64_t nocb = 0, notready = 0, other = 0;
      uint64_t quarter[4] = {}, quarter_n[4] = {};  // entries not drawn / listed, by quarter of the list
      bool positions = false;
      for (const DrawRec& r : d.recs) {
        if (!r.listed) continue;
        listed.push_back(r.listed);
        drew.push_back(r.acc.drew + r.acc.other);
        gated.push_back(r.acc.gate);
        nocb += r.acc.nocb;
        notready += r.acc.notready;
        other += r.acc.other;
        if (!r.acc.state.empty()) {
          positions = true;
          uint32_t n = 0, f = UINT32_MAX;
          for (uint32_t k = 0; k < r.acc.state.size(); ++k) {
            const uint32_t q = k * 4 / static_cast<uint32_t>(r.acc.state.size());
            ++quarter_n[q];
            if (r.acc.state[k] == 1) continue;
            ++n;
            ++quarter[q];
            if (f == UINT32_MAX) f = k;
          }
          undrawn.push_back(n);
          if (f != UINT32_MAX) first.push_back(f);
        }
      }
      if (listed.empty()) continue;
      std::string p;
      for (uint32_t b = 0; b < 32; ++b) {
        if (d.passes & (1u << b)) p += fmt::format("{}{}", p.empty() ? "" : ",", b);
      }
      std::string pos;
      if (positions) {
        pos = fmt::format("; not drawn {} a call (first at #{}), share not drawn by quarter of the list", Mmm(undrawn),
                          Mmm(first));
        for (int q = 0; q < 4; ++q) {
          pos += fmt::format(" {:.0f}%", quarter_n[q] ? 100.0 * static_cast<double>(quarter[q]) / quarter_n[q] : 0.0);
        }
      }
      REXLOG_INFO("[pvs counts] t={:.0f} draw list {},{} (view object {:08X} mode {}, flags {:#x}; passes {}): {} calls, "
                  "listed {}, reached the gate {}, drawn {}; totals: no command buffer {}, not ready {}, other path "
                  "{}{}",
                  t, r5, kind, sig.first, d.mode, sig.second, p.empty() ? "-" : p, listed.size(), Mmm(listed),
                  Mmm(gated), Mmm(drew), nocb, notready, other, pos);
    }
  }
  if (!jobs.empty()) {
    std::string j;
    for (const std::string& s : jobs) j += fmt::format("{}{}", j.empty() ? "" : "; ", s);
    REXLOG_INFO("[pvs counts] t={:.0f} cull jobs: {}", t, j);
  }
}

}  // namespace

namespace fm4::pvs_counts {

bool On() { return REXCVAR_GET(fm4_debug_pvs_counts); }

void Before(const PPCContext& ctx, const uint8_t* base) {
  const uint32_t track = ctx.r3.u32;
  if (track != g_track) {
    g_track = track;
    g_track_atomic.store(track);
    g_frames.clear();
    g_budget_key.clear();
    g_settings_key.clear();
    g_pool_failed = Load32(base, kStreamHeap + 0x3C);
    if (!g_start_ns) g_start_ns = NowNs();
    REXLOG_INFO("[pvs counts] track {:08X}: {} sections", track,
                (Load32(base, track + kSections + 4) - Load32(base, track + kSections)) / kSectionSize);
  }
  g_frame = Frame{};
  g_frame.budget = ctx.f1.f64;
  g_t0 = NowNs();
  t_frame = &g_frame;
}

void After(const uint8_t* base, uint32_t track) {
  t_frame = nullptr;
  Frame& f = g_frame;
  f.host_ms = static_cast<double>(NowNs() - g_t0) * 1e-6;
  const uint32_t secs = Load32(base, track + kSections);
  const uint32_t n_secs = (Load32(base, track + kSections + 4) - secs) / kSectionSize;
  for (int i = 0; i < 2; ++i) {
    const uint32_t view = track + kViews[i];
    ViewFrame& v = f.v[i];
    // + 0x14 the view's section (sub_822A74E8); + 0x1C the one waiting to be built (-1 once built and swapped in)
    v.section = static_cast<int32_t>(Load32(base, view + 0x14));
    v.pending = static_cast<int32_t>(Load32(base, view + 0x1C));
    v.waypoint = static_cast<int32_t>(Load32(base, view + 4));
    if (v.section < 0 || static_cast<uint32_t>(v.section) >= n_secs) {
      v.section = -1;
      continue;
    }
    const uint32_t sec = secs + static_cast<uint32_t>(v.section) * kSectionSize;
    v.instances = (Load32(base, sec + 0x34) - Load32(base, sec + 0x30)) / 2;
    v.models = (Load32(base, sec + 4) - Load32(base, sec)) / 2;
    const uint32_t buf = view + 0x68 + 16 * (Load32(base, view + 0x88) & 1);
    const uint32_t b = Load32(base, buf), e = Load32(base, buf + 4);
    v.entries = e > b ? (e - b) / 256 : 0;
    if (v.entries > 70000) v.entries = 0;
    for (uint32_t k = 0; k < v.entries; ++k) {
      const uint16_t flags = Load16(base, b + k * 256 + 0xA);
      if ((flags & 0xB000) == 0xB000) {
        ++v.drawable;
        continue;
      }
      if (v.first_stuck == UINT32_MAX) v.first_stuck = k;
      if (!(flags & 0x8000)) {
        ++v.no_setup;
      } else if (!(flags & 0x2000)) {
        ++v.no_load;
      } else {
        ++v.no_bind;
      }
    }
  }
  g_frames.push_back(f);
  const int64_t now = NowNs();
  if (!g_next) g_next = now + 1000000000LL;
  if (now < g_next) return;
  g_next = now + 1000000000LL;
  LogSources(base, track, f.budget);
  ReportViews();
  const double t = static_cast<double>(now - g_start_ns) * 1e-9;
  REXLOG_INFO("[pvs counts] t={:.0f} {}", t, Pool(base));
  ReportDraws(t);
  g_frames.clear();
}

}  // namespace fm4::pvs_counts

#endif  // FM4EVER_DEV_TOOLS

// sub_822D8DF8(stopwatch r3): seconds since the stopwatch started (f1). Inside sub_822D85A0 (with the
// counters on) each call is matched to its phase by the return address (see the top of the file).
REX_HOOK_RAW(sub_822D8DF8) {
#if FM4EVER_DEV_TOOLS
  if (Frame* f = t_frame) {
    const uint32_t lr = static_cast<uint32_t>(ctx.lr);
    const uint32_t r21 = ctx.r21.u32, r25 = ctx.r25.u32, r26 = ctx.r26.u32, r27 = ctx.r27.u32,
                   r29 = ctx.r29.u32, r30 = ctx.r30.u32;
    const double budget = ctx.f31.f64;
    __imp__sub_822D8DF8(ctx, base);
    const double t = ctx.f1.f64;
    const bool over = t > budget;
    switch (lr) {
      case kLrBuild:
        if (int i = ViewOf(g_track, r21); i >= 0) {
          ViewFrame& v = f->v[i];
          ++v.built;
          v.build_left = r25 > r27 + 1 ? r25 - r27 - 1 : 0;
          if (over && r27 + 1 < r25) v.build_stop = true;
        }
        break;
      case kLrGate:
        f->gate = t;
        break;
      case kLrBind:
        ++f->binds;
        if (over) f->bind_stop = true;
        break;
      case kLrBindEnd:
        f->after_bind = t;
        break;
      case kLrRefresh:
        if (int i = ViewOf(g_track, r30 - 0x58); i >= 0) {
          ViewFrame& v = f->v[i];
          ++v.visited;
          v.last = r29;
          v.count = r26;
          if (over && r29 + 1 < r26) v.refresh_stop = true;
        }
        break;
      default:
        break;
    }
    return;
  }
#endif
  __imp__sub_822D8DF8(ctx, base);
}

// sub_8292EB40(job r3): culls one view's entries into the draw lists of the job's view ids.
REX_HOOK_RAW(sub_8292EB40) {
#if FM4EVER_DEV_TOOLS
  if (fm4::pvs_counts::On()) {
    const uint32_t job = ctx.r3.u32, track = g_track_atomic.load();
    const uint32_t entries = Load32(base, job + 0x1B98), count = Load32(base, job + 0x74);
    std::string who = "entries ?";
    for (int i = 0; i < 2; ++i) {
      const uint32_t view = track + kViews[i];
      if (track && entries >= view + 0x68 && entries < view + kViewSize) who = fmt::format("view {}", i);
    }
    std::string ids;
    for (uint32_t k = 0; k < count && k < 16; ++k) {
      ids += fmt::format("{}{}", ids.empty() ? "" : ",", static_cast<int32_t>(Load32(base, job + 0x1C + 4 * k)));
    }
    {
      std::lock_guard lock(g_draw_m);
      if (g_jobs.size() < 64) g_jobs.insert(fmt::format("{} -> ids {}", who, ids));
    }
  }
#endif
  __imp__sub_8292EB40(ctx, base);
}

// sub_823147E8(track r3, ?, r5, kind r6, flags r7, ?, view object r9): the per-pass draw of one draw list.
REX_HOOK_RAW(sub_823147E8) {
#if FM4EVER_DEV_TOOLS
  if (fm4::pvs_counts::On()) {
    const uint32_t track = ctx.r3.u32, view = ctx.r5.u32, kind = ctx.r6.u32, flags = ctx.r7.u32,
                   object = ctx.r9.u32;
    if (view < 22 && kind < 5) {
      const uint32_t list = track + kDrawLists + 16 * (view * 5 + kind);
      const uint32_t b = Load32(base, list), e = Load32(base, list + 4);
      DrawRec rec;
      rec.listed = e > b ? (e - b) / 12 : 0;
      if (rec.listed > 70000) rec.listed = 0;
      if (kind < 3) rec.acc.state.assign(rec.listed, 0);
      const uint32_t mode = object ? Load32(base, object + 0x1BC) : 0;
      DrawAcc* const outer = t_draw;
      t_draw = &rec.acc;
      __imp__sub_823147E8(ctx, base);
      t_draw = outer;
      std::lock_guard lock(g_draw_m);
      DrawSig& d = g_draw[view * 5 + kind][{object, flags}];
      d.mode = mode;
      d.passes |= rec.acc.passes;
      if (d.recs.size() < 1024) d.recs.push_back(std::move(rec));
      return;
    }
  }
#endif
  __imp__sub_823147E8(ctx, base);
}

// sub_82314680: the pass gate (see the top of the file). Only read here, before the game's own reads.
REX_HOOK_RAW(sub_82314680) {
#if FM4EVER_DEV_TOOLS
  if (DrawAcc* a = t_draw) {
    ++a->gate;
    const uint32_t pass = ctx.r4.u32, slot = ctx.r6.u32, inst = ctx.r8.u32;
    a->passes |= 1u << (pass & 31);
    const uint32_t ro = inst ? Load32(base, inst + 0x10) : 0;
    const uint32_t model = ro ? Load32(base, ro + 0x68) : 0;
    uint8_t outcome = 2;
    if (!model || !base[model + 0x114]) {
      ++a->notready;
    } else if (!(ctx.r10.u32 & 0xFF)) {
      ++a->other;
      outcome = 1;
    } else {
      const uint32_t idx = pass * 3 + slot;
      if (idx < Load32(base, model + 0x40) && Load32(base, Load32(base, model + 0x44) + idx * 128) != 0) {
        ++a->drew;
        outcome = 1;
      } else {
        ++a->nocb;
      }
    }
    if (static_cast<uint32_t>(ctx.lr) == kLrGateLoop) {
      const uint32_t k = ctx.r26.u32 & 0xFFFF;
      if (k < a->state.size()) a->state[k] = outcome;
    }
  }
#endif
  __imp__sub_82314680(ctx, base);
}
