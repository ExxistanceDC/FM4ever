// The pre-race loading screen's "Conditions" label per layout (track id), from a track pack's sidecar.
//
// Where the label comes from (default.xex 0.0.4.8, from static analysis): the loading screen's model
// builder sub_82569B80 calls sub_82568BB0(model, &description, &icon, &temperature) at 0x8256A268
// (return address 0x8256A26C). sub_82568BB0 reads the race settings - [0x82DC383C] + 0x1BC
// (sub_822DE6F0): the track id at +4, the time-of-day index byte at +8 - and runs "SELECT Description,
// Icon, Temperature FROM EnvironmentTimeOfDay LEFT JOIN Tracks ON Tracks.EnvironmentId =
// EnvironmentTimeOfDay.EnvironmentId WHERE Tracks.id=%d AND EnvironmentTimeOfDay.TimeOfDayIndex=%d"
// (0x8203C548). The label so depends on the layout's environment and the index alone: every layout of
// an environment with one time of day shows that row's Description. The Description is read through
// the recordset's slot 68 (sub_82853978) -> sub_829B7600, which parses the column's number (a string
// id: the table's hash << 16 | the name's key) and hands it to the string-id constructor sub_829B7540
// (r3 the object, r4 the id; it keeps the key and the table the hash names, and the text is looked up
// when drawn). The other caller of sub_82568BB0, sub_8258E8D8, keeps only the temperature and is left
// as it is.
//
// The override: a layout listed in a sidecar gets that string of EnvironmentTimeOfDay.str as its
// label. While the loading screen's call runs, an id of that table given to sub_829B7540 is replaced
// by the listed one (the Description is the only string of that table the call makes); the icon and
// the temperature are the row's. A layout not listed, and every other call, pass straight through.
//
// The sidecar: TimeOfDayLabels.xml in an environment's folder - a content package's loose
// Media\DLCZips\<tag>_pri_65\Media\Tracks\<env>\ (beside its zips, where the host can read it), or the
// game data's Media\Tracks\<env>\ - one entry per layout:
//   <TimeOfDayLabels>
//     <Track Id="<track id>" Description="<string name in EnvironmentTimeOfDay.str>"/>
//   </TimeOfDayLabels>
// A later file's entry wins over an earlier one's (a package's over the disc's). The string itself
// comes with the pack's strings (scripts\data\hzstrings.py, fm3track.port_table_strings).
#include "game/time_of_day_labels.h"

#include <chrono>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <system_error>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/path_text.h"

REX_EXTERN(__imp__sub_82568BB0);  // the loading screen's EnvironmentTimeOfDay query (model, &desc, &icon, &temp)
REX_EXTERN(__imp__sub_829B7540);  // a string-id object (object, table hash << 16 | key)

namespace fm4::time_of_day_labels {
namespace {

constexpr uint32_t kLoadingScreenReturn = 0x8256A26C;  // sub_82569B80's call of sub_82568BB0
constexpr uint32_t kRaceSettings = 0x82DC383C;         // the race settings
constexpr uint32_t kRaceTrackId = 0x1C0;               // u32: the race's track id (layout)

std::mutex g_mutex;  // the folders and the entries
std::filesystem::path g_content, g_game_data;
std::vector<Label> g_labels;
std::chrono::steady_clock::time_point g_scanned{};
bool g_have_scan = false;

// The key the loading screen's call on this thread uses (-1: none).
thread_local int t_key = -1;

uint32_t Load32(const uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, base + a, 4);
  return __builtin_bswap32(v);
}

void ReadSidecar(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return;
  std::stringstream ss;
  ss << in.rdbuf();
  for (const Label& l : ParseLabels(ss.str())) g_labels.push_back(l);
}

// Every sidecar of the game data and the content packages' loose folders (under g_mutex).
void ScanLocked() {
  g_labels.clear();
  std::error_code ec;
  auto tracks_folder = [&](const std::filesystem::path& tracks) {
    if (!std::filesystem::is_directory(tracks, ec)) return;
    for (const auto& env : FolderEntries(tracks)) {
      const std::filesystem::path file = env.path() / "TimeOfDayLabels.xml";
      if (std::filesystem::is_regular_file(file, ec)) ReadSidecar(file);
    }
  };
  if (!g_game_data.empty()) tracks_folder(g_game_data / "Media" / "Tracks");
  if (!g_content.empty() && std::filesystem::is_directory(g_content, ec)) {
    for (const auto& package : FolderEntries(g_content)) {
      const std::filesystem::path zips = package.path() / "Media" / "DLCZips";
      if (!std::filesystem::is_directory(zips, ec)) continue;
      for (const auto& loose : FolderEntries(zips)) {
        if (loose.is_directory(ec)) tracks_folder(loose.path() / "Media" / "Tracks");
      }
    }
  }
  g_scanned = std::chrono::steady_clock::now();
  g_have_scan = true;
}

// The key for the race's layout, or -1. The sidecars are read again when the last read is more than
// a few seconds old (a pack installed while the game runs; the loading screen is built once a race).
int KeyForRace(const uint8_t* base, uint32_t* track) {
  const uint32_t settings = Load32(base, kRaceSettings);
  if (settings < 0x00100000u || settings >= 0xE0000000u || (settings & 3)) return -1;
  *track = Load32(base, settings + kRaceTrackId);
  std::lock_guard lock(g_mutex);
  if (!g_have_scan || std::chrono::steady_clock::now() - g_scanned > std::chrono::seconds(5)) ScanLocked();
  return KeyFor(g_labels, *track);
}

}  // namespace

void Initialize(const std::filesystem::path& content_packages, const std::filesystem::path& game_data) {
  std::lock_guard lock(g_mutex);
  g_content = content_packages;
  g_game_data = game_data;
  ScanLocked();
  if (!g_labels.empty()) REXLOG_INFO("[time of day labels] {} layout label(s) from the track packs", g_labels.size());
}

}  // namespace fm4::time_of_day_labels

// The loading screen's EnvironmentTimeOfDay query (r3 the model, r4 / r5 / r6 the description, icon and
// temperature out): for a listed layout, its label while the call runs.
REX_HOOK_RAW(sub_82568BB0) {
  using namespace fm4::time_of_day_labels;
  uint32_t track = 0;
  const int key = uint32_t(ctx.lr) == kLoadingScreenReturn ? KeyForRace(base, &track) : -1;
  if (key < 0) {
    __imp__sub_82568BB0(ctx, base);
    return;
  }
  REXLOG_INFO("[time of day labels] track {}: the label is string {:08X}", track, LabelId(uint16_t(key)));
  t_key = key;
  __imp__sub_82568BB0(ctx, base);
  t_key = -1;
}

// A string-id object (r3 the object, r4 the id): an EnvironmentTimeOfDay id replaced during the
// loading screen's call for a listed layout.
REX_HOOK_RAW(sub_829B7540) {
  using namespace fm4::time_of_day_labels;
  if (t_key >= 0 && (ctx.r4.u32 >> 16) == kTableHash) ctx.r4.u64 = LabelId(uint16_t(t_key));
  __imp__sub_829B7540(ctx, base);
}
