// The guard of the render view's lighting row behind vertex constant c40 (chrome bumpers black after the
// paint shop). A bug fix of the port, built in, no setting.
//
// What the game does (default.xex 0.0.4.8, from FM4ever's own analysis):
// sub_823179E8(device, view, rotation) writes the vertex constants c36-c40 into the device's constant shadow
// (vertex c<n> at device + 0x780 + 16 n) from the render view's rows + 0x198 (c36), + 0x1C8 / + 0x1D8 / + 0x1E8
// (c37-c39, the room's ambient light, game\ambient_check.cpp) and + 0x1F8 (c40), each turned into the object's
// frame by sub_82317B70. It runs every frame for every car part (from sub_82316018, the view being the one with the
// flags at + 0x24C) and every wheel (from sub_823165B8). The chrome's vertex shader (419F53F80378EF5E) makes
// saturate(dot(vertex attribute, c40)) and its pixel shader (C2296ADC601D1072) scales the cube reflection by it.
//
// The fault: after a paint-shop visit the + 0x1F8 row held integer
// bookkeeping (game\view_light_guard.h), so c40 was 0 and the bumpers, the grille and the windscreen frame drew
// black until mode select and back rebuilt the view. What writes over the row is not known yet. The game's own set-up
// of a view also reads leftover memory there for a few frames (a boot to the opening race: 14 render frames).
//
// The guard: a view whose row has been junk for kJunkFrames render frames in a row (view_light_guard.h) gets the
// last trusted row seen in any view for each call, and the junk is put back afterwards (unless something wrote the row
// meanwhile): the c36-c40 the game writes are then as from a good row, and the view's memory is left as the game had
// it, in case the bytes belong to something else now. A row that is not junk, and a short run of junk (a view being
// set up), are never touched: those frames are byte-for-byte the game's own. A warning when a stand-in starts, a line
// at most every 10 s while it lasts, and one when the view's row is good again.
//
// Development builds also log every change of a view's row (and a view's first row), at most 24 lines per 10 s, so a
// paint-shop session shows when it is written over (and, from the lines around it, by what).
#include "game/view_light_guard.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>

#include <fmt/format.h>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/ppc/func.h>

#include "game/aspect.h"

REX_EXTERN(__imp__sub_823179E8);  // vertex c36-c40 from the render view's lighting rows (device, view, rotation)

namespace {

using fm4::view_light::JunkRow;
using fm4::view_light::kJunkFrames;
using fm4::view_light::TrustedRow;
using Row = std::array<uint32_t, 4>;
using Clock = std::chrono::steady_clock;

constexpr uint32_t kRowOffset = 0x1F8;  // the view's row behind c40
constexpr auto kQuiet = std::chrono::seconds(10);

bool PlausibleView(uint32_t view) { return view >= 0x00100000u && view < 0xE0000000u - 0x1000u && !(view & 3); }

Row LoadRow(const uint8_t* base, uint32_t at) {
  Row r;
  for (int i = 0; i < 4; ++i) r[i] = rex::memory::load_and_swap<uint32_t>(base + at + 4 * i);
  return r;
}

void StoreRow(uint8_t* base, uint32_t at, const Row& r) {
  for (int i = 0; i < 4; ++i) rex::memory::store_and_swap<uint32_t>(base + at + 4 * i, r[i]);
}

std::string Text(const Row& r) {
  float f[4];
  std::memcpy(f, r.data(), sizeof(f));
  return fmt::format("({:.6g}, {:.6g}, {:.6g}, {:.6g} = {:08X} {:08X} {:08X} {:08X})", f[0], f[1], f[2], f[3], r[0], r[1],
                     r[2], r[3]);
}

// A view seen lately (the oldest entry is reused).
struct View {
  uint32_t view = 0;
  Row row{};                    // its row at the last call
  uint32_t junk_frames = 0;     // render frames in a row its row was junk
  uint32_t junk_last_frame = 0;
  bool standing_in = false;     // its junk is stood in for
  uint64_t calls = 0, calls_logged = 0;  // calls stood in for, and at the last log line
  Clock::time_point logged{};
};

// All under g_mutex (recursive: the original runs under it while a junk row is stood in for).
std::recursive_mutex g_mutex;
std::array<View, 32> g_views{};
size_t g_views_next = 0;
Row g_trusted{};
bool g_have_trusted = false;
uint32_t g_trusted_frame = 0;

#if FM4EVER_DEV_TOOLS
Clock::time_point g_window{};
uint32_t g_window_lines = 0, g_window_dropped = 0;
constexpr uint32_t kWindowLines = 24;

void DevLine(const std::string& line, Clock::time_point now) {
  if (now - g_window >= kQuiet) {
    if (g_window_dropped) {
      REXLOG_INFO("[view light] ({} more row changes not logged in the last 10 s)", g_window_dropped);
    }
    g_window = now;
    g_window_lines = 0;
    g_window_dropped = 0;
  }
  if (g_window_lines >= kWindowLines) {
    ++g_window_dropped;
    return;
  }
  ++g_window_lines;
  REXLOG_INFO("{}", line);
}

const char* Kind(const Row& r) { return JunkRow(r.data()) ? ", junk" : TrustedRow(r.data()) ? "" : ", untrusted"; }
#endif

View& Find(uint32_t view, const Row& row, uint32_t frame, uint32_t caller, Clock::time_point now) {
  for (View& v : g_views) {
    if (v.view != view) continue;
#if FM4EVER_DEV_TOOLS
    if (v.row != row) {
      DevLine(fmt::format("[view light] render frame {}: view {:08X}'s lighting row (c40) changed {} -> {}{} (read for "
                          "{:08X})",
                          frame, view, Text(v.row), Text(row), Kind(row), caller),
              now);
    }
#endif
    return v;
  }
  View& v = g_views[g_views_next];
  g_views_next = (g_views_next + 1) % g_views.size();
  v = View{};
  v.view = view;
  v.row = row;
#if FM4EVER_DEV_TOOLS
  DevLine(fmt::format("[view light] render frame {}: view {:08X}'s lighting row (c40) first seen {}{} (read for {:08X})",
                      frame, view, Text(row), Kind(row), caller),
          now);
#else
  (void)frame, (void)caller, (void)now;
#endif
  return v;
}

}  // namespace

REX_HOOK_RAW(sub_823179E8) {
  const uint32_t view = ctx.r4.u32;
  if (!PlausibleView(view)) {
    __imp__sub_823179E8(ctx, base);
    return;
  }
  const uint32_t at = view + kRowOffset;
  std::unique_lock lock(g_mutex);
  const Row row = LoadRow(base, at);
  const auto now = Clock::now();
  const uint32_t frame = fm4::aspect::RenderFrame();
  View& v = Find(view, row, frame, static_cast<uint32_t>(ctx.lr), now);
  v.row = row;
  if (!JunkRow(row.data())) {
    if (TrustedRow(row.data())) {
      g_trusted = row;
      g_have_trusted = true;
      g_trusted_frame = frame;
    }
    if (v.standing_in) {
      REXLOG_INFO("[view light] render frame {}: view {:08X}'s lighting row (c40) is good again {} after {} draws "
                  "stood in for",
                  frame, view, Text(row), v.calls);
    }
    v.junk_frames = 0;
    v.standing_in = false;
    lock.unlock();
    __imp__sub_823179E8(ctx, base);
    return;
  }
  if (v.junk_frames == 0 || frame != v.junk_last_frame) {
    ++v.junk_frames;
    v.junk_last_frame = frame;
  }
  if (v.junk_frames < kJunkFrames || !g_have_trusted) {
    lock.unlock();
    __imp__sub_823179E8(ctx, base);
    return;
  }
  ++v.calls;
  if (!v.standing_in) {
    v.standing_in = true;
    v.calls = 1;
    v.calls_logged = 1;
    v.logged = now;
    REXLOG_WARN("[view light] render frame {}: view {:08X}'s lighting row (c40) junk for {} frames {}; the one of render "
                "frame {} stands in {} (else the car's chrome draws black)",
                frame, view, v.junk_frames, Text(row), g_trusted_frame, Text(g_trusted));
  } else if (now - v.logged >= kQuiet) {
    REXLOG_WARN("[view light] render frame {}: view {:08X}'s lighting row (c40) still junk {}: {} draws stood in for in "
                "the last 10 s",
                frame, view, Text(row), v.calls - v.calls_logged);
    v.logged = now;
    v.calls_logged = v.calls;
  }
  // The trusted row for this call; the junk back afterwards unless the row was written meanwhile.
  const Row stand_in = g_trusted;
  StoreRow(base, at, stand_in);
  __imp__sub_823179E8(ctx, base);
  if (LoadRow(base, at) == stand_in) StoreRow(base, at, row);
}
