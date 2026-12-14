// Debug tool: FM4 renders car-select thumbnails of a list of cars, the way it renders a garage
// thumbnail when a car is bought.
//
// fm4_debug_render_thumbnails = "1556,1553,..." (car ids, optional ":colour" = Combo_Colors
// Sequence, default 1 = the car's first stock colour). Off by default, and refused unless the user
// data root is data\user-test. Once the main menu is up, one car at a time:
//   1. add it to the garage without paying, with the purchase's save task (the one that renders):
//      sub_82432FC0(&task, career, car id, colour, &garage id, 1 = bought, &null ref, 1 = task);
//      the task holds the new CCarInGarage at +0x4C.
//   2. request the render the save task would request: sub_824128F8(&handle, car, 1, 0) (the
//      UIThumBig studio, 768x288 atlas: 3/4 view at x 0-607, side view rotated at x 608-767).
//   3. poll it every frame as the save task does: sub_823DEC08(copy of handle, &vector) returns 1
//      when done and appends {stream, "<save volume>Thumbnails\Thumbnail_<garage id>.xdc"} (a
//      0x2C-byte element) to the vector.
//   4. copy the stream (CBinaryStream: +0x50 size, +0x58 mode, +0x14 seek, +0x30 read; the save
//      popup's own copy loop sub_826B5B18 uses the same slots) into
//      <out>\Thumbnail_<car id>.xdc on the host, then release everything.
// The save task itself never runs and the profile is never saved by this tool: the cars exist only
// in memory, and the save files on disk are not touched (the game may still save on its own).
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "game/benchmark.h"
#include "app/dev_tools.h"
#include "game/guest_call.h"
#include "game/page_jump_menu.h"
#include "app/path_text.h"

REXCVAR_DECLARE(std::string, user_data_root);

FM4_DEV_CVAR_STRING(fm4_debug_render_thumbnails, "", "FM4",
                    "Debug: car ids (comma-separated, optional :colour sequence, default 1) whose "
                    "garage thumbnail FM4 renders once the main menu is up; the cars are added to the "
                    "garage in memory and the renders written to fm4_debug_render_thumbnails_out. "
                    "Refused unless user_data_root is data/user-test. Empty = off");
FM4_DEV_CVAR_STRING(fm4_debug_render_thumbnails_out, "", "FM4",
                    "Debug: folder for fm4_debug_render_thumbnails (Thumbnail_<car id>.xdc + "
                    "renders.csv); empty = <user_data_root>/thumbnail_renders");
FM4_DEV_CVAR_STRING(fm4_debug_thumbnail_cams, "", "FM4",
                    "Debug: per-car thumbnail cameras, 'id:k[:ks],...': the car's 608x288 (3/4) view "
                    "from the default camera moved back k times along its line, the aim raised k "
                    "times so the wheels keep their row (ks: the same for the 288x160 side view), "
                    "as FM4's own per-car ThumbnailCamSettings.xml entries. Empty = off");

REX_EXTERN(sub_82853370);  // operator new(size)
REX_EXTERN(sub_823E7A60);  // operator delete(p)
REX_EXTERN(sub_82520730);  // the active player's career (ignores r3)
REX_EXTERN(sub_823F29C0);  // career: number of garage cars
REX_EXTERN(sub_82432FC0);  // career: add a car to the garage (see above)
REX_EXTERN(sub_824128F8);  // CCarInGarage: request its garage thumbnail render
REX_EXTERN(sub_824F1D78);  // thumbnail handle: copy-construct
REX_EXTERN(sub_823DEC08);  // thumbnail handle (by value): done? appends the result
REX_EXTERN(sub_823B9928);  // result element (0x2C bytes): destroy
REX_EXTERN(sub_823D7908);  // camera map: insert or assign(map, key (r4, 64-bit), &value 0x30, 0)

namespace fm4::paint {
void DebugSwapTick(PPCContext& ctx, uint8_t* base);  // stripe_fix.cpp: fm4_debug_paint_swap_test
bool DebugSwapHolding();
}  // namespace fm4::paint

REX_EXTERN(__imp__sub_82554410);  // ForzaUI::CMainMenu: per-frame input (vtable 0x8203E9C4 slot 9)
REX_EXTERN(__imp__sub_823DA438);  // CCarThumbnailManager: ThumbnailCamSettings.xml -> map at +0x54

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr uint32_t kResultSize = 0x2C;
constexpr auto kSettle = std::chrono::seconds(8);         // main menu up -> first car
constexpr auto kRenderTimeout = std::chrono::seconds(180);

uint32_t Load32(const uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, base + a, 4);
  return __builtin_bswap32(v);
}

void Store32(uint8_t* base, uint32_t a, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(base + a, &v, 4);
}

// Guest calls from a hook, on its own registers, with scratch memory on the guest stack below the
// hook's frame (free: the hooked function would have used it itself).
class Guest {
 public:
  Guest(PPCContext& parent, uint8_t* base) : base_(base) {
    ctx_.r13 = parent.r13;
    ctx_.fpscr = parent.fpscr;
    scratch_top_ = (parent.r1.u32 - 0x200) & ~0xFu;
    scratch_ = scratch_top_;
    ctx_.r1.u32 = scratch_top_ - kScratchBytes - 0x100;
  }

  uint8_t* base() const { return base_; }
  // The caller's parameter save area: stack arguments past r10 (the 9th at +0x54).
  uint32_t StackArgs() const { return ctx_.r1.u32; }

  uint32_t Call(PPCFunc* fn, std::initializer_list<uint64_t> args) {
    PPCRegister* regs[] = {&ctx_.r3, &ctx_.r4, &ctx_.r5, &ctx_.r6, &ctx_.r7, &ctx_.r8, &ctx_.r9,
                           &ctx_.r10};
    size_t i = 0;
    for (uint64_t a : args) regs[i++]->u64 = a;
    const uint32_t r1 = ctx_.r1.u32;
    fm4::guest::ThreadRegisters keep(ctx_);  // the hook's own registers left as they were
    fn(ctx_, base_);
    ctx_.r1.u32 = r1;
    return ctx_.r3.u32;
  }

  uint32_t CallVirtual(uint32_t object, uint32_t offset, std::initializer_list<uint64_t> args) {
    const uint32_t fn = Load32(base_, Load32(base_, object) + offset);
    return Call(rex::runtime::ResolveIndirectFunction(fn), args);
  }

  uint32_t Alloc(uint32_t bytes) {
    scratch_ = (scratch_ - bytes) & ~0xFu;
    std::memset(base_ + scratch_, 0, bytes);
    return scratch_;
  }

 private:
  static constexpr uint32_t kScratchBytes = 0x800;
  PPCContext ctx_{};
  uint8_t* base_;
  uint32_t scratch_top_ = 0, scratch_ = 0;
};

// MSVC std::string (0x1C bytes at +0: 16-byte buffer or pointer, +0x10 size, +0x14 capacity).
std::string GuestStdString(const uint8_t* base, uint32_t s) {
  const uint32_t size = std::min<uint32_t>(Load32(base, s + 0x10), 1024);
  const uint32_t cap = Load32(base, s + 0x14);
  const uint32_t data = cap >= 0x10 ? Load32(base, s) : s;
  return std::string(reinterpret_cast<const char*>(base + data), size);
}

struct Job {
  uint32_t car_id = 0;
  uint32_t colour = 1;
};

struct Result {
  Job job;
  uint32_t garage_id = 0;
  uint32_t bytes = 0;
  double seconds = 0;
  std::string guest_path, status;
};

enum class State { kInit, kOff, kSettle, kNext, kPoll, kDone };

struct Batch {
  State state = State::kInit;
  std::vector<Job> jobs;
  size_t next = 0;
  fs::path out_dir;
  std::vector<Result> results;
  Clock::time_point t0;
  // the car in flight
  Job job;
  uint32_t task = 0, handle = 0, garage_id = 0;
  uint32_t last_res_state = 0xFFFFFFFF;
};
Batch g;  // only touched on the game's UI thread (CMainMenu's input)

std::vector<Job> ParseJobs(const std::string& text) {
  std::vector<Job> jobs;
  std::string token;
  auto flush = [&] {
    if (token.empty()) return;
    Job j;
    const size_t colon = token.find(':');
    try {
      j.car_id = uint32_t(std::stoul(token.substr(0, colon)));
      if (colon != std::string::npos) j.colour = uint32_t(std::stoul(token.substr(colon + 1)));
      if (j.car_id) jobs.push_back(j);
    } catch (...) {
      REXLOG_WARN("[thumbs] ignoring '{}' in fm4_debug_render_thumbnails", token);
    }
    token.clear();
  };
  for (char c : text) {
    if (c == ',' || c == ';' || std::isspace(static_cast<unsigned char>(c))) {
      flush();
    } else {
      token += c;
    }
  }
  flush();
  return jobs;
}

bool IsTestUserRoot(const std::string& root) {
  fs::path p(root);
  std::string leaf = fm4::PathText(p.has_filename() ? p.filename() : p.parent_path().filename());
  std::transform(leaf.begin(), leaf.end(), leaf.begin(),
                 [](unsigned char c) { return char(std::tolower(c)); });
  return leaf == "user-test";
}

void WriteCsv() {
  std::ofstream f(g.out_dir / "renders.csv", std::ios::trunc);
  f << "car_id,colour,garage_id,bytes,seconds,status,guest_path\n";
  for (const Result& r : g.results) {
    f << fmt::format("{},{},{},{},{:.1f},{},{}\n", r.job.car_id, r.job.colour, r.garage_id, r.bytes,
                     r.seconds, r.status, r.guest_path);
  }
}

void Finish(Guest& gc, const std::string& status, uint32_t bytes, const std::string& guest_path) {
  uint8_t* base = gc.base();
  if (g.handle) {
    const uint32_t res = Load32(base, g.handle + 0x1C);
    if (res) gc.CallVirtual(res, 0x8, {res});  // release the render
    gc.Call(sub_823E7A60, {g.handle});
  }
  if (g.task) gc.CallVirtual(g.task, 0x8, {g.task});  // release the save task (and its car)
  Result r;
  r.job = g.job;
  r.garage_id = g.garage_id;
  r.bytes = bytes;
  r.seconds = std::chrono::duration<double>(Clock::now() - g.t0).count();
  r.guest_path = guest_path;
  r.status = status;
  REXLOG_INFO("[thumbs] car {} colour {} garage {}: {} ({} bytes, {:.1f} s) {}", r.job.car_id,
              r.job.colour, r.garage_id, status, bytes, r.seconds, guest_path);
  g.results.push_back(r);
  WriteCsv();
  g.task = g.handle = g.garage_id = 0;
  g.last_res_state = 0xFFFFFFFF;
  g.state = State::kNext;
}

void StartNext(Guest& gc) {
  uint8_t* base = gc.base();
  if (g.next >= g.jobs.size()) {
    size_t ok = 0;
    for (const Result& r : g.results) ok += r.status == "ok";
    REXLOG_INFO("[thumbs] done: {} of {} rendered into {}", ok, g.results.size(), fm4::PathText(g.out_dir));
    g.state = State::kDone;
    return;
  }
  g.job = g.jobs[g.next++];
  g.t0 = Clock::now();
  const uint32_t career = gc.Call(sub_82520730, {0});
  if (!career) {
    Finish(gc, "no-career", 0, "");
    return;
  }
  const uint32_t task_slot = gc.Alloc(4);
  const uint32_t garage_slot = gc.Alloc(4);
  const uint32_t ref_slot = gc.Alloc(4);           // a null TReference, consumed by the callee
  Store32(base, gc.StackArgs() + 0x54, 0);         // 9th argument (byte): 0, as the multi-buy
  gc.Call(sub_82432FC0, {task_slot, career, g.job.car_id, g.job.colour, garage_slot, 1, ref_slot, 1});
  g.task = Load32(base, task_slot);
  g.garage_id = Load32(base, garage_slot);
  const uint32_t car = g.task ? Load32(base, g.task + 0x4C) : 0;
  if (!g.task || !g.garage_id || !car) {
    Finish(gc, "add-failed", 0, "");
    return;
  }
  g.handle = gc.Call(sub_82853370, {0x20});
  gc.Call(sub_824128F8, {g.handle, car, 1, 0});
  if (!Load32(base, g.handle + 0x1C)) {
    Finish(gc, "no-request", 0, "");  // e.g. no save volume
    return;
  }
  REXLOG_INFO("[thumbs] car {} colour {}: garage id {}, render requested ({} cars in the garage)",
              g.job.car_id, g.job.colour, g.garage_id, gc.Call(sub_823F29C0, {career}));
  g.state = State::kPoll;
}

// Copies the guest stream into a host file; returns the byte count (0 on failure).
uint32_t SaveStream(Guest& gc, uint32_t stream, const fs::path& path) {
  uint8_t* base = gc.base();
  const uint32_t size = gc.CallVirtual(stream, 0x50, {stream});
  if (!size || size > (64u << 20)) return 0;
  gc.CallVirtual(stream, 0x58, {stream, 0});
  gc.CallVirtual(stream, 0x14, {stream, 0, 0});
  const uint32_t buffer = gc.Call(sub_82853370, {0x8000});
  std::vector<uint8_t> bytes;
  bytes.reserve(size);
  while (bytes.size() < size) {
    const uint32_t want = std::min<uint32_t>(0x8000, size - uint32_t(bytes.size()));
    const uint32_t got = gc.CallVirtual(stream, 0x30, {stream, buffer, want});
    if (got != want) break;
    bytes.insert(bytes.end(), base + buffer, base + buffer + got);
  }
  gc.Call(sub_823E7A60, {buffer});
  if (bytes.size() != size) return 0;
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  f.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
  return f ? size : 0;
}

void Poll(Guest& gc) {
  uint8_t* base = gc.base();
  if (fm4::paint::DebugSwapHolding()) return;  // the paint-swap test still watches this car's textures
  const uint32_t res = Load32(base, g.handle + 0x1C);
  if (res) {
    const uint32_t st = Load32(base, res + 0x24) << 8 | (Load32(base, res + 0x28) & 0xFF);
    if (st != g.last_res_state) {
      REXLOG_DEBUG("[thumbs] car {}: resource state {}/{}", g.job.car_id, st >> 8, st & 0xFF);
      g.last_res_state = st;
    }
  }
  const uint32_t copy = gc.Alloc(0x20);
  const uint32_t vec = gc.Alloc(0x10);
  gc.Call(sub_824F1D78, {copy, g.handle});
  const uint32_t done = gc.Call(sub_823DEC08, {copy, vec}) & 0xFF;  // releases the copy
  const uint32_t begin = Load32(base, vec), end = Load32(base, vec + 4);
  if (!done || begin == end) {
    if (begin) gc.Call(sub_823E7A60, {begin});
    if (Clock::now() - g.t0 > kRenderTimeout) Finish(gc, "timeout", 0, "");
    return;
  }
  std::string guest_path = GuestStdString(base, begin + 4);
  const uint32_t stream = Load32(base, begin);
  uint32_t bytes = 0;
  if (stream) {
    std::error_code ec;
    fs::create_directories(g.out_dir, ec);
    bytes = SaveStream(gc, stream, g.out_dir / fmt::format("Thumbnail_{}.xdc", g.job.car_id));
  }
  for (uint32_t e = begin; e + kResultSize <= end; e += kResultSize) gc.Call(sub_823B9928, {e});
  gc.Call(sub_823E7A60, {begin});
  Finish(gc, bytes ? "ok" : "write-failed", bytes, guest_path);
}

void Step(Guest& gc) {
  switch (g.state) {
    case State::kInit: {
      g.jobs = ParseJobs(REXCVAR_GET(fm4_debug_render_thumbnails));
      if (g.jobs.empty()) {
        g.state = State::kOff;
        return;
      }
      const std::string root = REXCVAR_GET(user_data_root);
      if (!IsTestUserRoot(root)) {
        REXLOG_WARN("[thumbs] fm4_debug_render_thumbnails refused: user_data_root '{}' is not "
                    "data/user-test", root);
        g.state = State::kOff;
        return;
      }
      const std::string out = REXCVAR_GET(fm4_debug_render_thumbnails_out);
      g.out_dir = out.empty() ? fs::path(root) / "thumbnail_renders" : fs::path(out);
      REXLOG_INFO("[thumbs] main menu up: {} car(s) to render into {} in {} s", g.jobs.size(),
                  fm4::PathText(g.out_dir), kSettle.count());
      g.t0 = Clock::now();
      g.state = State::kSettle;
      return;
    }
    case State::kSettle:
      if (Clock::now() - g.t0 >= kSettle) g.state = State::kNext;
      return;
    case State::kNext:
      StartNext(gc);
      return;
    case State::kPoll:
      Poll(gc);
      return;
    case State::kOff:
    case State::kDone:
      return;
  }
}

}  // namespace

namespace {

// Thumbnail cameras: CCarThumbnailManager keeps ThumbnailCamSettings.xml in a map at +0x54, rebuilt
// on every (re)load by sub_823DA438 (the manager tick sub_823DEC00 -> sub_823DD6B0 reads the file):
// key {+0 s32 ordinal (-1 = default, else a car id), +4 u16 width, +6 u16 height} passed as one
// 64-bit register; value 0x30 bytes {+0 pos xyz, +0x10 face xyz, +0x20 fov, +0x24 roll} (parser
// sub_823B3368). A render looks up its car id first, then -1.
struct Cam {
  float pos[3], face[3], fov, roll;
};
// The disc's defaults (media\ThumbnailCamSettings.xml, ordinal -1).
constexpr Cam kMainCam{{5.688348f, 0.453666f, 6.860570f}, {-0.655824f, 0.055769f, -0.752851f},
                       14.285896f, 0.0f};
constexpr Cam kSideCam{{14.959676f, 0.410614f, 1.016647f}, {-0.993729f, 0.087094f, -0.070119f},
                       16.383614f, -0.217202f};

// The camera moved back k times from its aim point (where its line passes the car's vertical axis),
// at the same height, with the aim raised k times: the car shrinks by 1/k and its wheels keep their
// image row. FM4's own long-car entries are the same move (car 1346: k ~1.23, aim 0.95 -> 1.20 m).
Cam PullBack(const Cam& c, float k) {
  const float dx = c.face[0], dy = c.face[1], dz = c.face[2];
  const float t = -(c.pos[0] * dx + c.pos[2] * dz) / (dx * dx + dz * dz);
  const float ax = c.pos[0] + t * dx, ay = c.pos[1] + t * dy, az = c.pos[2] + t * dz;
  Cam o = c;
  o.pos[0] = ax + k * (c.pos[0] - ax);
  o.pos[2] = az + k * (c.pos[2] - az);
  const float fx = ax - o.pos[0], fy = ay * k - o.pos[1], fz = az - o.pos[2];
  const float n = std::sqrt(fx * fx + fy * fy + fz * fz);
  o.face[0] = fx / n;
  o.face[1] = fy / n;
  o.face[2] = fz / n;
  return o;
}

struct CamOverride {
  int32_t car_id;
  uint16_t width, height;
  Cam cam;
};

std::vector<CamOverride> ParseCams(const std::string& text) {
  std::vector<CamOverride> out;
  size_t pos = 0;
  while (pos < text.size()) {
    size_t end = text.find_first_of(",; ", pos);
    if (end == std::string::npos) end = text.size();
    const std::string token = text.substr(pos, end - pos);
    pos = end + 1;
    if (token.empty()) continue;
    float k = 1.0f, ks = 1.0f;
    int id = 0;
    const int n = std::sscanf(token.c_str(), "%d:%f:%f", &id, &k, &ks);
    if (n < 2 || id <= 0 || k < 0.5f || k > 3.0f || ks < 0.5f || ks > 3.0f) {
      REXLOG_WARN("[thumbs] ignoring '{}' in fm4_debug_thumbnail_cams", token);
      continue;
    }
    if (k != 1.0f) out.push_back({id, 608, 288, PullBack(kMainCam, k)});
    if (n == 3 && ks != 1.0f) out.push_back({id, 288, 160, PullBack(kSideCam, ks)});
  }
  return out;
}

void StoreF(uint8_t* base, uint32_t a, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  Store32(base, a, v);
}

}  // namespace

// CCarThumbnailManager: (re)load of ThumbnailCamSettings.xml; the per-car overrides go in after it.
REX_HOOK_RAW(sub_823DA438) {
  const uint32_t manager = ctx.r3.u32;
  __imp__sub_823DA438(ctx, base);
  const std::string text = REXCVAR_GET(fm4_debug_thumbnail_cams);
  if (text.empty()) return;
  static std::string parsed_text;
  static std::vector<CamOverride> cams;
  if (text != parsed_text) {
    cams = ParseCams(text);
    parsed_text = text;
    for (const CamOverride& o : cams) {
      REXLOG_INFO("[thumbs] camera for car {} {}x{}: pos ({:.3f}, {:.3f}, {:.3f}) face ({:.4f}, "
                  "{:.4f}, {:.4f}) fov {:.3f}", o.car_id, o.width, o.height, o.cam.pos[0],
                  o.cam.pos[1], o.cam.pos[2], o.cam.face[0], o.cam.face[1], o.cam.face[2],
                  o.cam.fov);
    }
  }
  Guest gc(ctx, base);
  for (const CamOverride& o : cams) {
    const uint32_t value = gc.Alloc(0x30);
    for (int i = 0; i < 3; ++i) {
      StoreF(base, value + 4 * i, o.cam.pos[i]);
      StoreF(base, value + 0x10 + 4 * i, o.cam.face[i]);
    }
    StoreF(base, value + 0x20, o.cam.fov);
    StoreF(base, value + 0x24, o.cam.roll);
    const uint64_t key = uint64_t(uint32_t(o.car_id)) << 32 | uint64_t(o.width) << 16 | o.height;
    gc.Call(sub_823D7908, {manager + 0x54, key, value, 0});
  }
}

// ForzaUI::CMainMenu per-frame input: the batch advances one step per frame while the main menu is
// the active screen. While a batch runs the menu gets no input, so the presses a test run uses to
// get past the title screen cannot open a menu item and leave the main menu.
REX_HOOK_RAW(sub_82554410) {
  fm4::benchmark::OnMainMenuInput(base, ctx.r3.u32);  // the unattended benchmark's walk
  fm4::paint::DebugSwapTick(ctx, base);               // fm4_debug_paint_swap_test
#if !FM4EVER_DEV_TOOLS
  // No thumbnail batches in the end-user build: the game's input only.
  fm4::page_jump::CareerHomeInput(ctx, base, __imp__sub_82554410);
  return;
#endif
  if (g.state == State::kInit) {
    Guest gc(ctx, base);
    Step(gc);  // -> kOff (no list / not data\user-test) or kSettle
  }
  if (g.state == State::kOff || g.state == State::kDone) {
    // The game's input, with LB / RB's jump through the menu.
    fm4::page_jump::CareerHomeInput(ctx, base, __imp__sub_82554410);
    return;
  }
  Guest gc(ctx, base);
  Step(gc);
}
