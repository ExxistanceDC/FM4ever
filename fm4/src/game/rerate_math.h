// The one-off re-rate's pure parts (game\rerate.h): no guest, no system calls; game\rerate_test.cpp tests
// them.
#pragma once

#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace fm4::rerate {

// ---- The storage screen's percentage ----
//
// The pass's whole work in estimated milliseconds: every car's rating (each about the same: 15-25 ms on the dev PC,
// reporter's profile), the profile saves in between (SaveIntervalMs) and the last save. A save
// costs about kSaveShare of a car's rating for every car in the garage (the reporter's profile: 472 ms against 417 x
// 18.0 ms, 0.063) until one has been measured. Cars rated before a quit count as done.
struct WorkModel {
  int32_t total = 0;          // the installed cars
  int32_t done = 0;           // rated, the ones rated before a quit included
  int32_t resumed = 0;        // of them rated before a quit
  double car_ms = 20.0;       // a car's rating, the average so far
  double save_ms = -1.0;      // the last save measured in this pass, -1 none yet
  double save_every_ms = 15000.0;  // the least work between two saves
  bool fixed_interval = false;     // save_every_ms as it is (a test's)
  int32_t saves_done = 0;     // this pass's saves finished
  bool in_save = false;       // a save is running
  double save_elapsed_ms = 0.0;
};

constexpr double kSaveShare = 0.065;
// The work between two saves is at least this many times a save, so the saves add at most about a tenth to the pass
// (a big garage's save is long: 2,000 cars at 54 ms a car would save for ~7 s each).
constexpr double kSaveIntervalFactor = 10.0;

inline double EstimatedSaveMs(const WorkModel& m) {
  return m.save_ms >= 0.0 ? m.save_ms : kSaveShare * double(std::max(m.total, 1)) * m.car_ms;
}

// The work between two profile saves inside the pass.
inline double SaveIntervalMs(const WorkModel& m) {
  if (m.fixed_interval) return m.save_every_ms;
  return std::max(m.save_every_ms, kSaveIntervalFactor * EstimatedSaveMs(m));
}

// The share of the whole pass done, 0 to 0.995 (never 1: the pass ends when its last save has, and the number goes).
inline double Fraction(const WorkModel& m) {
  if (m.total <= 0) return 0.0;
  const double car = std::max(m.car_ms, 0.001);
  const int32_t done = std::clamp(m.done, 0, m.total);
  const double save = EstimatedSaveMs(m);
  const double cars_left_ms = double(m.total - done) * car;
  const double interval = SaveIntervalMs(m);
  const double saves_between = interval > 0.0 ? double(int64_t(cars_left_ms / interval)) : 0.0;
  const double total_ms = double(m.total) * car + (double(m.saves_done) + saves_between + 1.0) * save;
  double done_ms = double(done) * car + double(m.saves_done) * save;
  if (m.in_save) done_ms += std::min(m.save_elapsed_ms, 0.95 * save);
  return std::clamp(done_ms / total_ms, 0.0, 0.995);
}

// The pass's whole time in estimated milliseconds (its cars and saves, as Fraction counts them).
inline double PassTotalMs(const WorkModel& m) {
  if (m.total <= 0) return 0.0;
  const double car = std::max(m.car_ms, 0.001);
  const double save = EstimatedSaveMs(m);
  const double interval = SaveIntervalMs(m);
  const double cars_left_ms = double(m.total - std::clamp(m.done, 0, m.total)) * car;
  const double saves_between = interval > 0.0 ? double(int64_t(cars_left_ms / interval)) : 0.0;
  return double(m.total) * car + (double(m.saves_done) + saves_between + 1.0) * save;
}

// ---- The whole storage screen ----
//
// At the sign-in FM4 shows "Saving content" with its spinner for the whole profile load (sub_82616918): first the
// database patches of the title update and every installed package are merged one by one (sub_826D6760, about 40 ms
// each: ~9 s for 224 patches on the dev PC), then the profile itself is read (Rest), then the one-off re-rate when it
// is due (the pass, WorkModel), then the load ends and the next scene comes. The number covers all of it by estimated
// time: what is left of each stage, from what is known so far, and how long the screen has been up.
struct ScreenState {
  double now_ms = 0.0;            // since the screen began (the profile load's start)
  double first_patch_ms = -1.0;   // when the first patch began (-1: not yet)
  int32_t patches = 0;            // the patches to merge (0 until known)
  int32_t patches_done = 0;
  double merge_end_ms = -1.0;     // when the last patch was done (-1: still merging)
  bool pass_due = false;          // the one-off re-rate will run in this load
  int32_t cars_guess = 0;         // its cars, as last known (FM4ever-ratings.txt), 0 = unknown
  bool pass_started = false, pass_ended = false;
  double pass_start_ms = -1.0;
  WorkModel pass;                 // once it has started
};

// Measured on the dev PC (5800X3D) with every pack installed (247 patches), the storage screen's own timings
// (rerate.cpp's "storage screen" line): the patch list before the first patch 3.7-4.5 s, a patch's merge
// 27-29 ms (the title update's third 145 ms), the profile's read after the merge 0-0.26 s, the re-rate 20.3 ms a car
// with its save (the reporter's 417 cars: 8.5 s), the end of the load after it 20 ms. Another PC is taken as slower or
// faster by its patches' pace against kPatchMs; the patch list's time is not scaled (it comes first).
constexpr double kPreMs = 4100.0;
constexpr double kPatchMs = 28.5;
constexpr int32_t kPatchesGuess = 247;
constexpr double kRestMs = 250.0;
constexpr double kCarMs = 20.0;
constexpr int32_t kCarsGuess = 200;
constexpr double kAfterMs = 20.0;

// A garage's cars guessed from its sealed database's length (rerate.cpp PassDue): about 630 bytes a car over ~4 KB.
inline int32_t CarsFromSaveBytes(uint32_t bytes) {
  if (bytes == 0 || bytes > 64u * 1024u * 1024u) return 0;
  return std::max(1, int32_t((int64_t(bytes) - 4000) / 630));
}

// The screen's estimated time still to come, in ms.
inline double RemainingMs(const ScreenState& s) {
  const int32_t patches = s.patches > 0 ? s.patches : kPatchesGuess;
  const bool merging = s.first_patch_ms >= 0.0;
  const double merging_ms = (s.merge_end_ms >= 0.0 ? s.merge_end_ms : s.now_ms) - std::max(s.first_patch_ms, 0.0);
  const double patch_ms = merging && s.patches_done >= 16 ? std::max(merging_ms / double(s.patches_done), 1.0) : kPatchMs;
  const double speed = std::clamp(patch_ms / kPatchMs, 0.25, 8.0);
  double left = 0.0;
  // Before the first patch: the patch list made (the content's patch folders looked through), time-based.
  if (!merging) left += std::max(kPreMs - s.now_ms, 0.1 * kPreMs);
  if (s.merge_end_ms < 0.0) left += double(std::max(patches - s.patches_done, 0)) * patch_ms;
  // The profile's read: from the merge's end to the pass (or to the screen's end); its time so far taken off, never
  // below a tenth of it while it lasts.
  if (!s.pass_started) {
    const double rest = kRestMs * speed;
    const double in_rest = s.merge_end_ms >= 0.0 ? s.now_ms - s.merge_end_ms : 0.0;
    left += std::max(rest - in_rest, 0.1 * rest);
  }
  if (s.pass_due && !s.pass_ended) {
    if (s.pass_started && s.pass.total > 0) {
      const double total = PassTotalMs(s.pass);
      left += total * (1.0 - Fraction(s.pass));
    } else if (!s.pass_started) {
      const int32_t cars = s.cars_guess > 0 ? s.cars_guess : kCarsGuess;
      WorkModel m;
      m.total = cars;
      m.car_ms = kCarMs * speed;
      left += PassTotalMs(m);
    }
  }
  left += kAfterMs * speed;
  return left;
}

// The shown share moved on by `dt_ms`: the rest of the bar spread over the time still to come (so it never stops nor
// goes back, and runs straight when the estimate is right), and catching up by at most 10 % a second when it is
// behind the share of time gone (elapsed / (elapsed + still to come)). Below 0.995 always.
inline double Advance(double shown, double now_ms, double dt_ms, double remaining_ms) {
  if (dt_ms <= 0.0) return shown;
  const double rem = std::max(remaining_ms, 1.0);
  const double target = now_ms / (now_ms + rem);
  double step = (1.0 - shown) * std::min(dt_ms / rem, 1.0);
  if (target > shown + step) step = std::min(target - shown, step + 0.0001 * dt_ms);
  return std::min(shown + std::max(step, 0.0), 0.995);
}

// ---- FM4ever-ratings.txt (beside the save, never in it) ----
//
//   rerate-progress <date> after-id <garage Id> cars <done> of <total> save <bytes> <FNV-1a 64 of the save file>
// written after each profile save inside the pass: the cars up to that garage Id (in Id order) are rated and saved,
// in exactly that save file. A later start carries on after it only while the save file is still that one.
//   rerated-after-tire-grip-fix <date> <N> cars, <M> changed
// the pass is done (written after its last save).
//   rerated-after-port-trims-1 <date> <N> cars, <M> changed       (or "<N> cars, in the first pass")
// The owned copies of the ports whose physics were trimmed into R1 after that (rerate.cpp kTrimmedCars) were
// re-rated once more (a profile whose first pass came after the trim gets both lines from it). A later trim adds a
// list of its own with the next number.
struct ResumePoint {
  bool valid = false;
  int64_t after_id = 0;
  int32_t done = 0, total = 0;
  uint64_t bytes = 0, hash = 0;
};

inline std::string ProgressLine(const char* date, int64_t after_id, int32_t done, int32_t total, uint64_t bytes,
                                uint64_t hash) {
  char line[200];
  std::snprintf(line, sizeof(line), "rerate-progress %s after-id %" PRId64 " cars %d of %d save %" PRIu64 " %016" PRIx64,
                date, after_id, done, total, bytes, hash);
  return line;
}

// A whole word as a number in `radix` (a leading '-' only when `sign`); false for anything else.
template <typename T>
inline bool ParseWhole(const std::string& word, int radix, bool sign, T* out) {
  if (word.empty()) return false;
  size_t i = 0;
  const bool negative = sign && word[0] == '-';
  if (negative) i = 1;
  if (i == word.size()) return false;
  uint64_t value = 0;
  for (; i < word.size(); ++i) {
    const char c = char(std::tolower(static_cast<unsigned char>(word[i])));
    const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 99;
    if (digit >= radix) return false;
    if (value > (UINT64_MAX - uint64_t(digit)) / uint64_t(radix)) return false;
    value = value * uint64_t(radix) + uint64_t(digit);
  }
  if (sign) {
    if (value > uint64_t(INT64_MAX)) return false;
    *out = T(negative ? -int64_t(value) : int64_t(value));
  } else {
    *out = T(value);
  }
  return true;
}

// The last progress line of the file's text (an invalid point when there is none).
inline ResumePoint LastResumePoint(std::string_view text) {
  ResumePoint last;
  size_t start = 0;
  while (start < text.size()) {
    size_t end = text.find('\n', start);
    if (end == std::string_view::npos) end = text.size();
    std::string line(text.substr(start, end - start));
    start = end + 1;
    if (line.rfind("rerate-progress ", 0) != 0) continue;
    // rerate-progress <date> after-id <id> cars <done> of <total> save <bytes> <hash>: 11 words.
    std::vector<std::string> words;
    size_t i = 0;
    while (i < line.size()) {
      while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i]))) ++i;
      const size_t from = i;
      while (i < line.size() && !std::isspace(static_cast<unsigned char>(line[i]))) ++i;
      if (i > from) words.emplace_back(line, from, i - from);
    }
    if (words.size() != 11 || words[2] != "after-id" || words[4] != "cars" || words[6] != "of" || words[8] != "save") {
      continue;
    }
    int64_t after = 0, done = 0, total = 0;
    uint64_t bytes = 0, hash = 0;
    if (!ParseWhole(words[3], 10, true, &after) || !ParseWhole(words[5], 10, false, &done) ||
        !ParseWhole(words[7], 10, false, &total) || !ParseWhole(words[9], 10, false, &bytes) ||
        !ParseWhole(words[10], 16, false, &hash)) {
      continue;
    }
    if (total <= 0 || done > total || total > INT32_MAX) continue;
    last = ResumePoint{true, after, int32_t(done), int32_t(total), bytes, hash};
  }
  return last;
}

// Whether the file's text holds a line that is `mark` followed by a space (or nothing): a pass's done line.
inline bool HasMark(std::string_view text, std::string_view mark) {
  size_t start = 0;
  while (start < text.size()) {
    size_t end = text.find('\n', start);
    if (end == std::string_view::npos) end = text.size();
    std::string_view line = text.substr(start, end - start);
    start = end + 1;
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.substr(0, mark.size()) == mark && (line.size() == mark.size() || line[mark.size()] == ' ')) return true;
  }
  return false;
}

// The re-rate a profile load owes: every installed car (the pass, not done yet, or forced), else only the
// owned copies of the trimmed ports (its own done mark), else none.
enum class PassKind : uint8_t { kNone, kAll, kTrimmed };
inline PassKind DuePass(std::string_view text, bool force, std::string_view all_mark, std::string_view trim_mark) {
  if (force || !HasMark(text, all_mark)) return PassKind::kAll;
  if (!HasMark(text, trim_mark)) return PassKind::kTrimmed;
  return PassKind::kNone;
}

// FNV-1a 64 over bytes, continued from `h`.
inline uint64_t Fnv1a(const void* data, size_t size, uint64_t h = 0xcbf29ce484222325ull) {
  const auto* p = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < size; ++i) {
    h ^= p[i];
    h *= 0x100000001b3ull;
  }
  return h;
}

// How many cars the next chunk takes: about target_ms of work at the rate so far, 8 to 256.
inline int32_t ChunkCars(double car_ms, double target_ms) {
  if (car_ms <= 0.0) return 16;
  return int32_t(std::clamp(target_ms / car_ms, 8.0, 256.0));
}

// The column names of a CREATE TABLE statement as sqlite_master keeps it ("CREATE TABLE [T] ([Id] INTEGER PRIMARY
// KEY, CarId INT, ...)"), without quotes or brackets; table constraints (PRIMARY KEY (...), UNIQUE, CHECK, FOREIGN,
// CONSTRAINT) are left out. Empty when the text has no column list. Only names of letters, digits and _ are kept.
inline std::vector<std::string> ColumnNames(std::string_view create) {
  std::vector<std::string> names;
  const size_t open = create.find('('), close = create.rfind(')');
  if (open == std::string_view::npos || close == std::string_view::npos || close <= open) return names;
  const std::string_view body = create.substr(open + 1, close - open - 1);
  int depth = 0;
  size_t start = 0;
  auto take = [&](std::string_view item) {
    size_t i = 0;
    while (i < item.size() && std::isspace(static_cast<unsigned char>(item[i]))) ++i;
    std::string name;
    const char quote = i < item.size() ? item[i] : 0;
    const char end = quote == '[' ? ']' : quote == '"' || quote == '`' ? quote : 0;
    if (end) {
      ++i;
      while (i < item.size() && item[i] != end) name += item[i++];
    } else {
      while (i < item.size() && !std::isspace(static_cast<unsigned char>(item[i]))) name += item[i++];
    }
    std::string upper;
    for (char c : name) upper += char(std::toupper(static_cast<unsigned char>(c)));
    if (!end && (upper == "PRIMARY" || upper == "UNIQUE" || upper == "CHECK" || upper == "FOREIGN" ||
                 upper == "CONSTRAINT")) {
      return;
    }
    if (name.empty()) return;
    for (char c : name) {
      if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') return;
    }
    names.push_back(name);
  };
  for (size_t i = 0; i < body.size(); ++i) {
    if (body[i] == '(') ++depth;
    if (body[i] == ')') --depth;
    if (body[i] == ',' && depth == 0) {
      take(body.substr(start, i - start));
      start = i + 1;
    }
  }
  take(body.substr(start));
  return names;
}

}  // namespace fm4::rerate
