// The game's SQL statements timed; see sql_probe.h.
#include "game/sql_probe.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/logging.h>

#include "app/dev_tools.h"
#include "game/guest_debug.h"

FM4_DEV_CVAR_BOOL(fm4_debug_sql_timing, false, "FM4",
                  "Development: time every statement of the game's database; at each scene change log the "
                  "statements since the last one, summed by their text (numbers masked), the costliest first");
FM4_DEV_CVAR_INT32(fm4_debug_sql_slow_ms, 0, "FM4",
                   "Development: with fm4_debug_sql_timing, also log each statement that takes at least this "
                   "many ms as it ends; 0 = none");

namespace fm4::sql_probe {
namespace {

using Clock = std::chrono::steady_clock;

struct Kind {
  uint64_t count = 0;
  double total_ms = 0.0, max_ms = 0.0;
  std::string stack;  // the guest call stack of its first run
};

struct Sums {
  std::map<std::string, Kind> kinds;  // by masked text, the game thread's ("G") and the others' ("O") apart
  uint64_t game_count = 0, other_count = 0;
  double game_ms = 0.0, other_ms = 0.0;
  // The deflate calls: by guest call stack and the statement they ran in.
  std::map<std::string, Kind> deflates;
  uint64_t deflate_count = 0, deflate_in_statement = 0;
  double deflate_ms = 0.0, deflate_in_statement_ms = 0.0;
};

std::mutex g_mutex;
Sums g_sums;  // under g_mutex
uint32_t g_scene = 0xFFFFFFFFu;  // under g_mutex
std::atomic<std::thread::id> g_game_thread{};

thread_local int t_depth = 0;
thread_local Clock::time_point t_start;
thread_local std::string t_text, t_stack;
thread_local int t_deflate_depth = 0;
thread_local Clock::time_point t_deflate_start;
thread_local std::string t_deflate_stack;

// The statement's text with every run of digits as one '#' and its spaces collapsed, at most 220 characters.
std::string Masked(const std::string& sql) {
  std::string out;
  out.reserve(std::min<size_t>(sql.size(), 220));
  bool digits = false, space = false;
  for (char c : sql) {
    if (out.size() >= 220) break;
    if (std::isdigit(static_cast<unsigned char>(c))) {
      if (!digits) out += '#';
      digits = true;
      space = false;
      continue;
    }
    digits = false;
    if (std::isspace(static_cast<unsigned char>(c))) {
      if (!space && !out.empty()) out += ' ';
      space = true;
      continue;
    }
    space = false;
    out += c;
  }
  return out;
}

}  // namespace

Statement::Statement(const PPCContext& ctx, const uint8_t* base) {
  if (!REXCVAR_GET(fm4_debug_sql_timing)) return;
  if (t_depth++ > 0) return;
  on_ = true;
  t_text = fm4::GuestString(base, ctx.r5.u32, 400);
  t_stack = fm4::GuestCallStack(ctx, base, 6);
  t_start = Clock::now();
}

Statement::~Statement() {
  if (!REXCVAR_GET(fm4_debug_sql_timing)) return;
  --t_depth;
  if (!on_) return;
  const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t_start).count();
  const bool game = std::this_thread::get_id() == g_game_thread.load(std::memory_order_relaxed);
  if (const int32_t slow = REXCVAR_GET(fm4_debug_sql_slow_ms); slow > 0 && ms >= slow) {
    REXLOG_INFO("[sql] {:.1f} ms on {}: {} <- {}", ms, game ? "the game thread" : "another thread", t_text, t_stack);
  }
  std::lock_guard lock(g_mutex);
  Kind& k = g_sums.kinds[(game ? "G " : "O ") + Masked(t_text)];
  if (!k.count) k.stack = t_stack;
  ++k.count;
  k.total_ms += ms;
  k.max_ms = std::max(k.max_ms, ms);
  (game ? g_sums.game_count : g_sums.other_count) += 1;
  (game ? g_sums.game_ms : g_sums.other_ms) += ms;
}

Compression::Compression(const PPCContext& ctx, const uint8_t* base) {
  if (!REXCVAR_GET(fm4_debug_sql_timing)) return;
  if (t_deflate_depth++ > 0) return;
  on_ = true;
  t_deflate_stack = fm4::GuestCallStack(ctx, base, 12);
  t_deflate_start = Clock::now();
}

Compression::~Compression() {
  if (!REXCVAR_GET(fm4_debug_sql_timing)) return;
  --t_deflate_depth;
  if (!on_) return;
  const double ms = std::chrono::duration<double, std::milli>(Clock::now() - t_deflate_start).count();
  const bool game = std::this_thread::get_id() == g_game_thread.load(std::memory_order_relaxed);
  const bool in_statement = t_depth > 0;
  const std::string where = fmt::format("{}{}", game ? "game" : "other",
                                        in_statement ? " in: " + Masked(t_text).substr(0, 100) : std::string());
  if (const int32_t slow = REXCVAR_GET(fm4_debug_sql_slow_ms); slow > 0 && ms >= slow) {
    REXLOG_INFO("[sql] deflate {:.1f} ms on {}; <- {}", ms, where, t_deflate_stack);
  }
  std::lock_guard lock(g_mutex);
  Kind& k = g_sums.deflates[where + " <- " + t_deflate_stack];
  ++k.count;
  k.total_ms += ms;
  k.max_ms = std::max(k.max_ms, ms);
  ++g_sums.deflate_count;
  g_sums.deflate_ms += ms;
  if (in_statement) {
    ++g_sums.deflate_in_statement;
    g_sums.deflate_in_statement_ms += ms;
  }
}

void OnScene(uint32_t scene) {
  if (!REXCVAR_GET(fm4_debug_sql_timing)) return;
  g_game_thread.store(std::this_thread::get_id(), std::memory_order_relaxed);
  Sums sums;
  uint32_t from;
  {
    std::lock_guard lock(g_mutex);
    std::swap(sums, g_sums);
    from = g_scene;
    g_scene = scene;
  }
  REXLOG_INFO("[sql] scene {:X} -> {:X}: game thread {} statements, {:.1f} ms; other threads {}, {:.1f} ms", from, scene,
              sums.game_count, sums.game_ms, sums.other_count, sums.other_ms);
  std::vector<std::pair<const std::string*, const Kind*>> sorted;
  for (const auto& [text, kind] : sums.kinds) sorted.emplace_back(&text, &kind);
  std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second->total_ms > b.second->total_ms; });
  size_t shown = 0;
  for (const auto& [text, kind] : sorted) {
    if (shown++ >= 15 || kind->total_ms < 1.0) break;
    REXLOG_INFO("[sql]   {:8.1f} ms {:5} x (max {:.1f} ms) {} {} <- {}", kind->total_ms, kind->count, kind->max_ms,
                text->starts_with("G ") ? "game" : "other", text->substr(2), kind->stack);
  }
  if (!sums.deflate_count) return;
  REXLOG_INFO("[sql] deflate since the last scene: {} calls, {:.1f} ms; inside statements {} calls, {:.1f} ms",
              sums.deflate_count, sums.deflate_ms, sums.deflate_in_statement, sums.deflate_in_statement_ms);
  sorted.clear();
  for (const auto& [text, kind] : sums.deflates) sorted.emplace_back(&text, &kind);
  std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.second->total_ms > b.second->total_ms; });
  shown = 0;
  for (const auto& [text, kind] : sorted) {
    if (shown++ >= 8) break;
    REXLOG_INFO("[sql]   deflate {:8.1f} ms {:5} x (max {:.1f} ms) on {}", kind->total_ms, kind->count, kind->max_ms,
                *text);
  }
}

}  // namespace fm4::sql_probe
