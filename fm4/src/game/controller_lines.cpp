// The CONTROLLER page's callout lines for the pad picture in use.
//
// The page (scene 831_c_opt_controller) draws each of its 14 lines - Group_CONTROL.XBOX_Controller.LINE_* -
// as a flat-colour mesh of whole-unit cells in its own frame (the label end at the origin; the scene
// places it, LINE_RT2 turned half a turn): 1x1 dots every 3 units along the label's row, every 2 along
// and across a 45-degree leg, every 3 on a square one; a hollow 7x7 diamond at the button; a 5-cell tick
// at the label end. The scene's elements carry no transform the game's attribute API can change (a dump
// of the running page), and moving the meshes' vertices along a new path breaks the even
// spacing, and the game's lines fit only its own Xbox 360 pad, so for each style's picture (Xbox,
// PlayStation, Nintendo) each line is laid out again in that same style (a development tool
// writes the table): the part inside the picture's box is drawn into the style's picture
// (controller_page.png, beneath the pad's buttons), the part outside it - from the label to the picture's
// edge - is written here into the line's mesh: the game's tick stays, the dots are new 1x1 quads in the
// tick's colour, every other triangle is made empty. Nintendo with SWAP A / B has Nintendo's lines: the
// page writes the game's A and B texts into each other's labels instead (controller_options.cpp).
//
// The meshes are written as the scene file is read, before the page first draws: the game reads the
// file's tail - the meshes among it - into one buffer with a zip member's Read (sub_8297BE50 /
// sub_8297CE58: this, buffer, size; it returns the bytes read), so LINE_Y's mesh lies a fixed distance
// before that buffer's end (kSceneBytes - kSceneLineY; the others at their places beside it), checked
// at the end of every read. Should that ever miss, the page's opening looks for them in guest memory
// (about 1.2 s, on a thread of its own; the game's lines show until then). A mesh is recognised by its
// first two vertices and checked whole (32-byte vertices x, y,
// z = 0, normal 0, 0, 1, u, v, big-endian; its extent), with its 16-bit indices right after its vertices
// (the scene file's layout; checked: the first three as in the file, every one below the vertex count).
#include "game/controller_lines.h"
#include "app/dev_tools.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include "app/win32_shim.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/pad_style.h"
#include "game/howto_keyboard.h"
#include "game/kbm_keyboard.h"

namespace fm4::controller_lines {
namespace {

constexpr size_t kMaxDots = 48;
struct Cell {
  int x, y;
};
struct Point {
  float x, y;
};
struct Style {
  Point mark;           // the end mark's centre (in the picture), for the log
  uint32_t count;
  Cell dots[kMaxDots];  // outside the picture: lower-left corners
};
struct Line {
  const char* name;
  uint32_t vertices, indices;
  uint32_t signature[4];  // the first two vertices' x and y (float bits)
  uint16_t head[3];       // the first three indices
  int32_t offset;         // from LINE_Y's mesh, in the scene file's layout
  struct {
    float min_x, max_x, min_y, max_y;
  } extent;
  float tick[4];          // the tick's box: x0, x1, y0, y1
  Cell pos;               // the element's place in the scene
  bool turned;            // half a turn
  Style styles[3];        // xbox, playstation, nintendo
};

#include "game/controller_lines_table.inc"
constexpr size_t kLineCount = std::size(kLines);
constexpr uint32_t kStride = 32;
constexpr uint32_t kOne = 0x3F800000;  // 1.0f

uint32_t Load(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return __builtin_bswap32(v);
}
uint16_t Load16(const uint8_t* p) {
  uint16_t v;
  std::memcpy(&v, p, 2);
  return __builtin_bswap16(v);
}
void Store16(uint8_t* p, uint16_t v) {
  v = __builtin_bswap16(v);
  std::memcpy(p, &v, 2);
}
float LoadF(const uint8_t* p) {
  const uint32_t v = Load(p);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}
void StoreF(uint8_t* p, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  v = __builtin_bswap32(v);
  std::memcpy(p, &v, 4);
}

// A whole mesh at `p`: every vertex flat (z 0, normal 0, 0, 1) within the mesh's extent, reaching it,
// and its indices after it.
bool Whole(const uint8_t* p, const Line& line) {
  const auto& m = line.extent;
  float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
  for (uint32_t i = 0; i < line.vertices; ++i) {
    const uint8_t* v = p + i * kStride;
    if (Load(v + 8) || Load(v + 12) || Load(v + 16) || Load(v + 20) != kOne) return false;
    const float x = LoadF(v), y = LoadF(v + 4);
    if (!(x >= m.min_x - 0.6f && x <= m.max_x + 0.6f && y >= m.min_y - 0.6f && y <= m.max_y + 0.6f)) {
      return false;
    }
    x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
  }
  if (!(std::fabs(x0 - m.min_x) < 0.6f && std::fabs(x1 - m.max_x) < 0.6f && std::fabs(y0 - m.min_y) < 0.6f &&
        std::fabs(y1 - m.max_y) < 0.6f)) {
    return false;
  }
  const uint8_t* idx = p + line.vertices * kStride;
  for (int i = 0; i < 3; ++i) {
    if (Load16(idx + 2 * i) != line.head[i]) return false;
  }
  for (uint32_t i = 0; i < line.indices; ++i) {
    if (Load16(idx + 2 * i) >= line.vertices) return false;
  }
  return true;
}

uint32_t Bytes(const Line& m) { return m.vertices * kStride + m.indices * 2; }

// The 24 bytes a mesh's first vertex starts with (big-endian).
std::array<uint8_t, 24> Head(const Line& m) {
  std::array<uint8_t, 24> h{};
  const uint32_t words[6] = {m.signature[0], m.signature[1], 0, 0, 0, kOne};
  for (int i = 0; i < 6; ++i) {
    const uint32_t v = __builtin_bswap32(words[i]);
    std::memcpy(h.data() + 4 * i, &v, 4);
  }
  return h;
}

bool Starts(const uint8_t* p, const Line& m) {
  return Load(p) == m.signature[0] && Load(p + 4) == m.signature[1] && Load(p + 32) == m.signature[2] &&
         Load(p + 36) == m.signature[3];
}

// Committed, readable host ranges of guest memory [lo, hi).
void ForEachRegion(uint8_t* base, uint32_t lo, uint32_t hi, const std::function<void(uint32_t, uint32_t)>& fn) {
  uint64_t at = lo;
  while (at < hi) {
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(base + at, &info, sizeof(info))) break;
    const uint64_t start = uint64_t(static_cast<uint8_t*>(info.BaseAddress) - base);
    const uint64_t end = std::min<uint64_t>(start + info.RegionSize, hi);
    const DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                           PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (info.State == MEM_COMMIT && (info.Protect & readable) && !(info.Protect & PAGE_GUARD) && end > at) {
      fn(uint32_t(std::max<uint64_t>(start, at)), uint32_t(end));
    }
    at = std::max<uint64_t>(end, at + 0x1000);
  }
}

struct Found {
  std::vector<uint32_t> at[kLineCount];        // each copy of each mesh (guest addresses)
  std::vector<uint8_t> original[kLineCount];   // its vertices and indices as the game made them
  std::vector<uint8_t> written[kLineCount];    // as last written (empty: none)
};

std::mutex g_mutex;
Found g_found;
bool g_ready = false;      // g_found holds the meshes of the page open now
bool g_open = false;       // the page is open: its meshes may be written
int g_applied = -1;        // the style the meshes hold (-1: none written yet)
bool g_read = false;       // g_found came from the scene file's read (no search needed)
std::atomic<uint32_t> g_scan{0};  // the page opening each scan belongs to

// The meshes of the open page: where they were last time (still holding the game's bytes or FM4ever's),
// else a scan of guest memory for LINE_Y's mesh and the others at their places beside it.
void Locate(uint8_t* base, uint32_t scan) {
  const auto start = std::chrono::steady_clock::now();
  Found found;
  {
    std::lock_guard lock(g_mutex);
    found = g_found;
  }
  auto still = [&](size_t i, uint32_t at) {
    const std::vector<uint8_t>& now = found.written[i].empty() ? found.original[i] : found.written[i];
    return now.size() == Bytes(kLines[i]) && std::memcmp(base + at, now.data(), now.size()) == 0;
  };
  bool kept = true;
  for (size_t i = 0; i < kLineCount && kept; ++i) {
    kept = !found.at[i].empty();
    for (uint32_t at : found.at[i]) kept = kept && still(i, at);
  }
  if (!kept) {
    found = {};
    std::vector<uint32_t> heads;
    const std::array<uint8_t, 24> head = Head(kLines[0]);
    for (const auto& [lo, hi] : {std::pair<uint32_t, uint32_t>{0x40000000u, 0x80000000u},
                                 std::pair<uint32_t, uint32_t>{0xA0000000u, 0xC0000000u}}) {
      ForEachRegion(base, lo, hi, [&](uint32_t a, uint32_t b) {
        const uint8_t* p = base + a;
        const uint8_t* end = base + b;
        const std::boyer_moore_horspool_searcher searcher(head.begin(), head.end());
        for (auto it = std::search(p, end, searcher); it != end; it = std::search(it + 1, end, searcher)) {
          const uint32_t at = uint32_t(it - base);
          if (uint64_t(at) + Bytes(kLines[0]) <= b && Starts(it, kLines[0]) && Whole(it, kLines[0])) {
            heads.push_back(at);
          }
        }
      });
    }
    for (uint32_t y : heads) {
      for (size_t i = 0; i < kLineCount; ++i) {
        const uint32_t at = uint32_t(int64_t(y) + kLines[i].offset);
        if (Starts(base + at, kLines[i]) && Whole(base + at, kLines[i])) found.at[i].push_back(at);
      }
    }
    for (size_t i = 0; i < kLineCount; ++i) {
      if (found.at[i].empty()) {
        REXLOG_WARN("[controller lines] {} not found beside {}", kLines[i].name, kLines[0].name);
        continue;
      }
      const uint8_t* p = base + found.at[i][0];
      found.original[i].assign(p, p + Bytes(kLines[i]));
    }
  }
  const double ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  std::lock_guard lock(g_mutex);
  if (scan != g_scan.load() || !g_open) return;
  g_found = std::move(found);
  g_ready = true;
  g_applied = kept ? g_applied : -1;
  size_t copies = 0;
  for (const auto& a : g_found.at) copies += a.size();
  REXLOG_INFO("[controller lines] {} line meshes {} ({} copies, {:.0f} ms)", kLineCount,
              kept ? "where they were" : "found", copies, ms);
}

// The mesh for a style: the game's tick, the dots outside the
// picture as 1x1 quads in the tick's colour and winding, the rest of the indices empty triangles.
// Empty when the mesh has no tick or too few vertices.
std::vector<uint8_t> Build(const Line& m, const Style& s, const std::vector<uint8_t>& original) {
  std::vector<uint8_t> out = original;
  uint8_t* verts = out.data();
  uint8_t* idx = verts + m.vertices * kStride;
  auto x_of = [&](uint32_t v) { return LoadF(original.data() + v * kStride); };
  auto y_of = [&](uint32_t v) { return LoadF(original.data() + v * kStride + 4); };
  auto in_tick = [&](uint32_t v) {
    constexpr float e = 0.01f;
    return x_of(v) >= m.tick[0] - e && x_of(v) <= m.tick[1] + e && y_of(v) >= m.tick[2] - e &&
           y_of(v) <= m.tick[3] + e;
  };
  std::vector<uint16_t> keep;
  std::vector<bool> used(m.vertices, false);
  const uint8_t* oi = original.data() + m.vertices * kStride;
  for (uint32_t t = 0; t + 2 < m.indices; t += 3) {
    const uint16_t a = Load16(oi + 2 * t), b = Load16(oi + 2 * t + 2), c = Load16(oi + 2 * t + 4);
    if (in_tick(a) && in_tick(b) && in_tick(c)) {
      keep.insert(keep.end(), {a, b, c});
      used[a] = used[b] = used[c] = true;
    }
  }
  if (keep.empty()) return {};
  // The tick's winding (its first triangle's), for the new quads.
  const uint16_t k0 = keep[0], k1 = keep[1], k2 = keep[2];
  const float area = (x_of(k1) - x_of(k0)) * (y_of(k2) - y_of(k0)) - (y_of(k1) - y_of(k0)) * (x_of(k2) - x_of(k0));
  const bool ccw = area > 0;
  std::vector<uint16_t> free;
  for (uint32_t v = 0; v < m.vertices; ++v) {
    if (!used[v]) free.push_back(uint16_t(v));
  }
  if (free.size() < size_t(s.count) * 4 || keep.size() + size_t(s.count) * 6 > m.indices) return {};
  std::vector<uint16_t> tris = keep;
  const uint8_t* uv = original.data() + k0 * kStride + 24;  // the tick's texture coordinates
  for (uint32_t d = 0; d < s.count; ++d) {
    const float x = float(s.dots[d].x), y = float(s.dots[d].y);
    const float corners[4][2] = {{x, y}, {x + 1, y}, {x + 1, y + 1}, {x, y + 1}};
    uint16_t q[4];
    for (int c = 0; c < 4; ++c) {
      q[c] = free[d * 4 + c];
      uint8_t* v = verts + q[c] * kStride;
      StoreF(v, corners[c][0]);
      StoreF(v + 4, corners[c][1]);
      std::memcpy(v + 24, uv, 8);
    }
    if (ccw) {
      tris.insert(tris.end(), {q[0], q[1], q[2], q[0], q[2], q[3]});
    } else {
      tris.insert(tris.end(), {q[0], q[2], q[1], q[0], q[3], q[2]});
    }
  }
  tris.resize(m.indices, k0);  // empty triangles
  for (uint32_t i = 0; i < m.indices; ++i) Store16(idx + 2 * i, tris[i]);
  return out;
}

void AimLocked(uint8_t* base, int style) {
  if (style < 0 || style > 3) return;
  if (!g_open || !g_ready || style == g_applied) return;
  for (size_t i = 0; i < kLineCount; ++i) {
    const Line& m = kLines[i];
    const std::vector<uint8_t>& o = g_found.original[i];
    if (g_found.at[i].empty() || o.size() != Bytes(m)) continue;
    std::vector<uint8_t> bytes;
    {
      const Style& s = m.styles[std::min(style, 2)];  // 3, Nintendo with SWAP A / B: Nintendo's
      bytes = Build(m, s, o);
      if (bytes.empty()) {
        REXLOG_WARN("[controller lines] {} (style {}): no tick or too few vertices; left as the game's", m.name,
                    style);
        bytes = o;
      } else {
        // The end mark's centre in the scene.
        const float mx = m.turned ? m.pos.x - s.mark.x : m.pos.x + s.mark.x;
        const float my = m.turned ? m.pos.y - s.mark.y : m.pos.y + s.mark.y;
        REXLOG_INFO("[controller lines] {} (style {}): end mark at {:.1f}, {:.1f} (scene), {} dots outside the "
                    "picture",
                    m.name, style, mx, my, s.count);
      }
    }
    for (uint32_t at : g_found.at[i]) std::memcpy(base + at, bytes.data(), bytes.size());
    g_found.written[i] = std::move(bytes);
  }
  g_applied = style;
}

// FM4_DEBUG_PAGE_LINES=off (test aid): the lines as the game has them.
bool LinesOff() {
  static const bool off = [] {
    const char* v = FM4_DEV_GETENV("FM4_DEBUG_PAGE_LINES");
    return v && std::strcmp(v, "off") == 0;
  }();
  return off;
}

}  // namespace

// A zip member read into [dest, dest + bytes): when that ends with the CONTROLLER scene's tail, its
// meshes are written for the style in use there and then.
void OnRead(uint8_t* base, uint32_t dest, uint32_t bytes) {
  constexpr uint32_t kTail = kSceneBytes - kSceneLineY;  // LINE_Y's mesh to the file's end
  if (bytes < kTail || int32_t(bytes) < 0) return;
  const uint32_t y = dest + bytes - kTail;
  if (!Starts(base + y, kLines[0]) || LinesOff()) return;
  Found found;
  for (size_t i = 0; i < kLineCount; ++i) {
    const uint32_t at = uint32_t(int64_t(y) + kLines[i].offset);
    if (at < dest || uint64_t(at) + Bytes(kLines[i]) > uint64_t(dest) + bytes || !Starts(base + at, kLines[i]) ||
        !Whole(base + at, kLines[i])) {
      REXLOG_WARN("[controller lines] scene read at {:08X}: {} not where expected; left to the search", dest,
                  kLines[i].name);
      return;
    }
    found.at[i].push_back(at);
    found.original[i].assign(base + at, base + at + Bytes(kLines[i]));
  }
  const int style = int(fm4::pad_style::StyleIndex());
  std::lock_guard lock(g_mutex);
  g_scan.fetch_add(1);  // a search still running for an earlier opening is dropped
  g_found = std::move(found);
  g_open = g_ready = g_read = true;
  g_applied = -1;
  AimLocked(base, style);
  REXLOG_INFO("[controller lines] the scene's meshes read at {:08X}: written for style {} before the page "
              "shows", y, style);
}

void OnPageOpen(uint8_t* base) {
  uint32_t scan;
  {
    std::lock_guard lock(g_mutex);
    if (g_read && g_ready) return;  // written as the scene was read
    REXLOG_WARN("[controller lines] the scene's meshes were not seen as it was read; searching guest memory");
    g_open = true;
    g_ready = false;
    scan = g_scan.fetch_add(1) + 1;
  }
  std::thread(Locate, base, scan).detach();
}

void Aim(uint8_t* base, int style) {
  std::lock_guard lock(g_mutex);
  AimLocked(base, style);
}

void OnPageClose() {
  std::lock_guard lock(g_mutex);
  g_open = false;
  g_ready = false;
  g_read = false;
  g_scan.fetch_add(1);
}

}  // namespace fm4::controller_lines

// A zip member's Read(this, buffer, size) -> bytes read: the two stream kinds (the CONTROLLER
// scene's meshes, the HOW TO PLAY page with the keyboard and the KEYBOARD + MOUSE page's picture).
REX_EXTERN(__imp__sub_8297BE50);
REX_EXTERN(__imp__sub_8297CE58);
REX_HOOK_RAW(sub_8297BE50) {
  const uint32_t dest = ctx.r4.u32;
  __imp__sub_8297BE50(ctx, base);
  fm4::controller_lines::OnRead(base, dest, ctx.r3.u32);
  fm4::howto_keyboard::OnRead(base, dest, ctx.r3.u32);
  fm4::kbm_keyboard::OnRead(base, dest, ctx.r3.u32);
}
REX_HOOK_RAW(sub_8297CE58) {
  const uint32_t dest = ctx.r4.u32;
  __imp__sub_8297CE58(ctx, base);
  fm4::controller_lines::OnRead(base, dest, ctx.r3.u32);
  fm4::howto_keyboard::OnRead(base, dest, ctx.r3.u32);
  fm4::kbm_keyboard::OnRead(base, dest, ctx.r3.u32);
}
