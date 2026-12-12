// The online achievements made earnable offline (-8;
// the player's rules). Built in, no setting. FM4ever's own analysis of default.xex 0.0.4.8.
//
// The rule engine (BadgeAndTitleRules.xml and the packs' <offer>.xml) keeps a progress number per rule
// and fires the rule's achievement or title when it reaches a trigger. A counted event is
// sub_823D9238(engine, test value, context, amount): every rule of that test value whose preconditions
// (car, track, ...) match the context gets `amount` more progress, saved in BadgeTitleProgress; a rule
// marked noAIDriver is skipped when the context's hired-driver byte (+0x14) is set. The engine is the
// profile's + 0x28.
//
// The race's end: sub_823DC790(engine, won), once per player from CBadgeAndTitleComponent (slot 7,
// sub_82480050), adds RACES_WON on a win and, only in the Multiplayer game mode (0x12), RACES_WON_ONLINE
// and RACES_WON_ONLINE + the lobby preset (RacesCompleteOnline_CircuitRace, ...). Those online values
// are what the Porsche pack's eight online achievements, its titles 1060-1062, the base game's titles
// 414-416 and its OnlineRaceModes_* titles count. After the original, outside Multiplayer, this hook
// pushes them itself with the race's own context (sub_823C3428), for a race against the AI decided by
// finishing position (offline_achievements_logic.h PositionRace) and not driven by a hired driver
// (those rules carry no noAIDriver of their own): the win, and the race's kind from its track's
// RibbonConfiguration and its game options - circuit (a lap race), point-to-point, drag, multi-class.
// The game's own rules then do the rest: progress, the achievement write, the toast and the title. The
// kinds the player left locked (soccer, the tag modes, cat and mouse, elimination) have no offline race and
// are never pushed; timed and drift have none either and come from Hot Lap laps (below).
//
// Time Attacker (title 21) and Drifting Star (title 24), (11): the career has no time-attack or
// drift events (their types are cut), so they count Hot Lap laps. The lap callback sub_822C2218
// offers each finished lap to the ghost manager twice: slot 2 with its time and clean flag
// (sub_824902E0(manager, 2, ?, clean, 0, f1 time)), then slot 3 with its drift score and that
// scorer's clean flag (sub_824902E0(manager, 3, ?, clean, 1 = bigger is better, f1 points)). A
// clean lap time pushes RacesCompleteOnline_TimedRace, a lap of 5,000 drift points or more
// RacesCompleteOnline_Drift; the game's rules (OnlineRaceModes_TimedRace / _Drift, trigger 10)
// unlock the titles. The rule's progress (BadgeTitleProgress, the profile database) reaches the
// disk only at the game's own profile saves, none of which is on leaving Hot Lap, so FM4ever keeps
// each count in FM4ever-achievements.txt too (the laps and the progress the game held after the
// last one) and, at the next profile load, pushes back what a profile that was not saved lost.
//
// None of a Hot Lap lap's achievement work runs at the line itself (GitHub issue 25: on a clean lap
// the game stood still there for half a second while it ran): the lap hook only notes the steps (LapStep,
// offline_achievements_logic.h), and the game's thread runs them one a frame after its main loop's step
// (sub_822B31F0, hooked in ui_sound.cpp), each once the game's database is free (its critical section at
// database + 12, which the queries enter; another thread holding it made the line wait) or after 0.8 s. The
// file is kept in memory once read and written by a thread of its own, flushed at the window's close.
//
// The race settings (sub_822DE6F0([0x82DC383C]) = [0x82DC383C] + 0x1BC, the GameOptions the lobby
// presets and career modes fill; offsets from the options' serializer sub_8248F638): +0 GameTypePreset,
// +4 TrackId, +0x20 NumPlayerBuckets, +0x21C StartingGridOptions (+3 GroupByBucket), +0x24C
// ScoringOptions (+0 Type: 0 TimeBased, 1 TimeSpentInBucket, 2 Drift, 3 Distance, 4 KeepItClean,
// 5 Passing, 6 Cones, 7 Soccer; the enum at 0x8201E2D8), +0x27A HudOptions (+7 ForceOffPlace).
//
// The achievements no rule can give offline are awarded the way the engine awards
// (sub_823D8DB0): target = slot 0xC0 of [[engine] + 0x24]; sub_823D8C08(target, id) writes the
// achievement (XGI) and pushes ACHIEVEMENT into the engine, so its title unlocks too.
// - Daily Rewards (138): at profile load (sub_823DE708, the engine's load), the day is noted in
//   FM4ever-achievements.txt; on the fifth different day it is awarded.
// - Forza Faithful (152): at profile load, when setup's career importer left FM4ever-imported.txt.
// - Rivals Shootout (140) / Born Competitor (151): in Hot Lap (game mode 6) each finished lap is offered
//   to the ghost manager's session best (sub_824902E0(manager, slot 2, ..., clean, 0, f1 lap time), from
//   the player's lap callback sub_822C2218, the session's last lap too: the manager stops after the
//   offer). The manager's slots are 24 bytes from +0x30 (+0 the recording, +8 the time, +0x10 clean,
//   +0x11 present). Before the offer, two ghosts can be on the track (sub_8247C510): slot 5, the saved
//   best-ever lap (BestEverTime, +0xA8 / +0xB0 / +0xB8 / +0xB9), and slot 2, this session's best lap
//   (+0x60 / +0x68 / +0x70 / +0x71). Whether each is on the track for the lap: sub_8247C510(manager, ...),
//   at the race's start (sub_8248FF10) and at each line crossing (sub_822C2218, after the offer), first
//   takes slots 2, 3, 5 and 6 off the track, then calls sub_8247C478(manager, slot, switch) for slot 2
//   (3 in a drift session) and, unless manager + 0xE9 is set, slot 5 (6): it plays the slot's recording
//   (sub_8293AFA8) when the switch (sub_823A3008: the race's + 0x58 is set) or the slot's + 0x42 is set,
//   else takes it off. The hooks below note which recording each slot had put on the track. A lap the
//   game would take over a ghost that was on the track beats it (lap 1 became
//   the session best but its ghost was not on the track during lap 2, so beating it there does not
//   count). Born Competitor: that in every environment of the disc's (offline_achievements_logic.h),
//   the environments kept in the file. Each offered lap and each ghost put on the track is logged.
// - Look Ma, No Controller! (149): a finished race (above) or a Hot Lap lap with the keyboard or a wheel
//   in use when it ends.
// - Show Off (120): a replay saved (after a race, or again from the replay theater). The save popup
//   (CPopupSaveData, sub_825DFCC8) writes the save's files one by one (states 3 / 4: a failed write ends in
//   its error states 8 / 9 / 0xA), then a closing job (state 5), and only then (state 0xD) calls the
//   "files written" callback the load / save popup gave it in sub_825C22A0: sub_825C1E58(record), which adds
//   the save to the folder's index and returns 1 to close the save popup as saved. The hook awards it when
//   that popup is the replays' (offline_achievements_logic.h ReplaySaved). A replay only loaded (MY REPLAYS,
//   the benchmark) never comes here.
// Already earned achievements stay earned; an award of an earned one changes nothing.
//
// Unicorn Hunter (116): sub_823D94B8 counts the garage's unicorns with
// "SELECT DISTINCT CarId FROM %sCareer_Garage INNER JOIN Data_Car ON ... WHERE Data_Car.IsUnicorn=1"
// (0x8200CEF0, formatted by sub_8235E110), which FM4ever's unicorn unlock (IsUnicorn = 0) leaves at 0.
// The unlock's package first copies the unicorns' ids to FM4ever_Unicorns (FormerUnicornsSql); while
// the unlock is in place the count's query reads that table instead.
#include "game/offline_achievements.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/input/device.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/dev_tools.h"
#include "app/host_input.h"
#include "app/pad_style.h"
#include "app/path_text.h"
#include "game/grid_size.h"
#include "game/guest_call.h"
#include "game/offline_achievements_logic.h"
#include "game/stutter_log.h"

REXCVAR_DECLARE(bool, fm4_unlock_unicorns);  // fm4_app.cpp

FM4_DEV_CVAR_STRING(fm4_debug_today, "", "FM4",
                    "Development: the date the offline achievements take as today "
                    "(YYYY-MM-DD), for checks of Daily Rewards; empty = the PC's date");
FM4_DEV_CVAR_BOOL(fm4_debug_hot_lap_timing, false, "FM4",
                  "Development: log how long a Hot Lap lap's achievement work takes on the game's "
                  "thread, at the line and in each later step, and how long each step waited for the database");
FM4_DEV_CVAR_INT32(fm4_debug_hot_lap_test, 0, "FM4",
                   "Development: this many seconds after the profile load, offer eight made-up clean Hot Lap "
                   "laps 2 s apart through the lap line's own path (all count for Time Attacker, the last four "
                   "also beat the saved ghost), timed as fm4_debug_hot_lap_timing; they count on the profile in "
                   "use, so test profiles only. 0 = off");

REX_EXTERN(__imp__sub_823DC790);  // the race's end: RACES_WON, the online values (engine, won)
REX_EXTERN(__imp__sub_823DE708);  // the engine's load with the profile (engine)
REX_EXTERN(__imp__sub_824902E0);  // ghost manager: a lap offered to a slot (manager, slot, ?, clean, bigger, f1)
REX_EXTERN(__imp__sub_8247C510);  // ghost manager: the ghosts put on the track (manager, ?)
REX_EXTERN(__imp__sub_8247C478);  // ghost manager: one slot on the track or off (manager, slot, switch)
REX_EXTERN(__imp__sub_8235E110);  // sprintf of SQL (out, format, ...)
REX_EXTERN(__imp__sub_825C1E58);  // load / save popup: a save's files all written (record: + 0x30 the popup)
REX_EXTERN(sub_823C3428);         // the race's rule context (engine, out 0x18 bytes)
REX_EXTERN(sub_823D9238);         // count an event (engine, test value, context, amount)
REX_EXTERN(sub_823D8C08);         // award an achievement (target, id)
REX_EXTERN(sub_82377E28);         // the database holder ([0x82DC3830]) -> the database's slot
REX_EXTERN(sub_823395D8);         // std::string from a C string (this, text)
REX_EXTERN(sub_82334380);         // std::string destructor (this, 1, 0)
REX_EXTERN(sub_82853370);         // operator new (size)
REX_EXTERN(sub_82405E38);         // profile -> its table prefix (std::string out, profile)
REX_EXTERN(sub_823AF390);         // a rule map iterator's ++ (iterator*)

namespace fm4::offline_achievements {
namespace {

namespace fs = std::filesystem;
using fm4::guest::Guest;
using fm4::guest::Load32;
using fm4::guest::Store32;

constexpr uint32_t kFrontEnd = 0x82DC3828, kGameMode = 0x10;
constexpr uint32_t kModeHotLap = 6, kModeMultiplayer = 0x12;
constexpr uint32_t kRaceSettingsHolder = 0x82DC383C, kRaceSettings = 0x1BC;
constexpr uint32_t kSettingsTrack = 4, kSettingsBuckets = 0x20, kSettingsGroupByBucket = 0x21F,
                   kSettingsScoringType = 0x24C, kSettingsForceOffPlace = 0x281;
constexpr uint32_t kDatabaseHolder = 0x82DC3830;
constexpr uint32_t kEngineReady = 0x31, kOwnerAwards = 0x24, kAwardTarget = 0xC0;
constexpr uint32_t kContextHiredDriver = 0x14;
constexpr uint32_t kGhostSessionBest = 2, kGhostSessionDrift = 3, kGhostSavedBest = 5;
// The rules by test value (sub_823D9238): [[0x82DC4238]] + value * 16, + 4 the map's head; its nodes hold
// + 12 the RuleId (BadgeTitleProgress's key) and + 20 the rule's test value.
constexpr uint32_t kRuleTables = 0x82DC4238, kRuleMapHead = 4, kRuleNodeId = 12, kRuleNodeValue = 20;
// A ghost slot of the manager (sub_824902E0: manager + slot * 24 + these).
constexpr uint32_t kGhostSlotSize = 24, kGhostSlotRecording = 0x30, kGhostSlotTime = 0x38,
                   kGhostSlotClean = 0x40, kGhostSlotPresent = 0x41, kGhostSlotWholeRace = 0x42;
constexpr uint32_t kGhostSlots = 8;
constexpr uint32_t kSavedRecordPopup = 0x30;  // sub_825C1E58's record: the load / save popup
constexpr uint32_t kUnicornQuery = 0x8200CEF0;
constexpr char kUnicornQueryText[] = "SELECT DISTINCT CarId FROM %sCareer_Garage WHERE CarId IN (SELECT Id FROM FM4ever_Unicorns)";
constexpr char kProgressFile[] = "FM4ever-achievements.txt";
constexpr char kImportMarker[] = "FM4ever-imported.txt";
constexpr uint8_t kWheelSubtype = 0x02;  // XINPUT_DEVSUBTYPE_WHEEL

std::mutex g_mutex;
fs::path g_profile;                 // under g_mutex
std::atomic<uint32_t> g_engine{0};  // the signed-in profile's engine, from its load
std::atomic<int64_t> g_loaded_at{0};  // when it was loaded (steady clock ticks), for fm4_debug_hot_lap_test
std::atomic<uint32_t> g_unicorn_query{0};
// The ghosts on the track: the manager, and per slot the recording sub_8247C478 last played (0 = off).
std::atomic<uint32_t> g_ghost_manager{0};
std::atomic<uint32_t> g_ghost_on_track[kGhostSlots] = {};

bool Plausible(uint32_t p) { return p >= 0x00100000u && p < 0xE0000000u && !(p & 3); }

// The steps of a Hot Lap lap's achievement work, timed (fm4_debug_hot_lap_timing): a LapTimer
// on the stack of the lap's hook collects them, Step marks the end of one.
using Clock = std::chrono::steady_clock;
double Ms(Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); }

// The game's database is held by a thread now: its critical section (the query sub_8285E4F0 enters
// database + 12; the SDK keeps the lock count host-endian, -1 = free).
constexpr uint32_t kDatabaseHolderSlot = 16, kDatabaseLock = 12, kCriticalSectionLockCount = 16;
bool DatabaseBusy(uint8_t* base) {
  const uint32_t holder = Load32(base, kDatabaseHolder);
  const uint32_t db = Plausible(holder) ? Load32(base, holder + kDatabaseHolderSlot) : 0;
  if (!Plausible(db)) return false;
  auto* count = reinterpret_cast<int32_t*>(base + db + kDatabaseLock + kCriticalSectionLockCount);
  return std::atomic_ref<int32_t>(*count).load(std::memory_order_acquire) != -1;
}

class LapTimer;
thread_local LapTimer* t_timer = nullptr;

class LapTimer {
 public:
  LapTimer(const char* what, uint8_t* base) : what_(what), base_(base) {
    fm4::stutter::NoteAchievementStep();  // counted for the [stutter] line, every build
    if (!REXCVAR_GET(fm4_debug_hot_lap_timing) && REXCVAR_GET(fm4_debug_hot_lap_test) <= 0) return;
    on_ = true;
    start_ = last_ = Clock::now();
    busy_ = DatabaseBusy(base_);
    t_timer = this;
  }
  ~LapTimer() {
    if (!on_) return;
    t_timer = nullptr;
    REXLOG_INFO("[achievements] {}: {:.2f} ms on the game's thread ({})", what_, Ms(Clock::now() - start_),
                steps_.empty() ? std::string("no steps") : steps_.substr(2));
  }
  void Step(const char* name) {
    const Clock::time_point now = Clock::now();
    steps_ += fmt::format(", {} {:.2f}{}", name, Ms(now - last_), busy_ ? " (the database held at its start)" : "");
    last_ = now;
    busy_ = DatabaseBusy(base_);
  }

 private:
  const char* what_;
  uint8_t* base_;
  bool on_ = false, busy_ = false;
  Clock::time_point start_, last_;
  std::string steps_;
};

void Step(const char* name) {
  if (t_timer) t_timer->Step(name);
}

double LoadDouble(const uint8_t* base, uint32_t address) {
  uint64_t v;
  std::memcpy(&v, base + address, 8);
  v = __builtin_bswap64(v);
  double d;
  std::memcpy(&d, &v, 8);
  return d;
}

// A ghost slot as it is before the lap is offered: there when it holds a recorded lap.
BestLap ReadGhost(const uint8_t* base, uint32_t manager, uint32_t slot) {
  const uint32_t at = manager + slot * kGhostSlotSize;
  BestLap g;
  const uint32_t recording = Load32(base, at + kGhostSlotRecording);
  g.present = recording != 0 && base[at + kGhostSlotPresent] != 0;
  g.clean = base[at + kGhostSlotClean] != 0;
  g.time = LoadDouble(base, at + kGhostSlotTime);
  g.shown = g.present && manager == g_ghost_manager && slot < kGhostSlots && g_ghost_on_track[slot] == recording;
  return g;
}

uint32_t GameMode(const uint8_t* base) {
  const uint32_t front = Load32(base, kFrontEnd);
  return Plausible(front) ? Load32(base, front + kGameMode) : 0xFFFFFFFFu;
}

uint32_t RaceSettings(const uint8_t* base) {
  const uint32_t holder = Load32(base, kRaceSettingsHolder);
  return Plausible(holder) ? holder + kRaceSettings : 0;
}

std::string Today() {
  const std::string forced = ValidDate(REXCVAR_GET(fm4_debug_today));
  if (!forced.empty()) return forced;
  const std::time_t now = std::time(nullptr);
  std::tm local{};
#if defined(_WIN32)
  localtime_s(&local, &now);
#else
  localtime_r(&now, &local);
#endif
  return DateText(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
}

fs::path ProfileFolder() {
  std::lock_guard lock(g_mutex);
  return g_profile;
}

// FM4ever-achievements.txt, written on the writer's thread: a temporary file renamed over it.
bool WriteProgressFile(const fs::path& file, const std::string& text) {
  std::error_code ec;
  fs::create_directories(file.parent_path(), ec);
  fs::path temp = file;
  temp += ".tmp";
  bool ok;
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    out << text;
    ok = bool(out);
  }
  if (ok) {
    fs::rename(temp, file, ec);
    ok = !ec;
  }
  if (!ok) REXLOG_WARN("[achievements] {} NOT SAVED", fm4::PathText(file));
  return ok;
}

// The writer, made at the first write and never destroyed (its thread waits until the process ends; the
// window's close flushes it, FlushFiles).
std::atomic<TextFileWriter*> g_writer{nullptr};

TextFileWriter& Writer() {
  static TextFileWriter* const writer = [] {
    auto* w = new TextFileWriter(WriteProgressFile);
    g_writer = w;
    return w;
  }();
  return *writer;
}

// The profile's progress as FM4ever keeps it: read from the file once, then kept here and changed here (the
// game's thread), each change handed to the writer whole. Under g_mutex.
struct CachedProgress {
  fs::path folder;
  Progress progress;
};
CachedProgress g_cache;

Progress ReadProgressFile(const fs::path& folder) {
  std::ifstream in(folder / kProgressFile, std::ios::binary);
  std::stringstream text;
  text << in.rdbuf();
  return ParseProgress(text.str());
}

// The folder's progress (g_mutex held). A folder not cached yet is read from its file once whatever the writer
// still holds for it is written.
Progress& ProgressOf(const fs::path& folder) {
  if (g_cache.folder != folder) {
    if (TextFileWriter* w = g_writer.load()) w->Flush(std::chrono::seconds(2));
    g_cache.folder = folder;
    g_cache.progress = ReadProgressFile(folder);
  }
  return g_cache.progress;
}

// The progress changed (g_mutex held): its new text to the writer, in the order of the changes.
void SaveProgress(const fs::path& folder, const Progress& p) {
  Writer().Post(folder / kProgressFile, FormatProgress(p));
}

// The keyboard or a racing wheel is the controller in use.
bool KeyboardOrWheel() {
  if (fm4::pad_style::OfControllerInUse() == fm4::pad_style::Style::kKeyboard) return true;
  rex::input::DeviceInfo device;
  return fm4::host_input::ActiveDevice(&device) && device.subtype == kWheelSubtype;
}

// One integer column of a one-row query of the game's database (as sub_82486FB0 reads one); -1 when
// there is no row.
int QueryInt(Guest& g, const std::string& sql, const char* column) {
  uint8_t* base = g.base();
  const uint32_t holder = Load32(base, kDatabaseHolder);
  if (!Plausible(holder)) return -1;
  const uint32_t slot = g.Call(sub_82377E28, {holder});
  const uint32_t db = Plausible(slot) ? Load32(base, slot) : 0;
  if (!Plausible(db)) return -1;
  const uint32_t text = g.Alloc(uint32_t(sql.size() + 1));
  std::memcpy(base + text, sql.c_str(), sql.size() + 1);
  const uint32_t out = g.Alloc(8);
  Store32(base, out, 0);
  g.CallVirtual(db, 0x18, {out, db, text});
  const uint32_t rs = Load32(base, out);
  if (!Plausible(rs)) return -1;
  int value = -1;
  if (g.CallVirtual(rs, 0xA0, {rs}) == 1) {
    const uint32_t name_text = g.Alloc(uint32_t(std::strlen(column) + 1));
    std::memcpy(base + name_text, column, std::strlen(column) + 1);
    const uint32_t name = g.Alloc(0x40);
    g.Call(sub_823395D8, {name, name_text});
    value = int(g.CallVirtual(rs, 0x84, {rs, name}));
    g.Call(sub_82334380, {name, 1, 0});
  }
  g.CallVirtual(rs, 0x8, {rs});
  return value;
}

int TrackColumn(Guest& g, uint32_t track, const char* column) {
  return QueryInt(g, "SELECT " + std::string(column) + " FROM Tracks WHERE id=" + std::to_string(track), column);
}

// The engine's own award (sub_823D8DB0's): the achievement and, through it, its title.
void Award(Guest& g, uint32_t engine, uint32_t id, const char* why) {
  uint8_t* base = g.base();
  if (!Plausible(engine) || !base[engine + kEngineReady]) {
    REXLOG_INFO("[achievements] {} ({}) not awarded: no profile loaded", id, why);
    return;
  }
  const uint32_t owner = Load32(base, engine);
  const uint32_t awards = Plausible(owner) ? Load32(base, owner + kOwnerAwards) : 0;
  if (!Plausible(awards)) return;
  const uint32_t target = g.CallVirtual(awards, kAwardTarget, {awards});
  if (!Plausible(target)) return;
  g.Call(sub_823D8C08, {target, id});
  REXLOG_INFO("[achievements] {} awarded ({})", id, why);
}

void Count(Guest& g, uint32_t engine, uint32_t value, uint32_t context, uint32_t amount = 1) {
  g.Call(sub_823D9238, {engine, value, context, amount});
}

// The rule context with nothing in it (five -1 words, no hired driver), as sub_823DC790 starts it: enough
// for rules without preconditions, such as the online mode titles.
uint32_t PlainContext(Guest& g) {
  uint8_t* base = g.base();
  const uint32_t context = g.Alloc(0x20);
  for (uint32_t i = 0; i < 5; ++i) Store32(base, context + 4 * i, 0xFFFFFFFFu);
  base[context + kContextHiredDriver] = 0;
  return context;
}

// The profile's table prefix (as sub_823D9238 builds it from the engine's owner).
bool Prefix(Guest& g, uint32_t engine, std::string* prefix) {
  uint8_t* base = g.base();
  const uint32_t profile = Load32(base, engine);
  if (!Plausible(profile)) return false;
  const uint32_t str = g.Alloc(0x20);
  g.Call(sub_82405E38, {str, profile});
  const uint32_t size = Load32(base, str + 0x10);
  const uint32_t capacity = Load32(base, str + 0x14);
  const uint32_t data = capacity >= 16 ? Load32(base, str) : str;
  const bool ok = Plausible(data) && size <= 64;
  if (ok) prefix->assign(reinterpret_cast<const char*>(base + data), size);
  g.Call(sub_82334380, {str, 1, 0});
  return ok;
}

// The game's progress on the (first) rule of a test value: BadgeTitleProgress.CurrentProgress, 0 without a
// row, -1 when it cannot be read.
int RuleProgress(Guest& g, uint32_t engine, uint32_t value) {
  uint8_t* base = g.base();
  const uint32_t tables = Load32(base, kRuleTables);
  const uint32_t table = Plausible(tables) ? Load32(base, tables) : 0;
  if (!Plausible(table)) return -1;
  const uint32_t head = Load32(base, table + value * 16 + kRuleMapHead);
  if (!Plausible(head)) return -1;
  const uint32_t iterator = g.Alloc(8);
  Store32(base, iterator, Load32(base, head));
  for (int i = 0; i < 256; ++i) {
    const uint32_t node = Load32(base, iterator);
    if (node == head || !Plausible(node)) break;
    if (Load32(base, node + kRuleNodeValue) == value) {
      std::string prefix;
      if (!Prefix(g, engine, &prefix)) return -1;
      const int progress =
          QueryInt(g,
                   "SELECT CurrentProgress FROM " + prefix + "BadgeTitleProgress WHERE RuleId=" +
                       std::to_string(int32_t(Load32(base, node + kRuleNodeId))),
                   "CurrentProgress");
      return progress < 0 ? 0 : progress;
    }
    g.Call(sub_823AF390, {iterator});
  }
  return -1;
}

// A Hot Lap lap that counts for Time Attacker or Drifting Star: the game's rule gets it, and FM4ever's copy
// of the count (the laps, and the rule's progress after this one) goes to the writer at once.
void CountHotLap(Guest& g, uint32_t engine, uint32_t value, LapCount Progress::*count, const char* title) {
  if (!Plausible(engine) || !g.base()[engine + kEngineReady]) {
    REXLOG_INFO("[achievements] {}: lap not counted, no profile loaded", title);
    return;
  }
  Count(g, engine, value, PlainContext(g));
  Step("rule push");
  const int game = RuleProgress(g, engine, value);
  Step("progress read");
  const fs::path folder = ProfileFolder();
  if (folder.empty()) {
    REXLOG_INFO("[achievements] {}: lap counted (the game's progress {})", title, game);
    return;
  }
  LapCount c;
  {
    std::lock_guard lock(g_mutex);
    Progress& progress = ProgressOf(folder);
    CountLap(progress.*count, game);
    c = progress.*count;
    SaveProgress(folder, progress);
  }
  Step("FM4ever's count");
  REXLOG_INFO("[achievements] {}: lap counted, {} since FM4ever counts them; the game's progress {} of 10", title,
              c.laps, game);
}

// Born Competitor: the environment of the track a lap beat a ghost on, kept; the award once every disc
// environment is in.
void EnvironmentDone(Guest& g, uint32_t engine, uint32_t track) {
  const int environment = TrackColumn(g, track, "EnvironmentId");
  Step("environment read");
  if (environment < 0 || !IsDiscEnvironment(uint32_t(environment))) return;
  const fs::path folder = ProfileFolder();
  if (folder.empty()) return;
  bool added, all;
  size_t done = 0;
  {
    std::lock_guard lock(g_mutex);
    Progress& progress = ProgressOf(folder);
    added = progress.environments.insert(uint32_t(environment)).second;
    if (added) SaveProgress(folder, progress);
    for (uint32_t id : kDiscEnvironments) done += progress.environments.count(id);
    all = AllDiscEnvironments(progress.environments);
  }
  Step("FM4ever's environments");
  if (added) {
    REXLOG_INFO("[achievements] best-lap ghost beaten in environment {}: {} of {}", environment, done,
                std::size(kDiscEnvironments));
  }
  if (all) Award(g, engine, kBornCompetitor, "the ghost beaten in every environment");
}

// At profile load: the Hot Lap progress the profile lost (laps driven after its last save) back into the
// game's rule.
void RestoreHotLapCount(Guest& g, uint32_t engine, uint32_t value, const LapCount& c, const char* title) {
  if (!c.laps && !c.progress) return;
  const int game = RuleProgress(g, engine, value);
  if (game < 0) {
    REXLOG_INFO("[achievements] {}: the game's progress could not be read", title);
    return;
  }
  const uint32_t lost = Restore(c, game);
  REXLOG_INFO("[achievements] {}: {} lap(s) counted by FM4ever, the game's progress {} of 10 (expected {}){}", title,
              c.laps, game, c.progress, lost ? ", the difference pushed back" : "");
  if (lost) Count(g, engine, value, PlainContext(g), lost);
}

// A race's end, noted when the game ends it and pushed into the rules later (GitHub issue 50). With a
// big profile every statement the game runs while a race is loaded pays for the race-time database's
// blocks, and the game's own race-end statements already make that frame long (about a second on the
// reporter's profile); FM4ever's track read, award and rule pushes added 46-130 ms to it. The facts
// that belong to the moment (the rule context the game builds from the race, the race settings, the
// controller in use) are taken at the end; the statements run on the game's thread at the first frame
// after the screen the race ended on has gone (the loading screen after the results, or the career's
// next screen), or before a profile save that comes first, so the progress is in the save that follows
// the race as before. The rules, the counts and the awards are the same; only their moment moves.
struct PendingRaceEnd {
  bool pending = false;
  uint32_t engine = 0;
  bool won = false;
  bool keyboard_or_wheel = false;
  uint8_t context[0x20] = {};
  bool have_settings = false;
  RaceFacts race;
  uint32_t track = 0;
  uint32_t scene = 0;          // the screen the race ended on
  bool scene_changed = false;  // a frame has seen the next screen (the statements run at the one after)
  Clock::time_point at;
  std::thread::id thread;
};
PendingRaceEnd g_race_end;  // the game's thread only

void RaceEnded(PPCContext& ctx, uint8_t* base, uint32_t engine, bool won) {
  if (GameMode(base) == kModeMultiplayer || !Plausible(engine) || !base[engine + kEngineReady]) return;
  // A Hot Lap ends by its lap count (a point-to-point one after its run; a circuit's
  // when a number is chosen; UNLIMITED, its default, never ends) as a race does, alone
  // on the track: not a race against the AI. Its laps count through the ghost (below).
  if (GameMode(base) == kModeHotLap) return;
  g_engine = engine;
  Guest g(ctx, base);
  // The rule context as the original builds it (sub_823DC790: five -1 words, the hired-driver byte 0); a read of
  // the race's state, no statement.
  const uint32_t context = g.Alloc(0x20);
  for (uint32_t i = 0; i < 5; ++i) Store32(base, context + 4 * i, 0xFFFFFFFFu);
  base[context + kContextHiredDriver] = 0;
  g.Call(sub_823C3428, {engine, context});
  if (base[context + kContextHiredDriver]) {
    REXLOG_INFO("[achievements] race ended with a hired driver: the offline rules are not fed");
    return;
  }
  PendingRaceEnd p;
  p.pending = true;
  p.engine = engine;
  p.won = won;
  p.keyboard_or_wheel = KeyboardOrWheel();
  std::memcpy(p.context, base + context, sizeof(p.context));
  if (const uint32_t settings = RaceSettings(base)) {
    p.have_settings = true;
    p.race.scoring_type = base[settings + kSettingsScoringType];
    p.race.force_off_place = base[settings + kSettingsForceOffPlace] != 0;
    p.race.player_buckets = base[settings + kSettingsBuckets];
    p.race.group_by_bucket = base[settings + kSettingsGroupByBucket] != 0;
    p.track = Load32(base, settings + kSettingsTrack);
  }
  p.scene = fm4::stutter::CurrentScene();
  p.at = Clock::now();
  p.thread = std::this_thread::get_id();
  g_race_end = p;
}

// The noted race end's statements (the game's thread). `when` says what let them run, for the log.
void RunRaceEnd(PPCContext& ctx, uint8_t* base, const char* when) {
  const PendingRaceEnd p = g_race_end;
  g_race_end.pending = false;
  if (!Plausible(p.engine) || !base[p.engine + kEngineReady]) {
    REXLOG_INFO("[achievements] race end not counted: the profile was unloaded before {}", when);
    return;
  }
  LapTimer timer("race-end work", base);
  Guest g(ctx, base);
  const uint32_t context = g.Alloc(0x20);
  std::memcpy(base + context, p.context, sizeof(p.context));
  if (p.keyboard_or_wheel) Award(g, p.engine, kLookMaNoController, "a race finished with the keyboard or a wheel");
  if (!p.have_settings) return;
  RaceFacts race = p.race;
  race.ribbon = TrackColumn(g, p.track, "RibbonConfiguration");
  Step("track read");
  const std::vector<uint32_t> kinds = CompletedValues(race);
  REXLOG_INFO("[achievements] race ended: car {}, track {} (ribbon {}), scoring {}, place {}, buckets {}{}, {}; "
              "{}; counted {:.1f} s after the race's end, {}",
              int32_t(Load32(base, context)), p.track, race.ribbon, race.scoring_type,
              race.force_off_place ? "hidden" : "shown", race.player_buckets,
              race.group_by_bucket ? " grouped" : "", p.won ? "won" : "not won",
              PositionRace(race) ? "a race against the AI" : "a solo event: not counted",
              std::chrono::duration<double>(Clock::now() - p.at).count(), when);
  if (!PositionRace(race)) return;
  if (p.won) Count(g, p.engine, kRacesWonOnline, context);
  for (uint32_t value : kinds) Count(g, p.engine, value, context);
  Step("rule pushes");
}

// The game's thread, once a frame: the noted race end once the screen it ended on has gone, a frame later.
void MaybeRunRaceEnd(PPCContext& ctx, uint8_t* base) {
  if (!g_race_end.pending || std::this_thread::get_id() != g_race_end.thread) return;
  if (!g_race_end.scene_changed) {
    if (fm4::stutter::CurrentScene() != g_race_end.scene) g_race_end.scene_changed = true;
    return;
  }
  RunRaceEnd(ctx, base, "the frame after the next screen came");
}

void ProfileLoaded(PPCContext& ctx, uint8_t* base, uint32_t engine) {
  if (!Plausible(engine) || !base[engine + kEngineReady]) return;
  g_engine = engine;
  g_loaded_at = Clock::now().time_since_epoch().count();
  const fs::path folder = ProfileFolder();
  if (folder.empty()) return;
  Guest g(ctx, base);
  Progress progress;
  bool new_day = false;
  {
    std::lock_guard lock(g_mutex);
    Progress& cached = ProgressOf(folder);
    new_day = cached.days.insert(Today()).second;
    if (new_day) SaveProgress(folder, cached);
    progress = cached;
  }
  if (new_day) REXLOG_INFO("[achievements] the game started on {} different day(s)", progress.days.size());
  if (progress.days.size() >= kDaysNeeded) Award(g, engine, kDailyRewards, "started on five different days");
  RestoreHotLapCount(g, engine, kCompleteTimed, progress.timed, "Time Attacker");
  RestoreHotLapCount(g, engine, kCompleteDrift, progress.drift, "Drifting Star");
  if (AllDiscEnvironments(progress.environments)) {
    Award(g, engine, kBornCompetitor, "the ghost beaten in every environment");
  }
  if (REXCVAR_GET(fm4_unlock_unicorns)) {
    REXLOG_INFO("[achievements] former unicorns kept for Unicorn Hunter: {}",
                QueryInt(g, "SELECT COUNT(*) AS N FROM FM4ever_Unicorns", "N"));
  }
  std::error_code ec;
  if (fs::exists(folder / kImportMarker, ec)) Award(g, engine, kForzaFaithful, "a career imported from the Xbox 360");
}

// A Hot Lap lap offered to the session best, with the two ghosts as they were before the offer.
struct HotLapOffer {
  bool clean = false;
  double time = 0.0;
  BestLap saved, session;
};

// The steps a Hot Lap line crossing left (LapStep), for the game's thread to run one a frame.
struct PendingStep {
  LapStep step;
  uint32_t engine;
  bool has_track;  // the race settings were there at the line
  uint32_t track;
};
std::mutex g_steps_mutex;
std::deque<PendingStep> g_steps;            // under g_steps_mutex
std::atomic<bool> g_steps_waiting{false};
Clock::time_point g_front_since;            // the game's thread: when the first step started waiting
int g_front_busy_frames = 0;                // the game's thread: frames it found the database held
// How long a step waits for the game's database to be free before it runs anyway (and waits on it as the
// line did): the unlock then comes at most this much after the line.
constexpr auto kMostDatabaseWait = std::chrono::milliseconds(800);

void QueueSteps(const std::vector<LapStep>& steps, uint32_t engine, bool has_track, uint32_t track) {
  if (steps.empty()) return;
  std::lock_guard lock(g_steps_mutex);
  if (g_steps.empty()) {
    g_front_since = Clock::now();
    g_front_busy_frames = 0;
  }
  for (LapStep s : steps) g_steps.push_back({s, engine, has_track, track});
  g_steps_waiting.store(true, std::memory_order_release);
}

void RunStep(Guest& g, const PendingStep& s) {
  switch (s.step) {
    case LapStep::kAwardNoController:
      Award(g, s.engine, kLookMaNoController, "a Hot Lap lap with the keyboard or a wheel");
      break;
    case LapStep::kCountTimed:
      CountHotLap(g, s.engine, kCompleteTimed, &Progress::timed, "Time Attacker (a clean lap time)");
      break;
    case LapStep::kAwardRivals:
      Award(g, s.engine, kRivalsShootout, "the best-lap ghost beaten in Hot Lap");
      break;
    case LapStep::kEnvironment:
      if (s.has_track) EnvironmentDone(g, s.engine, s.track);
      break;
    case LapStep::kCountDrift:
      CountHotLap(g, s.engine, kCompleteDrift, &Progress::drift, "Drifting Star (5,000+ drift points)");
      break;
  }
}

// The game's thread, once a frame after the main loop's step: the first waiting step, once the game's
// database is free (another thread holding it would make the game wait for it, as at the line).
void RunPendingStep(PPCContext& ctx, uint8_t* base) {
  if (!g_steps_waiting.load(std::memory_order_acquire)) return;
  PendingStep s;
  double waited_ms;
  int busy_frames;
  {
    std::lock_guard lock(g_steps_mutex);
    if (g_steps.empty()) {
      g_steps_waiting = false;
      return;
    }
    const Clock::time_point now = Clock::now();
    if (DatabaseBusy(base) && now - g_front_since < kMostDatabaseWait) {
      ++g_front_busy_frames;
      return;
    }
    s = g_steps.front();
    g_steps.pop_front();
    waited_ms = Ms(now - g_front_since);
    busy_frames = g_front_busy_frames;
    g_front_since = now;
    g_front_busy_frames = 0;
    g_steps_waiting.store(!g_steps.empty(), std::memory_order_release);
  }
  LapTimer timer(LapStepName(s.step), base);
  if (REXCVAR_GET(fm4_debug_hot_lap_timing) || REXCVAR_GET(fm4_debug_hot_lap_test) > 0) {
    REXLOG_INFO("[achievements] {}: run {:.1f} ms after its turn came ({} frame(s) with the database held)",
                LapStepName(s.step), waited_ms, busy_frames);
  }
  Guest g(ctx, base);
  RunStep(g, s);
}

void HotLapLap(uint8_t* base, const HotLapOffer& lap) {
  LapTimer timer("Hot Lap lap-line work", base);
  const Ghost beaten = GhostBeaten(lap.clean, lap.time, lap.saved, lap.session);
  const bool beat = beaten != Ghost::kNone;
  const char* verdict = beaten == Ghost::kSaved     ? "the saved best-ever ghost beaten"
                        : beaten == Ghost::kSession ? "the session's best-lap ghost beaten"
                        : !lap.saved.shown && !lap.session.shown ? "no ghost on the track to beat"
                                                                 : "not beaten";
  REXLOG_INFO("[achievements] Hot Lap lap {} {} ({:.3f} s); ghosts: saved best-ever {}, session best {}; {}",
              LapTimeText(lap.time), lap.clean ? "clean" : "dirty", lap.time, GhostText(lap.saved),
              GhostText(lap.session), verdict);
  Step("log");
  const bool keyboard_or_wheel = KeyboardOrWheel();
  Step("controller");
  const uint32_t settings = RaceSettings(base);
  QueueSteps(LapSteps(keyboard_or_wheel, lap.clean, lap.time, beat), g_engine, settings != 0,
             settings ? Load32(base, settings + kSettingsTrack) : 0);
  Step("queued");
}

// A Hot Lap lap's drift score (the slot 3 offer): Drifting
// Star at 5,000 points or more. Every lap's score is logged.
void HotLapDrift(uint8_t* base, double points, bool clean) {
  LapTimer timer("Hot Lap drift-score work", base);
  const bool counts = DriftLap(points);
  REXLOG_INFO("[achievements] Hot Lap lap drift score {:.0f} ({}); {}", points, clean ? "clean" : "dirty",
              counts ? "5,000 or more: counts for Drifting Star" : "under 5,000");
  QueueSteps(DriftSteps(points), g_engine, false, 0);
}

// fm4_debug_hot_lap_test: made-up clean Hot Lap laps through the lap line's path, on the game's thread, without
// driving one. The first half count for Time Attacker only (the reporter's case of GitHub issue 25); the rest
// also beat a saved ghost that was on the track (its video's case: Rivals Shootout and the environment too).
// Each lap is offered with a drift score of 0, as a lap without drifting is.
void HotLapTest(uint8_t* base) {
  constexpr int kLaps = 8;
  constexpr double kGap = 2.0;
  static int next = 0;
  const int after = REXCVAR_GET(fm4_debug_hot_lap_test);
  const int64_t loaded = g_loaded_at.load();
  if (after <= 0 || !loaded || next >= kLaps) return;
  const double since =
      std::chrono::duration<double>(Clock::now().time_since_epoch() - Clock::duration(loaded)).count();
  if (since < after + kGap * next) return;
  HotLapOffer lap;
  lap.clean = true;
  lap.time = 60.0 - next;
  if (next >= kLaps / 2) lap.saved = BestLap{true, true, 61.0, true};
  ++next;
  REXLOG_INFO("[achievements] test lap {} of {} (fm4_debug_hot_lap_test)", next, kLaps);
  HotLapLap(base, lap);
  HotLapDrift(base, 0.0, true);
}

// A save of a load / save popup went through: Show Off when it was a replay.
void SaveWritten(PPCContext& ctx, uint8_t* base, uint32_t popup, uint32_t result) {
  const uint32_t vtable = Load32(base, popup);
  if (vtable != kReplayPopupVtable) return;
  if (!ReplaySaved(vtable, result)) {
    REXLOG_INFO("[achievements] replay save not closed as saved (result {})", result);
    return;
  }
  Guest g(ctx, base);
  Award(g, g_engine, kShowOff, "a replay saved");
}

}  // namespace

void SetProfileFolder(const fs::path& folder) {
  std::lock_guard lock(g_mutex);
  g_profile = folder;
}

void OnFrame(PPCContext& ctx, uint8_t* base) {
  MaybeRunRaceEnd(ctx, base);
  RunPendingStep(ctx, base);
  if (REXCVAR_GET(fm4_debug_hot_lap_test) > 0) HotLapTest(base);
}

void BeforeProfileSave(PPCContext& ctx, uint8_t* base) {
  if (!g_race_end.pending || std::this_thread::get_id() != g_race_end.thread) return;
  RunRaceEnd(ctx, base, "before a profile save");
}

void FlushFiles() {
  TextFileWriter* const writer = g_writer.load();
  if (writer && !writer->Flush(std::chrono::seconds(2))) {
    REXLOG_WARN("[achievements] FM4ever-achievements.txt still being written at the close");
  }
}

std::string FormerUnicornsSql(const std::string& not_arcade) {
  return "CREATE TABLE IF NOT EXISTS FM4ever_Unicorns (Id INTEGER PRIMARY KEY);\r\n"
         "INSERT OR IGNORE INTO FM4ever_Unicorns SELECT Id FROM Data_Car WHERE IsUnicorn<>0 AND "
         "MediaName<>'NUL_Car_00'" +
         not_arcade + ";\r\n";
}

int TrackColumnOf(guest::Guest& g, uint32_t track, const char* column) { return TrackColumn(g, track, column); }

}  // namespace fm4::offline_achievements

using namespace fm4::offline_achievements;

REX_HOOK_RAW(sub_823DC790) {
  const uint32_t engine = ctx.r3.u32;
  const bool won = (ctx.r4.u32 & 0xFF) == 1;
  __imp__sub_823DC790(ctx, base);
  RaceEnded(ctx, base, engine, won);
}

REX_HOOK_RAW(sub_823DE708) {
  const uint32_t engine = ctx.r3.u32;
  __imp__sub_823DE708(ctx, base);
  ProfileLoaded(ctx, base, engine);
}

REX_HOOK_RAW(sub_824902E0) {
  const uint32_t manager = ctx.r3.u32;
  const bool hot_lap = GameMode(base) == kModeHotLap && Plausible(manager);
  const bool hot_lap_lap = hot_lap && ctx.r4.u32 == kGhostSessionBest;
  // The same lap's drift score, offered next to the session's best drift lap.
  const bool hot_lap_drift = hot_lap && ctx.r4.u32 == kGhostSessionDrift;
  const bool clean = (ctx.r6.u32 & 0xFF) != 0;
  const double value = ctx.f1.f64;
  HotLapOffer lap;
  if (hot_lap_lap) {
    lap.clean = clean;
    lap.time = value;
    lap.saved = ReadGhost(base, manager, kGhostSavedBest);
    lap.session = ReadGhost(base, manager, kGhostSessionBest);
  }
  __imp__sub_824902E0(ctx, base);
  if (hot_lap_lap) HotLapLap(base, lap);
  if (hot_lap_drift) HotLapDrift(base, value, clean);
}

// The ghosts put on the track: sub_8247C510 first takes slots 2, 3, 5 and 6 off (sub_8293FCF0 on each
// recording), then sets them again through sub_8247C478.
REX_HOOK_RAW(sub_8247C510) {
  const uint32_t manager = ctx.r3.u32;
  g_ghost_manager = manager;
  for (uint32_t slot : {2u, 3u, 5u, 6u}) g_ghost_on_track[slot] = 0;
  __imp__sub_8247C510(ctx, base);
}

// One slot: its recording played when the switch or the slot's + 0x42 is set, else taken off; nothing
// without a recording.
REX_HOOK_RAW(sub_8247C478) {
  const uint32_t manager = ctx.r3.u32, slot = ctx.r4.u32;
  const bool on = (ctx.r5.u32 & 0xFF) != 0;
  if (Plausible(manager) && slot < kGhostSlots) {
    const uint32_t at = manager + slot * kGhostSlotSize;
    const uint32_t recording = Load32(base, at + kGhostSlotRecording);
    if (recording) {
      const bool plays = on || base[at + kGhostSlotWholeRace] != 0;
      if (manager == g_ghost_manager) g_ghost_on_track[slot] = plays ? recording : 0;
      if ((slot == kGhostSessionBest || slot == kGhostSavedBest) && GameMode(base) == kModeHotLap) {
        REXLOG_INFO("[achievements] Hot Lap ghost {} ({}): {} (the game's ghost switch {})",
                    slot == kGhostSavedBest ? "saved best-ever" : "session best",
                    LapTimeText(LoadDouble(base, at + kGhostSlotTime)), plays ? "on the track" : "kept off",
                    on ? "on" : "off");
      }
    }
  }
  __imp__sub_8247C478(ctx, base);
}

// A load / save popup's save with every file written (see Show Off above); its result 1 = saved.
REX_HOOK_RAW(sub_825C1E58) {
  const uint32_t record = ctx.r3.u32;
  const uint32_t popup = Plausible(record) ? Load32(base, record + kSavedRecordPopup) : 0;
  __imp__sub_825C1E58(ctx, base);
  if (Plausible(popup)) SaveWritten(ctx, base, popup, ctx.r3.u32);
}

// Unicorn Hunter's count, while the unicorn unlock is in place: the former unicorns' table. The career race
// setup's field query is formatted here too (ENHANCEMENTS > GRID SIZE, game\grid_size.cpp).
REX_HOOK_RAW(sub_8235E110) {
  fm4::grid_size::OnSetupQueryFormat(ctx, base);
  if (ctx.r4.u32 == kUnicornQuery && REXCVAR_GET(fm4_unlock_unicorns)) {
    uint32_t text = g_unicorn_query;
    if (!text) {
      Guest g(ctx, base);
      text = g.Call(sub_82853370, {uint32_t(sizeof(kUnicornQueryText))});
      if (text) {
        std::memcpy(base + text, kUnicornQueryText, sizeof(kUnicornQueryText));
        uint32_t none = 0;
        if (g_unicorn_query.compare_exchange_strong(none, text)) {
          REXLOG_INFO("[achievements] Unicorn Hunter counts the former unicorns (FM4ever_Unicorns)");
        } else {
          text = none;  // another thread's copy
        }
      }
    }
    if (text) ctx.r4.u64 = text;
  }
  __imp__sub_8235E110(ctx, base);
}
