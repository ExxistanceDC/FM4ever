// The counting rules of the online achievements made earnable offline, kept free of guest
// code so a unit test can run them (game\offline_achievements_test.cpp); the hooks are in
// game\offline_achievements.cpp, the analysis -8.
#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace fm4::offline_achievements {

// The rule engine's test values (sub_82D0A8C8's table).
constexpr uint32_t kRacesWonOnline = 0x1B;
constexpr uint32_t kCompleteCircuit = 0x1C;
constexpr uint32_t kCompletePointToPoint = 0x1E;
constexpr uint32_t kCompleteDrag = 0x1F;
constexpr uint32_t kCompleteMultiClass = 0x21;
// Time Attacker (title 21) and Drifting Star (title 24): the online Timed Race and Drift counts,
// fed by Hot Lap laps.
constexpr uint32_t kCompleteTimed = 0x1D;
constexpr uint32_t kCompleteDrift = 0x20;

// The achievements awarded by FM4ever's own hooks (the table's ids).
constexpr uint32_t kShowOff = 120;
constexpr uint32_t kDailyRewards = 138;
constexpr uint32_t kRivalsShootout = 140;
constexpr uint32_t kLookMaNoController = 149;
constexpr uint32_t kBornCompetitor = 151;
constexpr uint32_t kForzaFaithful = 152;

constexpr size_t kDaysNeeded = 5;

// The track environments of the disc that Hot Lap offers (gamedb.slt: Environments.ShowOnMap = 1 with
// an active track that is not a homespace; 26 rows). Born Competitor asks for all of them; a ported or
// added track's environment never counts, so installing one never changes the goal.
constexpr uint32_t kDiscEnvironments[] = {1,  3,  4,  6,  7,  8,  9,  10, 11, 13, 15, 16, 17,
                                          18, 19, 20, 23, 28, 29, 32, 35, 44, 46, 47, 48, 49};

inline bool IsDiscEnvironment(uint32_t id) {
  return std::find(std::begin(kDiscEnvironments), std::end(kDiscEnvironments), id) != std::end(kDiscEnvironments);
}

inline bool AllDiscEnvironments(const std::set<uint32_t>& done) {
  for (uint32_t id : kDiscEnvironments) {
    if (!done.count(id)) return false;
  }
  return true;
}

// Hot Lap laps for Time Attacker and Drifting Star (the player's rules): a clean lap
// time counts for Time Attacker ("Set 10 clean lap times in Hot Lap."), a lap of 5,000 drift points or more for
// Drifting Star ("Score 5,000 drift points or more in 10 Hot Lap laps."). Each finished lap is offered to the
// ghost manager twice (sub_822C2218): slot 2 with its time and clean flag, slot 3 with its drift score.
constexpr double kDriftLapPoints = 5000.0;

inline bool TimeAttackLap(bool clean, double time) { return clean && time > 0.0 && time < 360000.0; }
inline bool DriftLap(double points) { return points >= kDriftLapPoints; }

// A Hot Lap count kept by FM4ever as well as by the game's rule: the laps counted, and the rule's progress
// (BadgeTitleProgress) the game held right after the last one. The game's progress reaches the disk only when
// the game saves the profile (its own save points: none on leaving Hot Lap was found); at the next profile
// load, a profile that holds less gets the difference back (Restore).
struct LapCount {
  uint32_t laps = 0;
  uint32_t progress = 0;
};

// What the game's rule needs pushed at profile load: the progress lost since the last save, else 0.
inline uint32_t Restore(const LapCount& c, int game_progress) {
  const uint32_t game = game_progress > 0 ? uint32_t(game_progress) : 0;
  return c.progress > game ? c.progress - game : 0;
}

// A lap counted: one more lap, and the rule's progress the game holds now (-1 when it could not be read: one
// more than before).
inline void CountLap(LapCount& c, int game_progress) {
  ++c.laps;
  c.progress = game_progress >= 0 ? uint32_t(game_progress) : c.progress + 1;
}

// A Hot Lap lap's achievement work, in the order the lap line did it earlier: Look Ma, No Controller!
// (the keyboard or a wheel in use at the line), Time Attacker's count (a clean lap time), and for a lap that
// beat a ghost on the track Rivals Shootout and Born Competitor's environment; the lap's drift score (the
// slot 3 offer, right after) adds Drifting Star's count. Each step calls the game's rule engine and its
// database, so none runs at the line itself (GitHub issue 25: the game stood still there for half a second);
// the steps wait in this order and run one a frame on the game's thread, each once the game's database is free.
enum class LapStep : uint8_t { kAwardNoController, kCountTimed, kAwardRivals, kEnvironment, kCountDrift };

inline std::vector<LapStep> LapSteps(bool keyboard_or_wheel, bool clean, double time, bool ghost_beaten) {
  std::vector<LapStep> steps;
  if (keyboard_or_wheel) steps.push_back(LapStep::kAwardNoController);
  if (TimeAttackLap(clean, time)) steps.push_back(LapStep::kCountTimed);
  if (ghost_beaten) {
    steps.push_back(LapStep::kAwardRivals);
    steps.push_back(LapStep::kEnvironment);
  }
  return steps;
}

inline std::vector<LapStep> DriftSteps(double points) {
  if (!DriftLap(points)) return {};
  return {LapStep::kCountDrift};
}

inline const char* LapStepName(LapStep s) {
  switch (s) {
    case LapStep::kAwardNoController: return "Look Ma, No Controller! award";
    case LapStep::kCountTimed: return "Time Attacker count";
    case LapStep::kAwardRivals: return "Rivals Shootout award";
    case LapStep::kEnvironment: return "Born Competitor environment";
    case LapStep::kCountDrift: return "Drifting Star count";
  }
  return "?";
}

// FM4ever's own text files written off the game's thread: Post hands a file's whole new text to a
// worker and returns at once; the worker writes each file's newest text (texts posted while it is busy with a
// file replace one another, never reorder). Flush waits until everything posted before it is written: before
// a file is read back, and at the window's close. The destructor writes what waits and stops the worker.
class TextFileWriter {
 public:
  using Write = std::function<bool(const std::filesystem::path& file, const std::string& text)>;

  explicit TextFileWriter(Write write) : write_(std::move(write)), thread_([this] { Run(); }) {}
  ~TextFileWriter() {
    {
      std::lock_guard lock(mutex_);
      stop_ = true;
    }
    wake_.notify_all();
    thread_.join();
  }
  TextFileWriter(const TextFileWriter&) = delete;
  TextFileWriter& operator=(const TextFileWriter&) = delete;

  void Post(const std::filesystem::path& file, std::string text) {
    {
      std::lock_guard lock(mutex_);
      waiting_[file] = std::move(text);
      ++posted_;
    }
    wake_.notify_one();
  }

  // True when everything posted before the call is written (or failed and was logged) within `limit`.
  bool Flush(std::chrono::milliseconds limit) {
    std::unique_lock lock(mutex_);
    const uint64_t target = posted_;
    return done_.wait_for(lock, limit, [&] { return finished_ >= target; });
  }

  // Files written so far (a coalesced post is not written on its own).
  uint64_t Writes() {
    std::lock_guard lock(mutex_);
    return writes_;
  }

 private:
  void Run() {
    std::unique_lock lock(mutex_);
    for (;;) {
      wake_.wait(lock, [&] { return stop_ || !waiting_.empty(); });
      if (waiting_.empty()) return;  // stopped, nothing left
      std::map<std::filesystem::path, std::string> batch;
      batch.swap(waiting_);
      const uint64_t covered = posted_;
      lock.unlock();
      for (const auto& [file, text] : batch) write_(file, text);
      lock.lock();
      writes_ += batch.size();
      finished_ = covered;
      done_.notify_all();
    }
  }

  Write write_;
  std::mutex mutex_;
  std::condition_variable wake_, done_;
  std::map<std::filesystem::path, std::string> waiting_;
  uint64_t posted_ = 0, finished_ = 0, writes_ = 0;
  bool stop_ = false;
  std::thread thread_;  // last: starts once the rest is made
};

// What FM4ever keeps per profile (FM4ever-achievements.txt in the profile's saves folder, not in the
// game's save): the days the game was started on ("day YYYY-MM-DD"), the disc environments where the
// best-lap ghost was beaten in Hot Lap ("env <id>"), and the Hot Lap counts ("timed <laps> <progress>",
// "drift <laps> <progress>"). Unknown lines are kept as they are.
struct Progress {
  std::set<std::string> days;
  std::set<uint32_t> environments;
  LapCount timed, drift;
  std::vector<std::string> other;
};

// "<laps> <progress>" -> the count; false when it is not two numbers.
inline bool ParseLapCount(const std::string& text, LapCount* out) {
  std::istringstream in(text);
  long long laps = -1, progress = -1;
  std::string rest;
  if (!(in >> laps >> progress) || (in >> rest) || laps < 0 || progress < 0 || laps > 0xFFFFFFFFll ||
      progress > 0xFFFFFFFFll) {
    return false;
  }
  out->laps = uint32_t(laps);
  out->progress = uint32_t(progress);
  return true;
}

inline Progress ParseProgress(std::string_view text) {
  Progress p;
  std::istringstream in{std::string(text)};
  for (std::string line; std::getline(in, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    if (line.rfind("day ", 0) == 0 && line.size() == 14) {
      p.days.insert(line.substr(4));
    } else if (line.rfind("env ", 0) == 0) {
      try {
        p.environments.insert(uint32_t(std::stoul(line.substr(4))));
      } catch (...) {
        p.other.push_back(line);
      }
    } else if (line.rfind("timed ", 0) == 0) {
      if (!ParseLapCount(line.substr(6), &p.timed)) p.other.push_back(line);
    } else if (line.rfind("drift ", 0) == 0) {
      if (!ParseLapCount(line.substr(6), &p.drift)) p.other.push_back(line);
    } else {
      p.other.push_back(line);
    }
  }
  return p;
}

inline std::string FormatProgress(const Progress& p) {
  std::string out;
  for (const std::string& d : p.days) out += "day " + d + "\n";
  for (uint32_t e : p.environments) out += "env " + std::to_string(e) + "\n";
  if (p.timed.laps || p.timed.progress) {
    out += "timed " + std::to_string(p.timed.laps) + " " + std::to_string(p.timed.progress) + "\n";
  }
  if (p.drift.laps || p.drift.progress) {
    out += "drift " + std::to_string(p.drift.laps) + " " + std::to_string(p.drift.progress) + "\n";
  }
  for (const std::string& o : p.other) out += o + "\n";
  return out;
}

inline std::string DateText(int year, int month, int day) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", year, month, day);
  return buf;
}

// A "YYYY-MM-DD" date (the development build's fm4_debug_today), else "".
inline std::string ValidDate(std::string_view s) {
  if (s.size() != 10 || s[4] != '-' || s[7] != '-') return {};
  for (size_t i : {0, 1, 2, 3, 5, 6, 8, 9}) {
    if (s[i] < '0' || s[i] > '9') return {};
  }
  const int month = (s[5] - '0') * 10 + (s[6] - '0'), day = (s[8] - '0') * 10 + (s[9] - '0');
  if (month < 1 || month > 12 || day < 1 || day > 31) return {};
  return std::string(s);
}

// Show Off: a replay saved. The load / save popups (CPopupLoadSave and its kinds: replays, photos, tunings,
// liveries, movies) save through one save popup (CPopupSaveData, sub_825DFCC8), which writes every file of
// the save and then calls the popup's "files written" callback, sub_825C1E58, with the popup at + 0x30 of
// its record; that callback adds the save to the folder's index (MetaData) and its 1 lets the save popup
// close as saved. Only the replays' popup counts: its vtable at + 0 (CPopupLoadSaveReplay, set by its
// constructor sub_824B3FB0). A save cancelled at the name, a write that failed, or a replay only loaded
// (MY REPLAYS, the benchmark) never reaches the callback.
constexpr uint32_t kReplayPopupVtable = 0x82025D54;

inline bool ReplaySaved(uint32_t popup_vtable, uint32_t callback_result) {
  return popup_vtable == kReplayPopupVtable && callback_result == 1;
}

// The race just finished, as its game options give it (the race settings, sub_822DE6F0) and its
// track's Tracks.RibbonConfiguration.
struct RaceFacts {
  uint8_t scoring_type = 0;     // ScoringOptions Type: 0 TimeBased, 2 Drift, 3 Distance, 5 Passing, 6 Cones, ...
  bool force_off_place = false;  // HudOptions ForceOffPlace: the solo career events
  uint8_t player_buckets = 0;   // NumPlayerBuckets
  bool group_by_bucket = false;  // StartingGridOptions GroupByBucket: the multi-class races
  int ribbon = -1;              // 0 / 1 circuit, 2 point-to-point, 3 drag, 4 soccer; -1 unknown
};

// A race against the AI, decided by finishing position: Quick Race and the
// career's lap races, heats, multi-class races, championships and 1-on-1. The solo events (time attack,
// autocross, cone smash, track day, drift trial) are scored by time, cones, passes or drift with the
// place hidden, and do not count.
inline bool PositionRace(const RaceFacts& r) { return r.scoring_type == 0 && !r.force_off_place; }

// The online "races of a kind completed" values the race feeds (with the online wins), in the order the
// game pushes them online: a lap race on a circuit counts as a circuit race (a multi-class one too), a
// race on a point-to-point track as point-to-point, a drag strip's as drag; a multi-class race also as
// multi-class.
inline std::vector<uint32_t> CompletedValues(const RaceFacts& r) {
  std::vector<uint32_t> out;
  if (!PositionRace(r)) return out;
  if (r.ribbon == 0 || r.ribbon == 1) out.push_back(kCompleteCircuit);
  if (r.ribbon == 2) out.push_back(kCompletePointToPoint);
  if (r.ribbon == 3) out.push_back(kCompleteDrag);
  if (r.player_buckets == 2 && r.group_by_bucket) out.push_back(kCompleteMultiClass);
  return out;
}

// A Hot Lap ghost (a slot of the ghost manager, sub_824902E0's record: +0x30 the recording, +0x38 the
// lap time, +0x40 clean, +0x41 present) and a lap just offered to the session's best (slot 2): the lap
// beats the ghost when a ghost was there and the game would take the lap over it (sub_82477DD8's and
// sub_824902E0's rule: a clean lap beats a dirty one and never the other way round; with the same kind,
// the faster lap).
struct BestLap {
  bool present = false;  // a recorded lap is in the slot
  bool clean = false;
  double time = 0.0;
  bool shown = false;  // that recording was put on the track for the lap just driven (sub_8247C478)
};

inline bool BeatsBestLap(bool lap_clean, double lap_time, const BestLap& best) {
  if (!best.present || lap_time <= 0.0) return false;
  if (lap_clean != best.clean) return lap_clean;
  return lap_time < best.time;
}

// The ghosts a Hot Lap lap races: the saved best-ever lap (slot 5, from the track and class's ghost file,
// written back at the session's end by sub_824983F8 when the session beat it) and this session's best lap
// (slot 2, before the lap is offered). At each line crossing sub_8247C510 puts them on the track for the
// next lap (sub_8247C478, only when the game's ghost switch is on), so a session best can be in its slot
// and still not be on the track (lap 1's ghost was not there on lap 2). A lap
// counts when it beats a ghost that was on the track during it; with none (a first lap on a track and
// class never driven in Hot Lap, or a ghost the game left off) nothing counts.
enum class Ghost { kNone, kSaved, kSession };

inline Ghost GhostBeaten(bool lap_clean, double lap_time, const BestLap& saved, const BestLap& session) {
  if (saved.shown && BeatsBestLap(lap_clean, lap_time, saved)) return Ghost::kSaved;
  if (session.shown && BeatsBestLap(lap_clean, lap_time, session)) return Ghost::kSession;
  return Ghost::kNone;
}

// A lap time for the log: "1:23.456", "-" when there is none.
inline std::string LapTimeText(double seconds) {
  if (!(seconds > 0.0) || seconds > 359999.0) return "-";
  const long long ms = (long long)(seconds * 1000.0 + 0.5);
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%lld:%02lld.%03lld", ms / 60000, (ms / 1000) % 60, ms % 1000);
  return buf;
}

// A ghost for the log: "none" or its time, kind and whether it was on the track.
inline std::string GhostText(const BestLap& g) {
  if (!g.present) return "none";
  return LapTimeText(g.time) + (g.clean ? " clean" : " dirty") + (g.shown ? ", shown" : ", not shown");
}

}  // namespace fm4::offline_achievements
