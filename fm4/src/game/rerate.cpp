// The one-off re-rate of every owned car at profile load (cheaper, resumable and shown);
// see rerate.h and -16.8.
//
// FM4's own load-time re-rate (default.xex 0.0.4.8): the profile load (sub_82616918, 0x82616E94) calls sub_824236F0
// with the garage (r3; +0 the profile, +4 the std::string "<prefix>Career_Garage"). It selects `SELECT ID FROM %s WHERE
// PerformanceIndex <> MirroredPerformanceIndex AND IsCarInstalled(%s.CarId)` (sub_823F2C60), loads each car
// (sub_82423088) and rates it with sub_82412B38, the function an upgrade, a tune and Upgrade Car use, whose `UPDATE
// ... SET ClassID, PerformanceIndex, the five ratings, ..., MirroredPerformanceIndex = ... WHERE Id` writes the row; it
// returns 1 when the query had rows, and the caller then saves the profile (sub_8242CDB8(profile): the database save
// sub_8242CBA8, which returns 1 when it saved, and the content package's commit; only while the profile's saving byte
// +0x1A is set). Turn 10 used it for the title update's CarPIOverrides (sub_8240FA88 adds the column and copies
// PerformanceIndex into it for the other cars).
// The car load already rates the car: sub_82423088 -> sub_82422390 -> sub_8241C8C0, which ends with an unconditional
// call of sub_82412B38 (return address 0x8241CBCC; nothing after it reads its result); the pass's own call (0x824237D8)
// then rates the same car again once the load is complete, and its UPDATE is the row the game leaves.
//
// Once per profile FM4ever makes that pass take every installed car:
// MirroredPerformanceIndex = -1 on them just before it, so the game rates them all
// again on Turn 10's tyres and writes each row as it always does (Mirrored included).
//   - cheaper: inside the pass the car load's own rating is skipped (each car rated once, by the pass's call, whose row
//     is the game's) and two scanning statements of every rating get an index for the pass (CreateIndexes); the
//     garage rows come out identical in every column (fm4_debug_rerate_compare);
//   - resumable: the cars go to the game's pass in chunks in garage Id order, and every ~15 s of work the profile is
//     saved through the game's own save (sub_8242CDB8, as the caller does after the pass) and the point is noted in
//     FM4ever-ratings.txt with the save file's size and hash; a start after a quit carries on from there while the
//     save file is still that one. The last save is the pass's own too, and "done" is written after it (the caller's
//     save is then left out: r3 = 0);
//   - shown: GetProgress for the storage screen's percentage, over the screen's whole profile load on every start
//     (the patch list, each patch merged, the profile's read, this pass when due; rerate_math.h ScreenState and
//     WorkModel), from observe-only hooks on the profile load (sub_82616918) and the merge's per-patch check
//     (sub_823ED5E0).
// FM4ever writes nothing of its own into the save: the -1 only selects the cars, and the game's UPDATE replaces it.
// The pass waits until the profile can be saved (+0x1A), so a re-rate that would not be kept is not marked done.
// Ports trimmed into R1 after the first pass (kTrimmedCars) get one more, smaller pass of their own: the same
// machinery on their owned copies only, marked by its own line (kTrimDone), once their trimmed packs are installed.
#include "game/rerate.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <initializer_list>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>

#include "app/dev_tools.h"
#include "app/rerate_percent.h"
#include "game/guest_call.h"
#include "game/rerate_math.h"
#include "game/sql_probe.h"

FM4_DEV_CVAR_BOOL(fm4_debug_rerate_force, false, "FM4",
                  "Debug: re-rate every owned car at every profile load (the one-off re-rate) without "
                  "marking the profile done (nor its progress), and log each car whose rating changes")
    .debug_only();
FM4_DEV_CVAR_BOOL(fm4_debug_rerate_in_autorun, false, "FM4",
                  "Debug: let the one-off re-rate run in a benchmark autorun too (the autorun puts the save back "
                  "afterwards; with fm4_debug_benchmark_keep a test can keep it)")
    .debug_only();
FM4_DEV_CVAR_BOOL(fm4_debug_rerate_timing, false, "FM4",
                  "Debug: log what the one-off re-rate's time goes to (the car loads, the ratings, the physics "
                  "load, the lap simulation, the statements, each car's time) and its percentage every 0.5 s")
    .debug_only();
FM4_DEV_CVAR_BOOL(fm4_debug_rerate_twice, false, "FM4",
                  "Debug: the one-off re-rate as FM4's own pass does it - each car rated twice (the car load's "
                  "rating, then the pass's own), no indexes - for before / after comparisons")
    .debug_only();
FM4_DEV_CVAR_BOOL(fm4_debug_rerate_compare, false, "FM4",
                  "Debug, with fm4_debug_rerate_force: after the pass the garage's rows are put back as they "
                  "were and the pass runs again the game's way (each car rated twice, no indexes); the log says "
                  "how many rows of the two results differ, and in which columns")
    .debug_only();
FM4_DEV_CVAR_BOOL(fm4_debug_storage_percent_pass_only, false, "FM4",
                  "Debug: the storage screen's percentage only in a load that runs the one-off "
                  "re-rate (every start)")
    .debug_only();
FM4_DEV_CVAR_INT32(fm4_debug_rerate_save_every_s, 0, "FM4",
                   "Test: the one-off re-rate saves the profile every this many seconds of work (0 = the "
                   "built-in 15)");
FM4_DEV_CVAR_INT32(fm4_debug_rerate_quit_after, 0, "FM4",
                   "Test: the game ends at once (as a crash or a power cut would) after the one-off "
                   "re-rate's first progress save with at least this many cars done; 0 = off");
REXCVAR_DECLARE(bool, fm4_benchmark_autorun);
REX_EXTERN(__imp__sub_824236F0);  // profile load: re-rate the garage's cars whose PI <> MirroredPerformanceIndex
REX_EXTERN(__imp__sub_823ED5E0);  // the patch merge's check of each patch (the storage screen's progress)
REX_EXTERN(__imp__sub_82616918);  // the profile load (the storage screen)

namespace fm4::rerate {
namespace {

namespace fs = std::filesystem;
using fm4::guest::Load32;
using fm4::guest::Store32;
using Clock = std::chrono::steady_clock;

constexpr uint32_t kProfileDatabase = 0x82DC44B4;  // the profile database connection (as garage.cpp)
constexpr uint32_t kRatingInLoad = 0x8241CBCC;     // sub_8241C8C0's call of sub_82412B38 (the car load's rating)
constexpr uint32_t kRatingInPass = 0x824237D8;     // sub_824236F0's call of sub_82412B38 (the pass's own rating)
constexpr uint32_t kProfileSave = 0x8242CDB8;      // the profile's save after the pass (r3 = the profile)
constexpr char kRatingsFile[] = "FM4ever-ratings.txt";
constexpr char kRerateDone[] = "rerated-after-tire-grip-fix";
// Ports whose physics were trimmed into R1 after that pass, by car id: the FM3 2007 Peugeot 908 (630,
// pack rev 4) and the 2009 Audi Forza Ultimate R15 TDI (1312, rev 3). Their older packs stored the dealer card capped
// at R1's top while the game rated an owned copy X; owned copies are re-rated once more with the trimmed pack, marked
// by kTrimDone. That waits while an older pack is installed (its card is exactly R1's top, CarClasses 9's
// MaxPerformanceIndex, where nothing but the cap put a card) or an owned copy's pack is not installed at all.
constexpr char kTrimDone[] = "rerated-after-port-trims-1";
constexpr char kTrimmedCars[] = "630, 1312";
constexpr int32_t kTrimmedCarCount = 2;
constexpr double kSaveEveryMs = 15000.0;  // a profile save inside the pass after at least this much work
constexpr double kChunkMs = 1500.0;       // the cars given to the game's pass at a time: about this much work

std::mutex g_mutex;
fs::path g_profile;  // the signed-in profile's folder (SetProfileFolder), under g_mutex

// The percentage's state (rerate_math.h ScreenState and WorkModel), under g_progress_mutex; set by the game thread,
// read by the screen's drawing.
std::mutex g_progress_mutex;
WorkModel g_model;            // the pass's
bool g_active = false;        // the storage screen of a profile load is up (its first patch seen, or the pass)
ScreenState g_screen;         // its stages (times filled in when read)
Clock::time_point g_t0, g_last, g_last_event, g_save_start, g_last_patch_start, g_merge_end, g_pass_start;
bool g_last_patch_seen = false;
double g_shown = 0.0;         // the share shown last (it never goes back)
std::atomic<int32_t> g_done{0};
// The stages' times for the log (fm4_debug_rerate_timing and the screen's end line).
double g_first_patch_ms = 0.0, g_slowest_patch_ms = 0.0;
int32_t g_slowest_patch = -1;
int32_t g_next_patch = 0, g_patches_out_of_order = 0;  // each patch's index as it comes: 0, 1, 2 ... in order

// This thread is inside FM4ever's re-rate pass (the hook below).
thread_local bool t_pass = false;
thread_local int32_t t_skipped = 0, t_rated_in_load = 0, t_rated_in_pass = 0;
thread_local bool t_twice = false;  // the game's way (fm4_debug_rerate_twice, fm4_debug_rerate_compare's second pass)

// ---- fm4_debug_rerate_timing ----
struct Timing {
  static constexpr int kMaxDepth = 32;
  std::array<double, size_t(Stage::kCount)> ms{};
  std::array<uint64_t, size_t(Stage::kCount)> count{};
  std::array<double, size_t(Stage::kCount)> sql_in{};  // statements' time by the stage around them
  std::array<Stage, kMaxDepth> stack{};
  int depth = 0;
  Clock::time_point mark;
};
thread_local bool t_timing = false;
thread_local Timing t_clock;
thread_local std::vector<double> t_car_ms;  // each car's time (from the previous car's rating to its own)
thread_local Clock::time_point t_car_mark;

double MsSince(Clock::time_point& mark) {
  const Clock::time_point now = Clock::now();
  const double ms = std::chrono::duration<double, std::milli>(now - mark).count();
  mark = now;
  return ms;
}

const char* StageName(Stage s) {
  switch (s) {
    case Stage::kPass: return "the car loads and the loop";
    case Stage::kRatingInLoad: return "the car load's rating";
    case Stage::kRatingPass: return "the pass's own rating";
    case Stage::kRatingOther: return "other ratings";
    case Stage::kPhysics: return "physics loads";
    case Stage::kFigures: return "figures";
    case Stage::kLapSim: return "lap simulations";
    case Stage::kSql: return "statements";
    default: return "?";
  }
}

// Guest calls from the hook with registers of their own, on the stack below the hooked call's (garage.cpp's Guest).
class RerateGuest {
 public:
  RerateGuest(PPCContext& parent, uint8_t* base) : base_(base) {
    ctx_.r13 = parent.r13;
    ctx_.fpscr = parent.fpscr;
    slot_ = ((parent.r1.u32 - 0x200) & ~0xFu) - 0x10;
    ctx_.r1.u32 = slot_ - 0x400;
  }
  ~RerateGuest() {
    for (uint32_t block : heap_) rex::system::kernel_state()->memory()->SystemHeapFree(block);
  }
  uint32_t Call(PPCFunc* fn, std::initializer_list<uint32_t> args) {
    PPCRegister* regs[] = {&ctx_.r3, &ctx_.r4, &ctx_.r5, &ctx_.r6};
    size_t i = 0;
    for (uint32_t a : args) regs[i++]->u64 = a;
    const uint32_t r1 = ctx_.r1.u32;
    fm4::guest::ThreadRegisters keep(ctx_);  // the hook's own registers left as they were
    fn(ctx_, base_);
    ctx_.r1.u32 = r1;
    return ctx_.r3.u32;
  }
  uint32_t CallVirtual(uint32_t object, uint32_t offset, std::initializer_list<uint32_t> args) {
    const uint32_t fn = Load32(base_, Load32(base_, object) + offset);
    return Call(rex::runtime::ResolveIndirectFunction(fn), args);
  }
  // Prepares and runs a statement on the profile database (vtable +0x18; an UPDATE runs on prepare); 0 = failed.
  uint32_t Prepare(std::string_view sql) {
    const uint32_t db = Load32(base_, kProfileDatabase);
    const uint32_t block = rex::system::kernel_state()->memory()->SystemHeapAlloc(uint32_t(sql.size() + 1));
    if (!db || !block) return 0;
    heap_.push_back(block);
    std::memcpy(base_ + block, sql.data(), sql.size());
    base_[block + sql.size()] = 0;
    Store32(base_, slot_, 0);
    CallVirtual(db, 0x18, {slot_, db, block});
    return Load32(base_, slot_);
  }
  bool Exec(std::string_view sql) {
    const uint32_t statement = Prepare(sql);
    if (!statement) {
      REXLOG_WARN("[ratings] SQL failed: {}", sql.substr(0, 160));
      return false;
    }
    CallVirtual(statement, 0x8, {statement});
    return true;
  }
  // The first column of the first row as an integer (+0x48), -1 when the statement fails. (Only statements that
  // always give a row: COUNT(), COALESCE of a subquery.)
  int64_t Int(std::string_view sql) {
    const uint32_t statement = Prepare(sql);
    if (!statement) {
      REXLOG_WARN("[ratings] SQL failed: {}", sql.substr(0, 160));
      return -1;
    }
    const int32_t value = int32_t(CallVirtual(statement, 0x48, {statement, 0, 0, 0}));
    CallVirtual(statement, 0x8, {statement});
    return value;
  }
  // The first column of the first row as text (+0x38 gives a std::string), "" when the statement fails.
  std::string Text(std::string_view sql) {
    const uint32_t statement = Prepare(sql);
    if (!statement) return {};
    const uint32_t s = CallVirtual(statement, 0x38, {statement, 0, 0, 0});
    std::string text;
    if (s >= 0x00100000u && s < 0xE0000000u) {
      const uint32_t size = Load32(base_, s + 0x10);
      const uint32_t data = Load32(base_, s + 0x14) >= 16 ? Load32(base_, s) : s;
      if (size <= 0x10000 && data >= 0x00100000u && data < 0xE0000000u) {
        text.assign(reinterpret_cast<const char*>(base_ + data), size);
      }
    }
    CallVirtual(statement, 0x8, {statement});
    return text;
  }

 private:
  PPCContext ctx_{};
  uint8_t* base_;
  uint32_t slot_ = 0;
  std::vector<uint32_t> heap_;
};

std::string ReadRatingsFile(const fs::path& folder) {
  std::ifstream in(folder / kRatingsFile, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

PassKind Due(const std::string& text, bool force) { return DuePass(text, force, kRerateDone, kTrimDone); }

// Why the trimmed ports' re-rate cannot run yet, or "" when it can: an older pack of one of them is
// installed, or an owned copy's pack is not installed (rated once it is).
std::string TrimWait(RerateGuest& g, const std::string& table) {
  const int64_t old_packs = g.Int(fmt::format(
      "SELECT COUNT() FROM Data_Car WHERE Id IN ({}) AND PerformanceIndex = (SELECT MaxPerformanceIndex FROM CarClasses "
      "WHERE Id = 9)", kTrimmedCars));
  const int64_t not_installed = g.Int(fmt::format(
      "SELECT COUNT() FROM {0} WHERE CarId IN ({1}) AND NOT IsCarInstalled({0}.CarId)", table, kTrimmedCars));
  if (old_packs < 0 || not_installed < 0) return "its check failed";
  if (old_packs > 0) return fmt::format("{} of the trimmed ports' packs are older ones", old_packs);
  if (not_installed > 0) return fmt::format("{} owned copies of them are not installed", not_installed);
  return {};
}

std::string Today() {
  const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm local{};
#if defined(_WIN32)
  localtime_s(&local, &now);
#else
  localtime_r(&now, &local);
#endif
  return fmt::format("{:04}-{:02}-{:02}", local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
}

bool AppendLine(const fs::path& folder, const std::string& line) {
  std::error_code ec;
  fs::create_directories(folder, ec);
  std::ofstream out(folder / kRatingsFile, std::ios::binary | std::ios::app);
  out << line << '\n';
  out.flush();
  return bool(out);
}

// The profile's save file (the database the game saves, <profile folder>\00000001\ForzaProfile\PlayerDatabase): its
// size and FNV-1a 64 (0, 0 when it cannot be read).
struct SaveFile {
  uint64_t bytes = 0, hash = 0;
};
SaveFile ReadSaveFile(const fs::path& folder) {
  std::ifstream in(folder / "00000001" / "ForzaProfile" / "PlayerDatabase", std::ios::binary);
  if (!in) return {};
  SaveFile f;
  f.hash = 0xcbf29ce484222325ull;
  std::vector<char> buffer(1 << 20);
  while (in) {
    in.read(buffer.data(), std::streamsize(buffer.size()));
    const std::streamsize got = in.gcount();
    if (got <= 0) break;
    f.hash = Fnv1a(buffer.data(), size_t(got), f.hash);
    f.bytes += uint64_t(got);
  }
  return f;
}

// A std::string of the guest (MSVC's layout: inline at +0 while the capacity is under 16, else a pointer; the length
// at +0x10, the capacity at +0x14).
std::string GuestString(const uint8_t* base, uint32_t s) {
  const uint32_t size = Load32(base, s + 0x10);
  const uint32_t data = Load32(base, s + 0x14) >= 16 ? Load32(base, s) : s;
  if (size > 256 || data < 0x10000u || data >= 0xA0000000u) return {};
  return std::string(reinterpret_cast<const char*>(base + data), size);
}

// Two statements of every car's rating scan a whole game table: `SELECT GameFrictionScaleBraking FROM
// List_UpgradeBrakes WHERE Ordinal=%d AND IsStock=%d` (sub_82412B38 at 0x82412BF4; 2,405 rows with every pack, 3.1 ms
// a car on the reporter's profile, the game's single-column indexes on the table notwithstanding) and `SELECT * FROM
// Combo_Colors WHERE Ordinal = %d AND Sequence = %d` (2.8 ms). For the pass only, an index on exactly those columns
// (dropped after it, so the database is the game's again). The rows a query returns are the same with it, in the
// same order: the matches of an index on (a, b) come in rowid order for equal keys, as a table scan or a
// single-column index gives them.
constexpr const char* kIndexes[][2] = {
    {"fm4ever_rerate_brakes", "List_UpgradeBrakes (Ordinal, IsStock)"},
    {"fm4ever_rerate_colours", "Combo_Colors (Ordinal, Sequence)"},
};

bool CreateIndexes(RerateGuest& g) {
  bool ok = true;
  for (const auto& index : kIndexes) {
    ok = g.Exec(fmt::format("CREATE INDEX IF NOT EXISTS {} ON {}", index[0], index[1])) && ok;
  }
  return ok;
}

void DropIndexes(RerateGuest& g) {
  for (const auto& index : kIndexes) g.Exec(fmt::format("DROP INDEX IF EXISTS {}", index[0]));
}

void StartTiming() {
  t_clock = Timing{};
  t_timing = REXCVAR_GET(fm4_debug_rerate_timing);
  if (!t_timing) return;
  t_clock.stack[0] = Stage::kPass;
  t_clock.depth = 1;
  t_clock.mark = Clock::now();
  t_car_ms.clear();
  t_car_mark = t_clock.mark;
}

void LogTiming(int64_t cars) {
  if (!t_timing) return;
  t_clock.ms[size_t(t_clock.stack[0])] += MsSince(t_clock.mark);
  t_timing = false;
  double total = 0.0;
  for (double ms : t_clock.ms) total += ms;
  std::string parts;
  for (size_t s = 0; s < size_t(Stage::kCount); ++s) {
    if (t_clock.ms[s] <= 0.0 && !t_clock.count[s]) continue;
    parts += fmt::format("{}{} {:.0f} ms ({} x)", parts.empty() ? "" : ", ", StageName(Stage(s)), t_clock.ms[s],
                         t_clock.count[s]);
  }
  REXLOG_INFO("[ratings] timing: {:.0f} ms, {:.1f} ms a car: {}", total, cars > 0 ? total / double(cars) : 0.0, parts);
  REXLOG_INFO("[ratings] timing: statements by where they ran: car loads and the loop {:.0f} ms, the car load's "
              "rating {:.0f} ms, the pass's rating {:.0f} ms, physics loads {:.0f} ms, figures {:.0f} ms; the car "
              "load's rating called {} times ({} skipped), the pass's {} times",
              t_clock.sql_in[size_t(Stage::kPass)], t_clock.sql_in[size_t(Stage::kRatingInLoad)],
              t_clock.sql_in[size_t(Stage::kRatingPass)], t_clock.sql_in[size_t(Stage::kPhysics)],
              t_clock.sql_in[size_t(Stage::kFigures)] + t_clock.sql_in[size_t(Stage::kLapSim)], t_rated_in_load,
              t_skipped, t_rated_in_pass);
  if (!t_car_ms.empty()) {
    std::vector<double> sorted = t_car_ms;
    std::sort(sorted.begin(), sorted.end());
    auto at = [&](double q) { return sorted[std::min(sorted.size() - 1, size_t(q * double(sorted.size() - 1) + 0.5))]; };
    double first_half = 0.0, all = 0.0;
    for (size_t i = 0; i < t_car_ms.size(); ++i) {
      all += t_car_ms[i];
      if (i < t_car_ms.size() / 2) first_half += t_car_ms[i];
    }
    REXLOG_INFO("[ratings] timing: a car {:.1f} / {:.1f} / {:.1f} / {:.1f} / {:.1f} ms (least, median, 90 %, 99 %, "
                "most), the first one {:.1f} ms; the first half of the cars took {:.0f} % of the time",
                sorted.front(), at(0.5), at(0.9), at(0.99), sorted.back(), t_car_ms.front(),
                all > 0.0 ? 100.0 * first_half / all : 0.0);
  }
}

double MsBetween(Clock::time_point a, Clock::time_point b) {
  return std::chrono::duration<double, std::milli>(b - a).count();
}

// The screen's state as of now (under g_progress_mutex): its times since its start, the pass's model.
ScreenState ScreenNowLocked(Clock::time_point now) {
  ScreenState s = g_screen;
  s.now_ms = MsBetween(g_t0, now);
  // The last patch's merge has no end of its own to see: taken as one patch's time after it began.
  if (s.merge_end_ms < 0.0 && g_last_patch_seen && s.patches_done > 0 && s.first_patch_ms >= 0.0) {
    const double patch_ms = (MsBetween(g_t0, g_last_patch_start) - s.first_patch_ms) / double(s.patches_done);
    const double end = MsBetween(g_t0, g_last_patch_start) + patch_ms;
    if (s.now_ms >= end) {
      s.merge_end_ms = end;
      s.patches_done = s.patches;
    }
  }
  s.pass = g_model;
  s.pass.done = std::min(g_done.load(std::memory_order_relaxed), g_model.total);
  if (s.pass.in_save) s.pass.save_elapsed_ms = MsBetween(g_save_start, now);
  return s;
}

double ShownLocked() {
  const Clock::time_point now = Clock::now();
  const ScreenState s = ScreenNowLocked(now);
  g_shown = Advance(g_shown, s.now_ms, MsBetween(g_last, now), RemainingMs(s));
  g_last = now;
  return g_shown;
}

// The percentage every 0.5 s while the screen is up (fm4_debug_rerate_timing): the proof that it moves steadily.
class Timeline {
 public:
  void Start() {
    if (!REXCVAR_GET(fm4_debug_rerate_timing) || thread_.joinable()) return;
    start_ = Clock::now();
    stop_ = false;
    thread_ = std::thread([this] {
      std::unique_lock lock(mutex_);
      double worst = 0.0, last_change = 0.0;
      int last = -1;
      while (!stop_) {
        const Progress p = GetProgress();
        const double t = std::chrono::duration<double>(Clock::now() - start_).count();
        const int percent = int(p.fraction * 100.0);
        if (percent != last) {
          worst = std::max(worst, t - last_change);
          last_change = t;
          last = percent;
        }
        REXLOG_INFO("[ratings] progress {:5.1f} s: {:2}% ({}; {} of {} cars{})", t, percent, p.stage, p.done, p.total,
                    p.saving ? ", saving" : "");
        cv_.wait_for(lock, std::chrono::milliseconds(500), [this] { return stop_; });
      }
      const double t = std::chrono::duration<double>(Clock::now() - start_).count();
      worst = std::max(worst, t - last_change);
      REXLOG_INFO("[ratings] progress: {:.1f} s in all, the number unchanged for at most {:.1f} s", t, worst);
    });
  }
  void Stop() {
    if (!thread_.joinable()) return;
    {
      std::lock_guard lock(mutex_);
      stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
  }
  ~Timeline() { Stop(); }

 private:
  std::thread thread_;
  std::mutex mutex_;
  std::condition_variable cv_;
  bool stop_ = false;
  Clock::time_point start_;
};
Timeline g_timeline;

// Whether the one-off re-rate will run in the load now starting (its done mark, the force switch), and its cars as
// FM4ever-ratings.txt last knew them (a progress line's total), for the screen's first estimate.
void PassDue(bool* due, int32_t* cars) {
  fs::path folder;
  {
    std::lock_guard lock(g_mutex);
    folder = g_profile;
  }
  const std::string text = folder.empty() ? std::string() : ReadRatingsFile(folder);
  const bool force = REXCVAR_GET(fm4_debug_rerate_force);
  const PassKind kind = Due(text, force);
  *due = force || (!folder.empty() && kind != PassKind::kNone);
  // The trimmed ports' re-rate: their owned copies at most.
  if (*due && kind == PassKind::kTrimmed) {
    *cars = kTrimmedCarCount;
    return;
  }
  const ResumePoint point = LastResumePoint(text);
  *cars = point.valid ? point.total - point.done : 0;
  // Else from the save's size, which the screen knows long before the cars are counted: the file starts "cmss" and
  // the sealed database's length (big-endian), about 630 bytes a car (the reporter's 417 cars: 263,172 bytes; the test
  // profile's 5 cars: 5,300).
  if (*cars == 0 && *due && !folder.empty()) {
    std::ifstream in(folder / "00000001" / "ForzaProfile" / "PlayerDatabase", std::ios::binary);
    uint8_t head[8] = {};
    if (in.read(reinterpret_cast<char*>(head), 8) && std::memcmp(head, "cmss", 4) == 0) {
      const uint32_t bytes = uint32_t(head[4]) << 24 | uint32_t(head[5]) << 16 | uint32_t(head[6]) << 8 | head[7];
      *cars = CarsFromSaveBytes(bytes);
    }
  }
}

// The storage screen begins (under g_progress_mutex): its first patch, or the pass when no merge came first.
void BeginScreenLocked(Clock::time_point now) {
  g_active = true;
  g_t0 = g_last = g_last_event = now;
  g_shown = 0.0;
  g_screen = ScreenState{};
  g_model = WorkModel{};
  g_last_patch_seen = false;
  g_first_patch_ms = g_slowest_patch_ms = 0.0;
  g_slowest_patch = -1;
  g_next_patch = g_patches_out_of_order = 0;
  g_done.store(0, std::memory_order_relaxed);
  PassDue(&g_screen.pass_due, &g_screen.cars_guess);
}

void StartScreenShow() {
  fm4::rerate_percent::Show();  // the percentage in the storage screen's ring
  g_timeline.Start();
}

// The screen's end (the load's next scene): its stages' times in the log.
void EndScreen(const char* why) {
  ScreenState s;
  double pass_end_ms = -1.0, shown = 0.0;
  {
    std::lock_guard lock(g_progress_mutex);
    if (!g_active) return;
    s = ScreenNowLocked(Clock::now());
    shown = g_shown;
    pass_end_ms = g_screen.pass_ended ? MsBetween(g_t0, g_last_event) : -1.0;
    g_active = false;
  }
  g_timeline.Stop();
  const double pre_ms = s.first_patch_ms;
  const double merge_ms = s.merge_end_ms >= 0.0 && pre_ms >= 0.0 ? s.merge_end_ms - pre_ms : -1.0;
  const double rest_ms =
      s.merge_end_ms >= 0.0 ? (s.pass_started ? s.pass_start_ms : s.now_ms) - s.merge_end_ms : -1.0;
  REXLOG_INFO("[ratings] storage screen: {:.2f} s ({}); before the patches {:.2f} s, patches {} ({} out of order) merged in {:.2f} s "
              "({:.1f} ms each; the first {:.0f} ms, the slowest #{} {:.0f} ms), the profile's read {:.2f} s, the "
              "re-rate {}, after it {:.2f} s; {}% shown last",
              s.now_ms / 1000.0, why, pre_ms / 1000.0, s.patches, g_patches_out_of_order, merge_ms / 1000.0,
              s.patches > 0 && merge_ms > 0.0 ? merge_ms / double(s.patches) : 0.0, g_first_patch_ms, g_slowest_patch,
              g_slowest_patch_ms, rest_ms / 1000.0,
              s.pass_started ? fmt::format("{:.2f} s", (pass_end_ms - s.pass_start_ms) / 1000.0)
                             : std::string(s.pass_due ? "due but not run" : "not due"),
              pass_end_ms >= 0.0 ? (s.now_ms - pass_end_ms) / 1000.0 : 0.0, int(shown * 100.0));
}

// The profile saved through the game's own save (what the caller does after the pass); true when it saved.
bool SaveProfile(PPCContext& ctx, uint8_t* base, uint32_t profile) {
  {
    std::lock_guard lock(g_progress_mutex);
    g_model.in_save = true;
    g_save_start = Clock::now();
  }
  RerateGuest g(ctx, base);
  const bool saved = (g.Call(rex::runtime::ResolveIndirectFunction(kProfileSave), {profile}) & 0xFF) != 0;
  std::lock_guard lock(g_progress_mutex);
  g_model.save_ms = std::chrono::duration<double, std::milli>(Clock::now() - g_save_start).count();
  g_model.in_save = false;
  ++g_model.saves_done;
  return saved;
}

}  // namespace

void SetProfileFolder(const fs::path& folder) {
  std::lock_guard lock(g_mutex);
  g_profile = folder;
}

Progress GetProgress() {
  std::lock_guard lock(g_progress_mutex);
  Progress p;
  p.active = g_active && !(REXCVAR_GET(fm4_debug_storage_percent_pass_only) && !g_screen.pass_due);
  if (!p.active) return p;
  p.done = std::min(g_done.load(std::memory_order_relaxed), g_model.total);
  p.total = g_model.total;
  p.saving = g_model.in_save;
  p.stage = g_screen.pass_ended ? "after the re-rate"
            : g_screen.pass_started ? "the re-rate"
            : g_screen.first_patch_ms < 0.0 ? "before the patches"
            : (g_screen.merge_end_ms >= 0.0 || (g_last_patch_seen && g_screen.patches_done + 1 >= g_screen.patches))
                ? "the profile's read"
                : "the patches";
  p.fraction = ShownLocked();
  return p;
}

void OnProfileLoad(bool begin) {
  if (!begin) {
    EndScreen("the profile load's end");
    return;
  }
  {
    std::lock_guard lock(g_progress_mutex);
    BeginScreenLocked(Clock::now());
  }
  StartScreenShow();
}

void OnPatch(int32_t index, int32_t count) {
  const Clock::time_point now = Clock::now();
  bool begun = false;
  {
    std::lock_guard lock(g_progress_mutex);
    if (!g_active) {
      BeginScreenLocked(now);
      begun = true;
    }
    if (index == 0 || g_screen.first_patch_ms < 0.0) {
      g_screen.first_patch_ms = MsBetween(g_t0, now);
    } else {
      const double ms = MsBetween(g_last_event, now);
      if (index == 1) g_first_patch_ms = ms;
      if (ms > g_slowest_patch_ms) {
        g_slowest_patch_ms = ms;
        g_slowest_patch = index - 1;
      }
    }
    if (index != g_next_patch) ++g_patches_out_of_order;
    g_next_patch = index + 1;
    g_screen.patches = count;
    g_screen.patches_done = index;
    g_last_event = now;
    if (index + 1 >= count) {
      g_last_patch_seen = true;
      g_last_patch_start = now;
    }
  }
  if (begun) StartScreenShow();
}

void OnScene() {
  bool end = false;
  {
    std::lock_guard lock(g_progress_mutex);
    end = g_active && !(g_screen.pass_started && !g_screen.pass_ended);
  }
  if (end) EndScreen("its next scene");
}

Stage RatingStage(uint32_t lr) {
  return lr == kRatingInLoad ? Stage::kRatingInLoad : lr == kRatingInPass ? Stage::kRatingPass : Stage::kRatingOther;
}

Scope::Scope(Stage stage) {
  if (!t_timing || t_clock.depth >= Timing::kMaxDepth) return;
  t_clock.ms[size_t(t_clock.stack[t_clock.depth - 1])] += MsSince(t_clock.mark);
  t_clock.stack[t_clock.depth++] = stage;
  ++t_clock.count[size_t(stage)];
  open_ = true;
}

Scope::~Scope() {
  if (!open_ || !t_timing) return;
  const Stage stage = t_clock.stack[t_clock.depth - 1];
  const double ms = MsSince(t_clock.mark);
  t_clock.ms[size_t(stage)] += ms;
  --t_clock.depth;
  if (stage == Stage::kSql && t_clock.depth > 0) t_clock.sql_in[size_t(t_clock.stack[t_clock.depth - 1])] += ms;
}

bool BeforeRating(PPCContext& ctx, uint8_t* base) {
  (void)base;
  if (!t_pass) return false;
  const uint32_t lr = uint32_t(ctx.lr);
  if (lr == kRatingInLoad) {
    // The car load's rating: the pass rates the same car again once the load has finished (the tune and the rest of
    // the car set up), and that later rating's UPDATE is the row the game leaves. So the first is skipped.
    ++t_rated_in_load;
    if (t_twice) return false;
    ++t_skipped;
    return true;
  }
  if (lr == kRatingInPass) ++t_rated_in_pass;
  return false;
}

void AfterRating(uint32_t lr) {
  if (!t_pass || lr != kRatingInPass) return;
  if (t_timing) {
    const Clock::time_point now = Clock::now();
    t_car_ms.push_back(std::chrono::duration<double, std::milli>(now - t_car_mark).count());
    t_car_mark = now;
  }
  g_done.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace fm4::rerate

// FM4's load-time re-rate (above): r3 = the garage -> r3 = 1 when it re-rated and the caller is to save.
REX_HOOK_RAW(sub_824236F0) {
  using namespace fm4::rerate;
  const uint32_t garage = ctx.r3.u32;
  const std::string table = garage ? GuestString(base, garage + 4) : std::string();
  const uint32_t profile = garage ? Load32(base, garage) : 0;
  const bool saving = profile && base[profile + 0x1A] != 0;
  const bool force = REXCVAR_GET(fm4_debug_rerate_force);
  fs::path folder;
  {
    std::lock_guard lock(g_mutex);
    folder = g_profile;
  }
  const std::string ratings_text = folder.empty() ? std::string() : ReadRatingsFile(folder);
  // Which re-rate this load owes: every installed car (the pass), or the trimmed ports' owned copies.
  const PassKind kind = folder.empty() && !force ? PassKind::kNone : Due(ratings_text, force);
  const bool trimmed = kind == PassKind::kTrimmed;
  const bool done = !folder.empty() && kind == PassKind::kNone;
  const bool table_ok = table.ends_with("Career_Garage") &&
                        table.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") ==
                            std::string::npos;
  // A benchmark autorun puts the profile's files back when it ends: a re-rate saved there would
  // be lost while marked done.
  const bool autorun = REXCVAR_GET(fm4_benchmark_autorun) && !REXCVAR_GET(fm4_debug_rerate_in_autorun);
  bool pass = table_ok && saving && (force || (!done && !folder.empty() && !autorun));
  std::string trim_wait;
  int64_t trim_cars = 0;
  if (pass && trimmed) {
    RerateGuest check(ctx, base);
    trim_wait = TrimWait(check, table);
    trim_cars = check.Int(fmt::format("SELECT COUNT() FROM {0} WHERE CarId IN ({1}) AND IsCarInstalled({0}.CarId)",
                                      table, kTrimmedCars));
    if (!trim_wait.empty() || trim_cars < 0) {
      pass = false;
    } else if (trim_cars == 0) {
      // No owned copy to re-rate: done as it is (nothing to save).
      pass = false;
      trim_wait = AppendLine(folder, fmt::format("{} {} 0 cars, 0 changed", kTrimDone, Today()))
                      ? "none owned; marked done in FM4ever-ratings.txt"
                      : "none owned; could not write FM4ever-ratings.txt";
    }
  }
  if (!pass) {
    {
      std::lock_guard lock(g_progress_mutex);
      g_screen.pass_due = false;  // the screen's estimate: no re-rate in this load
    }
    __imp__sub_824236F0(ctx, base);
    if (table_ok) {
      REXLOG_INFO("[ratings] profile load: {}",
                  done ? "every owned car was re-rated once before, the trimmed ports' copies too (FM4ever-ratings.txt); "
                         "the game's own pass only"
                  : folder.empty() ? "the one-off re-rate waits (no profile folder)"
                  : !saving        ? "the one-off re-rate waits (the profile cannot be saved yet: its byte +0x1A is 0)"
                  : autorun        ? "the one-off re-rate waits (a benchmark autorun puts the save back)"
                  : trim_cars == 0 && trim_wait.starts_with("none owned")
                      ? fmt::format("the trimmed ports' re-rate: {}; the game's own pass only", trim_wait)
                      : fmt::format("the trimmed ports' re-rate waits ({}); the game's own pass only",
                                    trim_wait.empty() ? "its count failed" : trim_wait));
    }
    return;
  }
  const bool twice = REXCVAR_GET(fm4_debug_rerate_twice);
  const auto start = Clock::now();
  bool begun = false;
  {
    // A stage of the storage screen (begun at its first patch; here when no merge came first).
    std::lock_guard lock(g_progress_mutex);
    if (!g_active) {
      BeginScreenLocked(start);
      begun = true;
    }
    if (g_screen.merge_end_ms < 0.0 && g_screen.patches > 0) {
      g_screen.merge_end_ms = MsBetween(g_t0, start);
      g_screen.patches_done = g_screen.patches;
    }
    g_screen.pass_due = true;
    g_screen.pass_started = true;
    g_screen.pass_start_ms = MsBetween(g_t0, start);
    g_model = WorkModel{};
    g_model.fixed_interval = REXCVAR_GET(fm4_debug_rerate_save_every_s) > 0;
    g_model.save_every_ms =
        g_model.fixed_interval ? 1000.0 * REXCVAR_GET(fm4_debug_rerate_save_every_s) : kSaveEveryMs;
    // Until the cars are counted: the screen's guess, at this PC's pace.
    g_model.total = g_screen.cars_guess > 0 ? g_screen.cars_guess : kCarsGuess;
    g_last_event = start;
  }
  g_done.store(0, std::memory_order_relaxed);
  if (begun) StartScreenShow();

  RerateGuest g(ctx, base);
  // The trimmed ports' re-rate takes only their owned copies.
  const std::string installed = fmt::format("IsCarInstalled({}.CarId){}", table,
                                            trimmed ? fmt::format(" AND CarId IN ({})", kTrimmedCars) : std::string());
  const int64_t cars = g.Int(fmt::format("SELECT COUNT() FROM {} WHERE {}", table, installed));
  const int64_t game_due =
      g.Int(fmt::format("SELECT COUNT() FROM {} WHERE PerformanceIndex <> MirroredPerformanceIndex AND {}", table,
                        installed));
  const std::string change_log = std::string(table, 0, table.size() - std::strlen("Career_Garage")) + "ChangeTracking";
  const int64_t changes_before = g.Int(fmt::format("SELECT COUNT() FROM {}", change_log));

  // A pass a quit cut short carries on after its last progress save, while the save file is still that one. (The
  // trimmed ports' re-rate is a few cars: it never saves on the way and starts over.)
  const ResumePoint point = force || trimmed ? ResumePoint{} : LastResumePoint(ratings_text);
  bool resume = false;
  std::string resume_note;
  if (point.valid) {
    const SaveFile now = ReadSaveFile(folder);
    resume = now.bytes != 0 && now.bytes == point.bytes && now.hash == point.hash;
    resume_note = resume ? fmt::format("; carried on after garage car {} ({} of {} cars rated and saved before)",
                                       point.after_id, point.done, point.total)
                         : std::string("; a progress note was there but the save file has changed since: from the start");
  }
  const int64_t after_id = resume ? point.after_id : int64_t(INT32_MIN);
  const int64_t done_before =
      resume ? g.Int(fmt::format("SELECT COUNT() FROM {} WHERE {} AND Id <= {}", table, installed, after_id)) : 0;

  g.Exec("DROP TABLE IF EXISTS temp.fm4ever_rerate");
  g.Exec("DROP TABLE IF EXISTS temp.fm4ever_rerate_ids");
  const bool snapshot = g.Exec(fmt::format("CREATE TEMP TABLE fm4ever_rerate AS SELECT * FROM {}", table));
  const bool listed = g.Exec(fmt::format(
      "CREATE TEMP TABLE fm4ever_rerate_ids AS SELECT Id FROM {} WHERE {} AND Id > {} ORDER BY Id", table, installed,
      after_id));
  const int64_t last_id = listed ? g.Int("SELECT COALESCE(MAX(Id), -2147483648) FROM temp.fm4ever_rerate_ids") : -1;
  const bool indexed = !twice && CreateIndexes(g);
  if (REXCVAR_GET(fm4_debug_rerate_timing)) {
    fm4::sql_probe::Report("before the re-rate");
    const uint32_t db = Load32(base, kProfileDatabase);
    REXLOG_INFO("[ratings] timing: the query cache {}; keys with more than one row and differing values: brakes {}, "
                "colours {}, stock brakes {}; the set-up took {:.0f} ms",
                db ? (base[db + 104] ? "on" : "off") : "?",
                g.Int("SELECT COUNT() FROM (SELECT 1 FROM List_UpgradeBrakes GROUP BY Ordinal, IsStock HAVING "
                      "COUNT(DISTINCT GameFrictionScaleBraking) > 1)"),
                g.Int("SELECT COUNT() FROM (SELECT 1 FROM Combo_Colors GROUP BY Ordinal, Sequence HAVING COUNT() > 1)"),
                g.Int("SELECT COUNT() FROM (SELECT 1 FROM List_UpgradeBrakes WHERE IsStock = 1 GROUP BY Ordinal HAVING "
                      "COUNT(DISTINCT GameFrictionScaleBraking) > 1)"),
                std::chrono::duration<double, std::milli>(Clock::now() - start).count());
    // Which cars could have been rated with 0.7.3's extra grip at all (the proposals): a car at the dealer's
    // PI was not (the grip raises every car's PI); one above it may have upgrades or the grip.
    const std::string vs_dealer =
        fmt::format("FROM {} AS g JOIN Data_Car AS d ON d.Id = g.CarId WHERE IsCarInstalled(g.CarId)", table);
    REXLOG_INFO("[ratings] timing: installed cars at the dealer's PI (to a millionth) {}, above it {}, below it {}; "
                "of those above, in a higher class than the dealer's {}",
                g.Int("SELECT COUNT() " + vs_dealer + " AND ABS(g.PerformanceIndex - d.PerformanceIndex) < 0.000001"),
                g.Int("SELECT COUNT() " + vs_dealer + " AND g.PerformanceIndex >= d.PerformanceIndex + 0.000001"),
                g.Int("SELECT COUNT() " + vs_dealer + " AND g.PerformanceIndex <= d.PerformanceIndex - 0.000001"),
                g.Int("SELECT COUNT() " + vs_dealer + " AND g.PerformanceIndex >= d.PerformanceIndex + 0.000001 AND "
                      "g.ClassID > d.ClassID"));
  }
  {
    std::lock_guard lock(g_progress_mutex);
    g_model.total = int32_t(std::max<int64_t>(cars, 0));
    g_model.resumed = int32_t(std::max<int64_t>(done_before, 0));
  }
  g_done.store(int32_t(std::max<int64_t>(done_before, 0)), std::memory_order_relaxed);

  // The cars in chunks of about kChunkMs, each through the game's own pass; a profile save every save_every_ms.
  t_pass = true;
  t_twice = twice;
  t_skipped = t_rated_in_load = t_rated_in_pass = 0;
  StartTiming();
  const auto cars_start = Clock::now();
  auto last_save = cars_start;
  double saves_ms = 0.0;
  int32_t chunks = 0, saves_between = 0;
  bool marked = snapshot && listed;
  bool any = false;
  int64_t prev = after_id;
  const int32_t quit_after = REXCVAR_GET(fm4_debug_rerate_quit_after);
  while (marked && prev < last_id) {
    double car_ms;
    {
      std::lock_guard lock(g_progress_mutex);
      car_ms = g_model.car_ms;
    }
    const int32_t take = chunks == 0 ? 16 : ChunkCars(car_ms, kChunkMs);
    RerateGuest c(ctx, base);
    const int64_t end = c.Int(fmt::format(
        "SELECT COALESCE((SELECT Id FROM temp.fm4ever_rerate_ids WHERE Id > {0} ORDER BY Id LIMIT 1 OFFSET {1}), {2})",
        prev, take - 1, last_id));
    if (end <= prev ||
        !c.Exec(fmt::format("UPDATE {} SET MirroredPerformanceIndex = -1 WHERE Id IN (SELECT Id FROM "
                            "temp.fm4ever_rerate_ids WHERE Id > {} AND Id <= {})",
                            table, prev, end))) {
      marked = false;
      break;
    }
    ctx.r3.u64 = garage;
    __imp__sub_824236F0(ctx, base);
    any = any || (ctx.r3.u32 & 0xFF) != 0;
    prev = end;
    ++chunks;
    const int32_t done_now = g_done.load(std::memory_order_relaxed);
    double interval;
    {
      std::lock_guard lock(g_progress_mutex);
      const int32_t rated = done_now - g_model.resumed;
      const double work_ms = std::chrono::duration<double, std::milli>(Clock::now() - cars_start).count() - saves_ms;
      if (rated > 0) g_model.car_ms = std::max(work_ms / double(rated), 0.1);
      interval = SaveIntervalMs(g_model);
    }
    const double since_save = std::chrono::duration<double, std::milli>(Clock::now() - last_save).count();
    if (prev < last_id && since_save >= interval) {
      const auto save_start = Clock::now();
      const bool saved = SaveProfile(ctx, base, profile);
      last_save = Clock::now();
      saves_ms += std::chrono::duration<double, std::milli>(last_save - save_start).count();
      if (t_timing) t_car_mark = last_save;
      ++saves_between;
      if (saved && !force && !trimmed) {
        const SaveFile file = ReadSaveFile(folder);
        if (file.bytes) {
          AppendLine(folder, ProgressLine(Today().c_str(), prev, done_now, int32_t(cars), file.bytes, file.hash));
          if (quit_after > 0 && done_now >= quit_after) {
            REXLOG_WARN("[ratings] fm4_debug_rerate_quit_after: ending the game now, {} of {} cars rated and saved",
                        done_now, cars);
            if (auto* logger = rex::GetLoggerRaw(rex::log::core())) logger->flush();
            std::_Exit(3);
          }
        }
      }
    }
  }
  t_pass = false;
  t_twice = false;
  const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
  LogTiming(cars - done_before);
  fm4::sql_probe::Report("the re-rate");

  RerateGuest after(ctx, base);
  if (indexed) DropIndexes(after);
  after.Exec("DROP TABLE IF EXISTS temp.fm4ever_rerate_ids");
  const std::string columns[] = {"ClassID", "PerformanceIndex", "SpeedRating", "AccelerationRating", "LaunchRating",
                                 "BrakingRating", "HandlingRating"};
  std::string differs;
  for (const std::string& c : columns) differs += fmt::format("{}g.{} IS NOT s.{}", differs.empty() ? "" : " OR ", c, c);
  const int64_t changed = snapshot ? after.Int(fmt::format(
      "SELECT COUNT() FROM {} AS g JOIN temp.fm4ever_rerate AS s ON g.Id = s.Id WHERE {}", table, differs)) : -1;
  const int64_t rows_differ = snapshot ? after.Int(fmt::format(
      "SELECT COUNT() FROM (SELECT * FROM {} EXCEPT SELECT * FROM temp.fm4ever_rerate)", table)) : -1;
  const int64_t left = after.Int(fmt::format("SELECT COUNT() FROM {} WHERE MirroredPerformanceIndex = -1", table));
  const int64_t changes_after = after.Int(fmt::format("SELECT COUNT() FROM {}", change_log));
  if (snapshot && changed > 0) {
    // Each car whose rating moved (the first 40): old -> new PI (millionths), class and handling (thousandths).
    for (int64_t i = 0; i < changed && i < 40; ++i) {
      const std::string row = fmt::format(
          "FROM {} AS g JOIN temp.fm4ever_rerate AS s ON g.Id = s.Id WHERE {} ORDER BY g.Id LIMIT 1 OFFSET {}", table,
          differs, i);
      REXLOG_INFO("[ratings]   garage car {} (car {}): PI {} -> {} (millionths), class {} -> {}, handling {} -> {}",
                  after.Int("SELECT g.Id " + row), after.Int("SELECT g.CarId " + row),
                  after.Int("SELECT CAST(ROUND(s.PerformanceIndex * 1000000) AS INT) " + row),
                  after.Int("SELECT CAST(ROUND(g.PerformanceIndex * 1000000) AS INT) " + row),
                  after.Int("SELECT s.ClassID " + row), after.Int("SELECT g.ClassID " + row),
                  after.Int("SELECT CAST(ROUND(s.HandlingRating * 1000) AS INT) " + row),
                  after.Int("SELECT CAST(ROUND(g.HandlingRating * 1000) AS INT) " + row));
    }
  }
  if (force && snapshot && REXCVAR_GET(fm4_debug_rerate_compare)) {
    // The same rows rated the game's way: the garage put back as the snapshot holds it, the pass again with every car
    // rated twice and no indexes, and the two results compared in every column (EXCEPT both ways, then per column).
    after.Exec("DROP TABLE IF EXISTS temp.fm4ever_fast");
    after.Exec(fmt::format("CREATE TEMP TABLE fm4ever_fast AS SELECT * FROM {}", table));
    const std::vector<std::string> names = ColumnNames(
        after.Text(fmt::format("SELECT sql FROM sqlite_master WHERE type = 'table' AND name = '{}'", table)));
    std::string sets;
    for (const std::string& c : names) {
      if (c == "Id") continue;
      sets += fmt::format("{}{} = (SELECT s.{} FROM temp.fm4ever_rerate AS s WHERE s.Id = {}.Id)",
                          sets.empty() ? "" : ", ", c, c, table);
    }
    after.Exec("CREATE INDEX IF NOT EXISTS temp.fm4ever_rerate_id ON fm4ever_rerate (Id)");
    const bool restored = !sets.empty() && after.Exec(fmt::format("UPDATE {} SET {} WHERE Id IN (SELECT Id FROM "
                                                                  "temp.fm4ever_rerate)", table, sets));
    const int64_t restore_diff = after.Int(fmt::format(
        "SELECT (SELECT COUNT() FROM (SELECT * FROM {0} EXCEPT SELECT * FROM temp.fm4ever_rerate)) + (SELECT COUNT() "
        "FROM (SELECT * FROM temp.fm4ever_rerate EXCEPT SELECT * FROM {0}))", table));
    after.Exec(fmt::format("UPDATE {} SET MirroredPerformanceIndex = -1 WHERE {}", table, installed));
    t_pass = true;
    t_twice = true;
    t_skipped = t_rated_in_load = t_rated_in_pass = 0;
    StartTiming();
    const auto again = Clock::now();
    ctx.r3.u64 = garage;
    __imp__sub_824236F0(ctx, base);
    const double game_seconds = std::chrono::duration<double>(Clock::now() - again).count();
    t_pass = false;
    t_twice = false;
    LogTiming(cars);
    fm4::sql_probe::Report("the re-rate, the game's way");
    RerateGuest check(ctx, base);
    const int64_t fast_not_game = check.Int(fmt::format(
        "SELECT COUNT() FROM (SELECT * FROM temp.fm4ever_fast EXCEPT SELECT * FROM {})", table));
    const int64_t game_not_fast = check.Int(fmt::format(
        "SELECT COUNT() FROM (SELECT * FROM {} EXCEPT SELECT * FROM temp.fm4ever_fast)", table));
    REXLOG_INFO("[ratings] compare: {} columns put back ({}; {} rows then differ from the snapshot); the game's way "
                "{:.2f} s against {:.2f} s; rows of the fast result not in the game's: {}, of the game's not in the "
                "fast one: {} ({} rows each)",
                names.size(), restored ? "ok" : "FAILED", restore_diff, game_seconds, seconds, fast_not_game,
                game_not_fast, check.Int(fmt::format("SELECT COUNT() FROM {}", table)));
    // The columns that differ, with the rows they differ in (fast against the game's way, fast against the snapshot).
    std::string columns_differ;
    for (const std::string& c : names) {
      const int64_t n = check.Int(fmt::format(
          "SELECT COUNT() FROM temp.fm4ever_fast AS f JOIN {0} AS g ON f.Id = g.Id WHERE f.{1} IS NOT g.{1}", table, c));
      const int64_t m = check.Int(fmt::format(
          "SELECT COUNT() FROM temp.fm4ever_fast AS f JOIN temp.fm4ever_rerate AS s ON f.Id = s.Id WHERE f.{0} IS NOT "
          "s.{0}", c));
      if (n || m) columns_differ += fmt::format(" {} ({} / {})", c, n, m);
    }
    REXLOG_INFO("[ratings] compare: columns that differ (rows: fast against the game's way / fast against the rows "
                "before):{}", columns_differ.empty() ? " none" : columns_differ);
    check.Exec("DROP TABLE IF EXISTS temp.fm4ever_fast");
  }
  after.Exec("DROP TABLE IF EXISTS temp.fm4ever_rerate");

  // The last save: the pass's own, then "done" (a quit during it leaves the last progress note in place).
  const bool complete = marked && left == 0;
  const bool saved = SaveProfile(ctx, base, profile);
  std::string outcome;
  if (force) {
    outcome = " [fm4_debug_rerate_force: not marked done]";
  } else if (!saved) {
    outcome = "; the profile was not saved: tried again at the next load";
  } else if (complete) {
    // Every installed car's pass covers the trimmed ports' copies too, once their trimmed packs are in.
    RerateGuest mark(ctx, base);
    const std::string trim_after = trimmed ? std::string() : TrimWait(mark, table);
    const bool wrote = AppendLine(folder, fmt::format("{} {} {} cars, {} changed", trimmed ? kTrimDone : kRerateDone,
                                                      Today(), cars, changed));
    const bool wrote_trim =
        wrote && !trimmed && trim_after.empty() &&
        AppendLine(folder, fmt::format("{} {} {} cars, in the first pass", kTrimDone, Today(),
                                       mark.Int(fmt::format("SELECT COUNT() FROM {0} WHERE CarId IN ({1}) AND "
                                                            "IsCarInstalled({0}.CarId)", table, kTrimmedCars))));
    outcome = !wrote ? "; could not write FM4ever-ratings.txt"
              : trimmed ? "; the trimmed ports' copies, marked done in FM4ever-ratings.txt"
              : wrote_trim ? "; marked done in FM4ever-ratings.txt, the trimmed ports' copies too"
                           : fmt::format("; marked done in FM4ever-ratings.txt (the trimmed ports' copies wait: {})",
                                         trim_after.empty() ? "the mark was not written" : trim_after);
  } else {
    outcome = "; NOT complete, carried on at the next load";
    if (const SaveFile file = ReadSaveFile(folder); !trimmed && file.bytes && prev > after_id) {
      AppendLine(folder, ProgressLine(Today().c_str(), prev, g_done.load(std::memory_order_relaxed), int32_t(cars),
                                      file.bytes, file.hash));
    }
  }
  {
    std::lock_guard lock(g_progress_mutex);
    g_screen.pass_ended = true;
    g_last_event = Clock::now();
  }
  REXLOG_INFO("[ratings] profile load: {}{} cars checked, {} re-rated (rating changed; {} rows differ in any column, "
              "{} the game had due anyway), {:.2f} s ({} chunks, {} saves on the way{}), change log {} -> {} rows, "
              "profile saving on{}{}",
              trimmed ? "the trimmed ports' owned copies: " : "", cars, changed, rows_differ, game_due, std::chrono::duration<double>(Clock::now() - start).count(),
              chunks, saves_between, twice ? "; the game's way" : "", changes_before, changes_after, resume_note,
              outcome);
  // Saved here: the caller's own save is left out (it saves only when this returns 1). Not saved: as the game would.
  ctx.r3.u64 = saved ? 0 : (any ? 1 : 0);
}

// The patch merge of the profile load's start (sub_826D6760, from sub_826D6E60 at the sign-in): for each patch of its
// sorted list (r26 entries, r27 the index, its callee-saved registers) it first asks sub_823ED5E0 (r3 the database,
// r4 the patch's name; the call at 0x826D6C94), then merges it. That call marks each patch's start for the storage
// screen's percentage. Observe only: the registers are read before the original runs, nothing is
// changed, the same call made.
REX_HOOK_RAW(sub_823ED5E0) {
  if (uint32_t(ctx.lr) == 0x826D6C98) {
    const int32_t index = int32_t(ctx.r27.u32), count = int32_t(ctx.r26.u32);
    if (count > 0 && count < 100000 && index >= 0 && index < count) fm4::rerate::OnPatch(index, count);
  }
  __imp__sub_823ED5E0(ctx, base);
}

// The profile load (sub_82616918, r3 the profile; from the sign-in): the storage screen's whole work. Its start begins
// the screen's percentage; the patch merge comes first in it (sub_826D6E60 at 0x82616964: the patch list,
// then each patch), the one-off re-rate near its end. Observe only.
REX_HOOK_RAW(sub_82616918) {
  fm4::rerate::OnProfileLoad(true);
  __imp__sub_82616918(ctx, base);
  fm4::rerate::OnProfileLoad(false);
}