// The arcade cars' unlock; see arcade_cars.h.
//
// Guest pieces (default.xex 0.0.4.8, FM4ever's own analysis):
//   [0x82DC3828]  the front end's game object; +0x10 the game mode (sub_8251BA08 returns its address).
//                 The free-play modes (sub_824B4708): 5-8, 0x1A, 0x21-0x23.
//   CCarSelect    (vtable 0x820346B4) the car select of Quick Race's manufacturer select (seen in game:
//                 mode select > FREE PLAY > QUICK RACE > a make) and of the dealership. Slot 62
//                 sub_8250D230 builds its list with sub_823AA770 (sprintf of SQL, hooked in makes.cpp)
//                 and the format 0x82033658
//                   SELECT %s *, ... FROM Drivable_Data_Car AS Garage WHERE %s %s ORDER BY %s
//                 whose third argument (r7) is the filter 0x820337E4
//                   " AND IsUnicorn=0 AND IsCarVisible(ModelId) "
//                 (0x82033810 "... IsCarInstalledAndPurchased(ModelId)" instead when only owned cars
//                 count: not changed). Slot 0 sub_82516AD8 its events (this, event, list, data):
//                 event 1 the cursor moved (sub_824FC670 shows the car), event 2 a car chosen (A):
//                 the list's data source is the virtual +0x4 of the object at list - 8 + 0x6C, the
//                 row its virtual +0x8 (source, data, 0), and a row's virtual +0x14 (row, column
//                 name) an integer column; "ModelId" (0x8201E5A4) is the car (= Data_Car.Id).
//   CNatalCarSelect (vtable 0x8203B254) the other car select (Autovista, Kinect, and in free play
//                 a make's cars by sub_8255D9B8's format 0x8203BC68 "... WHERE MakeID = %d AND
//                 IsUnicorn=0 AND IsCarVisible(Id) ...", formatted by sub_824EA308, snprintf 0x500):
//                 changed the same way in case a free-play mode lists cars there.
//   CSplash       (vtable 0x82046AD4; the title "Press A to start the game" and the mode select)
//                 its update, slot 2 sub_82601050, goes to the attract movie (scene 6) once its
//                 idle stopwatch at +0x180 passes 20 s (0x820455B0 = 20.0; sub_822D8DF8 = seconds
//                 since the stopwatch's start, sub_822D5478 restarts it). On the mode select its
//                 input (slot 9, sub_82617698) restarts the stopwatch on every press it takes; on the
//                 title (nobody signed in) it reads only A and B, so the title goes after 20 s
//                 whatever is pressed (measured: 20 s from the title coming up, with D-pad and
//                 bumper presses in between).
// The codes are read only while the title is up; a sequence the title leaves mid-way is
// dropped. Each correct press of a code restarts the title's stopwatch, as the mode select
// does with its presses, so the attract movie never cuts in while a code is being entered.
// Once a game's code is entered, in the free-play modes the lists' "IsUnicorn=0" reads
// "(IsUnicorn=0 OR ModelId IN (<the game's cars>))": the unlocked cars are listed with the
// make's own, in the game's order. The dealership (career modes) and every other list keep the
// game's filter. A list is built each time a make is opened, so the cars show from the next
// one opened, without a restart. When an unlocked arcade car is chosen there (A), its call
// plays (the announcer's "McLaren F1!", only when the car is selected, not on the cursor).
#include "game/arcade_cars.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>  // PlaySound: the voices
#else
#include "app/win32_shim.h"
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xmemory.h>

#include "app/arcade_code.h"
#include "app/host_input.h"
#include "app/quit_dialog.h"
#include "game/guest_call.h"
#include "game/quit_game.h"
#include "app/path_text.h"

REXCVAR_DECLARE(bool, audio_mute);  // the SDK's

REX_EXTERN(__imp__sub_824EA308);  // snprintf into 0x500 bytes (out, format, ...)
REX_EXTERN(__imp__sub_82516AD8);  // CCarSelect: its events (this, event, list, data)
REX_EXTERN(sub_822D5478);         // a stopwatch: restart (stopwatch)

namespace fm4::arcade_cars {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr const char* kFolder = "FM4ever";         // in each arcade car package
constexpr const char* kUnlocksFile = "FM4ever-arcade.txt";  // in the profile's saves folder

constexpr uint32_t kMakeCarsQuery = 0x8203BC68;  // CNatalCarSelect: a make's cars
constexpr uint32_t kCarListQuery = 0x82033658;   // CCarSelect: the car list
constexpr uint32_t kCarListFilter = 0x820337E4;  // " AND IsUnicorn=0 AND IsCarVisible(ModelId) "
constexpr uint32_t kFrontEnd = 0x82DC3828;
constexpr uint32_t kSplashIdleWatch = 0x180;  // CSplash: the stopwatch of its 20 s to the attract movie

// The two codes' games: the registry's "unlock" names, and for the log.
struct Game {
  const char* name;
  const char* title;
};
constexpr Game kGames[] = {{"scud", "SCUD RACE"}, {"daytona", "DAYTONA USA"}};
constexpr int kGameCount = 2;

int GameIndex(std::string_view name) {
  for (int i = 0; i < kGameCount; ++i) {
    if (name == kGames[i].name) return i;
  }
  return -1;
}

struct Car {
  int game = -1;
  uint32_t id = 0;
  fs::path folder;  // the package's FM4ever folder
  bool call = false, unlock = false;
};

std::vector<Car> g_cars;  // written once by Scan, before the game runs

std::mutex g_profile_mutex;
fs::path g_profile;                   // under g_profile_mutex
std::atomic<uint32_t> g_unlocked{0};  // bit per kGames entry, for the signed-in profile

std::string Trim(std::string s) {
  const auto not_space = [](unsigned char c) { return !std::isspace(c); };
  s.erase(s.begin(), std::find_if(s.begin(), s.end(), not_space));
  s.erase(std::find_if(s.rbegin(), s.rend(), not_space).base(), s.end());
  return s;
}

std::string IdList(uint32_t games) {
  std::string ids;
  for (const Car& car : g_cars) {
    if (car.game >= 0 && (games >> car.game & 1)) ids += (ids.empty() ? "" : ",") + std::to_string(car.id);
  }
  return ids;
}

uint32_t InstalledGames() {
  uint32_t games = 0;
  for (const Car& car : g_cars) games |= 1u << car.game;
  return games;
}

double Now() {
  return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
}

// ---------------------------------------------------------------------------------------------
// The voices: a WAV played with PlaySound from memory, which must stay until it is stopped.

std::mutex g_sound_mutex;
std::vector<uint8_t> g_sound;  // under g_sound_mutex
void PlayWav(const fs::path& path) {
  if (REXCVAR_GET(audio_mute)) {
    REXLOG_INFO("[arcade] voice {} not played (audio_mute)", fm4::PathText(path.filename()));
    return;
  }
  std::vector<uint8_t> wav;
  {
    std::ifstream in(path, std::ios::binary);
    wav.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  if (wav.size() < 44 || std::memcmp(wav.data(), "RIFF", 4) != 0) {
    REXLOG_WARN("[arcade] {} is not a WAV file: not played", fm4::PathText(path));
    return;
  }
  std::lock_guard lock(g_sound_mutex);
  PlaySoundW(nullptr, nullptr, 0);  // the previous one stops before its memory goes
  g_sound = std::move(wav);
  const bool ok = PlaySoundW(reinterpret_cast<LPCWSTR>(g_sound.data()), nullptr,
                             SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
  REXLOG_INFO("[arcade] voice {} {}", fm4::PathText(path), ok ? "playing" : "could not be played");
}

// ---------------------------------------------------------------------------------------------
// The profile's unlocks.

uint32_t LoadUnlocks(const fs::path& folder) {
  uint32_t games = 0;
  std::ifstream in(folder / kUnlocksFile);
  for (std::string line; std::getline(in, line);) {
    const int game = GameIndex(Trim(line));
    if (game >= 0) games |= 1u << game;
  }
  return games;
}

bool SaveUnlocks(const fs::path& folder, uint32_t games) {
  std::error_code ec;
  fs::create_directories(folder, ec);
  const fs::path file = folder / kUnlocksFile, temp = folder / (std::string(kUnlocksFile) + ".tmp");
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    out << "# The arcade cars this profile has unlocked (FM4ever).\n";
    for (int i = 0; i < kGameCount; ++i) {
      if (games >> i & 1) out << kGames[i].name << "\n";
    }
    if (!out) return false;
  }
  fs::rename(temp, file, ec);
  return !ec;
}

void OnCode(arcade_code::Code code) {
  const int game = code == arcade_code::Code::kScud ? 0 : 1;
  const Game& g = kGames[game];
  if (!(InstalledGames() >> game & 1)) {
    // Nothing shows; the voice is the only answer, and without the game's
    // cars there is none.
    REXLOG_INFO("[arcade] {} code entered: no {} car converted; nothing happens", g.name, g.title);
    return;
  }
  const uint32_t games = g_unlocked.fetch_or(1u << game) | (1u << game);
  fs::path profile;
  {
    std::lock_guard lock(g_profile_mutex);
    profile = g_profile;
  }
  const bool saved = !profile.empty() && SaveUnlocks(profile, games);
  REXLOG_INFO("[arcade] {} code entered: cars {} unlocked for this profile ({}{})", g.name, IdList(1u << game),
              saved ? "saved to " : "NOT SAVED", saved ? fm4::PathText(profile / kUnlocksFile) : std::string());
  // The only feedback.
  for (const Car& car : g_cars) {
    if (car.game == game && car.unlock) {
      PlayWav(car.folder / "unlock.wav");
      return;
    }
  }
  REXLOG_INFO("[arcade] no {} confirmation voice converted: unlocked silently", g.name);
}

// ---------------------------------------------------------------------------------------------
// Quick Race's car list.

// The free-play modes whose car select lists a make's cars (sub_824B4708).
bool FreePlayMode(uint32_t mode) {
  return (mode >= 5 && mode <= 8) || mode == 0x1A || (mode >= 0x21 && mode <= 0x23);
}

uint32_t GameMode(uint8_t* base) {
  const uint32_t front = guest::Load32(base, kFrontEnd);
  return front ? guest::Load32(base, front + 0x10) : 0;
}

void LogMode(const char* list, uint32_t mode) {
  static std::mutex m;
  static std::set<std::string> seen;
  std::lock_guard lock(m);
  const std::string key = fmt::format("{} {}", list, mode);
  if (seen.insert(key).second) REXLOG_INFO("[arcade] {} in game mode {}", list, mode);
}

std::mutex g_query_mutex;
std::map<std::pair<uint32_t, std::string>, uint32_t> g_queries;  // (text, ids) -> guest copy

// A guest copy of the text at `text` with its "IsUnicorn=0" as "(IsUnicorn=0 OR <column> IN (<the
// unlocked arcade cars>))", kept for the session (one per text and set of unlocked games); 0 when
// nothing is unlocked or the text is not as expected.
uint32_t WithArcadeCars(uint8_t* base, uint32_t text, const char* column) {
  const std::string ids = IdList(g_unlocked.load());
  if (ids.empty()) return 0;
  std::lock_guard lock(g_query_mutex);
  const auto key = std::make_pair(text, ids);
  auto it = g_queries.find(key);
  if (it != g_queries.end()) return it->second;
  const char* chars = reinterpret_cast<const char*>(base + text);
  std::string query(chars, strnlen(chars, 1024));
  constexpr std::string_view kFilter = "IsUnicorn=0";
  const size_t at = query.find(kFilter);
  uint32_t block = 0;
  if (at == std::string::npos || query.find(kFilter, at + 1) != std::string::npos) {
    REXLOG_WARN("[arcade] the car list's SQL at {:08X} is not as expected; arcade cars not listed", text);
  } else {
    query.replace(at, kFilter.size(), fmt::format("(IsUnicorn=0 OR {} IN ({}))", column, ids));
    block = rex::system::kernel_state()->memory()->SystemHeapAlloc(uint32_t(query.size() + 1));
    if (block) std::memcpy(base + block, query.c_str(), query.size() + 1);
    REXLOG_INFO("[arcade] Quick Race's car lists include the arcade cars {}", ids);
  }
  g_queries[key] = block;
  return block;
}

// The car chosen in the car list (a list row): an unlocked arcade car calls its name.
constexpr uint32_t kModelIdColumn = 0x8201E5A4;  // "ModelId"

void OnCarChosen(PPCContext& ctx, uint8_t* base, uint32_t list, uint32_t data) {
  const uint32_t games = g_unlocked.load();
  if (!games || !list || !FreePlayMode(GameMode(base))) return;
  // The row as the event handler finds it (see the top): the list's data source, then its row.
  guest::Guest g(ctx, base);
  const uint32_t holder = list - 8 + 0x6C;
  const uint32_t source = g.CallVirtual(holder, 0x4, {holder});
  if (!source) return;
  const uint32_t row = g.CallVirtual(source, 0x8, {source, data, 0});
  if (!row) return;
  const uint32_t id = g.CallVirtual(row, 0x14, {row, kModelIdColumn});
  REXLOG_INFO("[arcade] car {} chosen", id);
  for (const Car& car : g_cars) {
    if (car.id == id && (games >> car.game & 1)) {
      if (car.call) PlayWav(car.folder / "call.wav");
      return;
    }
  }
}}  // namespace

void Scan(const fs::path& packages) {
  g_cars.clear();
  std::error_code ec;
  for (const fs::directory_entry& entry : FolderEntries(packages)) {
    const fs::path folder = entry.path() / kFolder;
    std::ifstream in(folder / "arcade.txt");
    if (!in) continue;
    Car car;
    car.folder = folder;
    for (std::string line; std::getline(in, line);) {
      line = Trim(line);
      if (line.empty() || line[0] == '#') continue;
      const size_t eq = line.find('=');
      if (eq == std::string::npos) continue;
      const std::string key = Trim(line.substr(0, eq)), value = Trim(line.substr(eq + 1));
      if (key == "game") car.game = GameIndex(value);
      if (key == "car") car.id = uint32_t(std::strtoul(value.c_str(), nullptr, 10));
    }
    if (car.game < 0 || car.id == 0 || car.id > 0xFFFFFF) {
      REXLOG_WARN("[arcade] {}: not an arcade car's arcade.txt; left out", fm4::PathText(folder / "arcade.txt"));
      continue;
    }
    car.call = fs::is_regular_file(folder / "call.wav", ec);
    car.unlock = fs::is_regular_file(folder / "unlock.wav", ec);
    g_cars.push_back(car);
  }
  std::sort(g_cars.begin(), g_cars.end(), [](const Car& a, const Car& b) { return a.id < b.id; });
  for (int i = 0; i < kGameCount; ++i) {
    const std::string ids = IdList(1u << i);
    if (!ids.empty()) REXLOG_INFO("[arcade] {} cars installed (hidden until the code): {}", kGames[i].name, ids);
  }
}

std::string HideSql() {
  const std::string ids = IdList(~0u);
  return ids.empty() ? std::string() : fmt::format("UPDATE Data_Car SET IsUnicorn=1 WHERE Id IN ({});", ids);
}

std::string NotArcadeCars() {
  const std::string ids = IdList(~0u);
  return ids.empty() ? std::string() : fmt::format(" AND Id NOT IN ({})", ids);
}

void SetProfileFolder(const fs::path& folder) {
  const uint32_t games = LoadUnlocks(folder);
  {
    std::lock_guard lock(g_profile_mutex);
    g_profile = folder;
  }
  g_unlocked = games;
  if (games) {
    REXLOG_INFO("[arcade] this profile has unlocked: {}{}", games & 1 ? "scud " : "", games & 2 ? "daytona" : "");
  }
}

void OnTitleFrame(PPCContext& ctx, uint8_t* base, uint32_t screen) {
  static arcade_code::Reader reader;
  static bool reading = false;
  double up = 0.0;
  // Only while the title itself takes input (not the attract movie it moves on to, the mode select
  // or the quit confirm); a sequence it leaves mid-way is dropped.
  const bool title = screen && quit_game::TitleUp(&up) && !quit_dialog::Active();
  if (!title) {
    if (reading) reader.Reset();
    reading = false;
    return;
  }
  if (!reading) reader.Reset();  // the title came (back) up: a fresh sequence
  reading = true;
  host_input::PadState pad;
  host_input::ReadPads(&pad);
  arcade_code::Input input;
  input.buttons = pad.buttons;
  input.left_trigger = pad.left_trigger;
  input.right_trigger = pad.right_trigger;
  input.left_x = pad.left_x;
  input.left_y = pad.left_y;
  const int step = reader.step();
  const arcade_code::Code code = reader.Feed(Now(), input);
  if (reader.step() > step || code != arcade_code::Code::kNone) {
    // A correct press: the title's idle stopwatch starts again, as the mode select's presses
    // restart it, so the attract movie does not cut a code off.
    guest::Guest g(ctx, base);
    g.Call(sub_822D5478, {screen + kSplashIdleWatch});
  }
  if (code != arcade_code::Code::kNone) OnCode(code);
}

void OnSqlFormat(PPCContext& ctx, uint8_t* base) {
  // CCarSelect's list (sub_8250D230): format 0x82033658, the visibility filter in r7.
  if (ctx.r4.u32 != kCarListQuery || ctx.r7.u32 != kCarListFilter) return;
  const uint32_t mode = GameMode(base);
  LogMode("CCarSelect: a car list", mode);
  if (!FreePlayMode(mode)) return;
  if (const uint32_t filter = WithArcadeCars(base, kCarListFilter, "ModelId")) ctx.r7.u64 = filter;
}

}  // namespace fm4::arcade_cars

// CNatalCarSelect's list SQL (see the top): a make's cars in free play take the unlocked arcade cars.
REX_HOOK_RAW(sub_824EA308) {
  if (ctx.r4.u32 == fm4::arcade_cars::kMakeCarsQuery) {
    const uint32_t mode = fm4::arcade_cars::GameMode(base);
    fm4::arcade_cars::LogMode("CNatalCarSelect: a make's car list", mode);
    if (fm4::arcade_cars::FreePlayMode(mode)) {
      if (const uint32_t query = fm4::arcade_cars::WithArcadeCars(base, ctx.r4.u32, "Id")) ctx.r4.u64 = query;
    }
  }
  __imp__sub_824EA308(ctx, base);
}

// CCarSelect's events (this, event, list, data; see the top): event 2 = a car chosen in the list.
REX_HOOK_RAW(sub_82516AD8) {
  if (ctx.r4.u32 == 2) fm4::arcade_cars::OnCarChosen(ctx, base, ctx.r5.u32, ctx.r6.u32);
  __imp__sub_82516AD8(ctx, base);
}