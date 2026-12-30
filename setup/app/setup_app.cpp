// FM4ever Setup: the pages. Layout: 1B, a sidebar of pages
// that stays on every visit; 3A, one content list with a group per source;
// the setup look's wording and
// palette.
#include "setup_app.h"

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <set>

#include <imgui_internal.h>  // --shots: a combo's list opened without a click (ImHashStr, OpenPopupEx)

#include "fm4setup/car_fixes.h"
#include "fm4setup/desktop_entry.h"
#include "fm4setup/dlss.h"
#include "fm4setup/fm4_files.h"
#include "fm4setup/ports_record.h"
#include "fm4setup/private_text.h"
#include "fm4setup/process.h"
#include "fm4setup/save360.h"
#include "fm4setup/sha256.h"
#include "fm4setup/steam_shortcuts.h"
#include "fm4setup/studio_kit.h"
#include "fm4setup/uninstall.h"
#include "fm4setup/update_flow.h"
#include "fm4setup/zip.h"
#include "theme.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#else
#include <unistd.h>

#include <cerrno>
#endif

namespace fm4setup {

namespace fs = std::filesystem;
using namespace theme;

namespace {

void OpenFolder(const fs::path& folder);  // below

std::string SizeText(uint64_t bytes) {
  char buf[32];
  if (bytes >= 1000000000ull) std::snprintf(buf, sizeof(buf), "%.2f GB", double(bytes) / 1e9);
  else std::snprintf(buf, sizeof(buf), "%.0f MB", double(bytes) / 1e6);
  return buf;
}

// "2 GB", "600 MB": an estimate, said roughly (what an update copies first).
std::string RoughSize(uint64_t bytes) {
  char buf[32];
  if (bytes >= 1000000000ull) std::snprintf(buf, sizeof(buf), "%.0f GB", double(bytes) / 1e9);
  else std::snprintf(buf, sizeof(buf), "%.0f MB", double(bytes) / 1e6);
  return buf;
}

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// "a", "a and b", "a, b and c".
std::string ListText(const std::vector<std::string>& parts) {
  std::string out;
  for (size_t i = 0; i < parts.size(); ++i) out += (i == 0 ? "" : i + 1 == parts.size() ? " and " : ", ") + parts[i];
  return out;
}

// A converter's line saying it ran out of memory: Python's last traceback line ("MemoryError: ..."), or a car's
// status that quotes it ("FAILED (build): MemoryError: ..."). Not a line that only mentions the name.
bool RanOutOfMemory(const std::string& line) {
  const size_t at = line.find_first_not_of(" \t");
  return (at != std::string::npos && line.compare(at, 11, "MemoryError") == 0) ||
         line.find("): MemoryError") != std::string::npos;
}
// The names of what didn't convert, at most five then "and N more".
std::string NameList(const std::vector<std::string>& names) {
  if (names.size() <= 5) return ListText(names);
  std::vector<std::string> some(names.begin(), names.begin() + 4);
  some.push_back(std::to_string(names.size() - 4) + " more");
  return ListText(some);
}

// "...\data\dlc" for a found file: the last two folders of where it is (the tooltip has the rest).
std::string ShortFolder(const fs::path& file) {
  const fs::path dir = file.parent_path();
  const fs::path last = dir.filename(), before = dir.parent_path().filename();
  if (before.empty()) return PathToUtf8(dir);
  return "\xE2\x80\xA6\\" + PathToUtf8(before) + "\\" + PathToUtf8(last);
}

// Where a found file is: its path, and inside a zip the entry ("Forza 3.zip > Forza 3.iso").
std::string FoundText(const fs::path& path, const std::string& member) {
  return DisplayPath(path) + (member.empty() ? std::string() : " \xE2\x80\xBA " + member);
}

// The game code's line in the install queue.
constexpr const char* kGameCodeLine = "Recompiling FM4 game code";  // the wording

// Weights of the game code's and the cars' lines in the overall bar: their expected time, as bytes
// copied in that time (the copies run at about 100 MB/s). By size they were a sliver, so the bar sat
// near full while they took minutes. Game code: ~85 s recompiling +
// ~108 s compiling on 8 cores; cars: ~10 min reading the sources +
// ~10 s a car.
constexpr uint64_t kBytesPerSecond = 100ull << 20;
uint64_t GameCodeWeight() {
  const double cores = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
  return uint64_t(85.0 + 108.0 * 8.0 / cores) * kBytesPerSecond;
}
// (the LZX decoder in C, the known discs' listings, the tracks staged with the cars; measured on this
// PC): ~130 s reading the sources, ~3.3 s a car.
// Forza Motorsport (2023)'s cars take longer each (fm23car.py with its inner loops in fm4native: 28-33 s a car on this
// PC).
constexpr size_t kNewerCarSeconds = 35;
// Side by side: `jobs` cars at a time, each slower with every core busy (kBusyFactor: 177 cars took 760 s one at
// a time and 186 s 16 at a time beside the game code and the tracks, this PC), never less than one FM2023
// car's time when there is one; and the parts' own start (build-prep, 60 s).
constexpr double kBusyFactor = 3.5;
constexpr double kPrepSeconds = 60.0;
// The converters' peaks the shared budget counts (committed memory measured
// on this PC), with a margin: one car's build-car process with its hzcar.py
// children (130-190 MB), an FM2023 car's fm23car.py (970 MB), an FM3
// track's build (0.7-1.7 GB), Tokyo Circuit's (3 GB), an arcade car's.
constexpr uint64_t kCarJobBytes = 320ull << 20;
constexpr uint64_t kNewerCarJobBytes = 1280ull << 20;
constexpr uint64_t kTrackJobBytes = 2048ull << 20;
constexpr uint64_t kTokyoJobBytes = 3584ull << 20;
constexpr uint64_t kArcadeCarJobBytes = 1024ull << 20;
uint64_t CarsWeight(size_t cars, size_t newer = 0, int jobs = 1) {
  const double one_by_one = 4.0 * double(cars - std::min(cars, newer)) + double(kNewerCarSeconds * newer);
  const double build = jobs <= 1 ? one_by_one
                                 : kPrepSeconds + std::max(newer ? double(kNewerCarSeconds) : 0.0,
                                                           kBusyFactor * one_by_one / jobs);
  return uint64_t(150.0 + build) * kBytesPerSecond;
}
// The ported tracks: reading their files from the player's discs and
// packs (none when the cars' step staged them: RunConversion, kTracksStaged), then each track's build and
// install (measured on this PC), then the names.
constexpr double kTrackStageSeconds = 130.0;
// Only FM1's disc to read (five files, 63 MB; a zipped image takes longer): no FM3 staging.
double TrackStageSeconds(const std::vector<const InventoryTrack*>& tracks) {
  const bool fm3 = std::any_of(tracks.begin(), tracks.end(), [](const InventoryTrack* t) { return t->game != "fm1"; });
  return fm3 ? kTrackStageSeconds : 30.0;
}
uint64_t TrackSeconds(const std::string& key) {
  if (key == "newyork") return 12;
  if (key == "lemansbugatti") return 13;
  if (key == "positano") return 16;
  if (key == "sidewinder") return 16;
  if (key == "crownjewel") return 60;  // Montserrat's FM3 scenery
  // FM1's Tokyo Circuit: 99 s measured on this PC with the track
  // importers' C (410-520 s in Python alone), on one core at 3 GB
  if (key == "tokyo") return 110;
  return 30;
}
// Side by side: `jobs` tracks at a time, never less than the longest one's time (Tokyo Circuit: 127 s beside
// the cars, 106 s alone).
uint64_t TracksWeight(const std::vector<const InventoryTrack*>& tracks, bool staged_with_cars, int jobs = 1) {
  uint64_t s = (staged_with_cars ? 0 : uint64_t(TrackStageSeconds(tracks))) + 10;  // staging, the names (8 s)
  uint64_t sum = 0, longest = 0;
  for (const InventoryTrack* t : tracks) {
    sum += TrackSeconds(t->key);
    longest = std::max(longest, TrackSeconds(t->key));
  }
  s += jobs <= 1 ? sum : std::max(longest * 6 / 5, uint64_t(kBusyFactor * double(sum) / jobs));
  return s * kBytesPerSecond;
}
// The queue line a step's progress belongs to (its name, or the start of it).
size_t QueueIndex(const std::vector<InstallItem>& items, const std::string& prefix) {
  for (size_t k = 0; k < items.size(); ++k) {
    if (items[k].display_name.rfind(prefix, 0) == 0) return k;
  }
  return items.empty() ? 0 : items.size() - 1;
}

// The overall bar's total: every line in the queue (packages by size; the
// game code, cars, tracks and names by their expected time as bytes).
// Taken from the whole queue each time, so a later line counts from the
// start (with no packages queued, the bar full while the tracks built).
uint64_t QueueBytes(const std::vector<InstallItem>& items) {
  uint64_t total = 0;
  for (const InstallItem& it : items) total += it.bytes;
  return total;
}

// The ported cars' names between conversions (hzstrings.py --names-cache, in the saves' folder): a later
// conversion of another game keeps them, and the shared strings pack is rebuilt from them after FM4
// packs are installed (its names sit on FM4's newest string tables; built on older ones it would hide
// the new packs' car names).
constexpr const char* kNamesCache = kNamesCacheName;
constexpr const char* kNamesLine = "Ported cars: updating their names";
// The same step when the shared strings pack brings this player only the make logos (none of the ported content),
// with the career races' extra AI opponents it builds from the installed cars (FM4's packs too)
constexpr const char* kLogosLine = "Manufacturer logos and career opponents";
uint64_t NamesWeight() { return uint64_t(30) * kBytesPerSecond; }

// The cars' staging with the ported tracks' files in it too (convert_sources.py prepare --also-tracks):
// this file in the staging lists the tracks whose files are all there; RunTrackConversion then stages nothing.
constexpr const char* kTracksStaged = "tracks_staged.json";
std::string TrackKeys(const ConvertPlan& plan) {
  std::string keys;
  for (const InventoryTrack* t : plan.tracks) keys += (keys.empty() ? "" : ",") + t->key;
  return keys;
}
bool TracksStaged(const fs::path& marker, const ConvertPlan& plan) {
  std::ifstream f(marker, std::ios::binary);
  if (!f) return false;
  const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  JsonValue v;
  if (!ParseJson(text, v, nullptr) || !v.IsObject()) return false;
  const JsonValue* list = v.Find("tracks");
  if (!list || !list->IsArray()) return false;
  std::set<std::string> have;
  for (const JsonValue& k : list->array) {
    if (k.IsString()) have.insert(k.string);
  }
  return !plan.tracks.empty() && std::all_of(plan.tracks.begin(), plan.tracks.end(),
                                             [&](const InventoryTrack* t) { return have.count(t->key) > 0; });
}

// The converter's build and staging tree reaches 143 characters below <user>\fm4_convert, and its
// scripts open SQLite through file: URIs that an extended-length (\\?\) path breaks, so on Windows
// converting needs a user folder of at most 100 characters (MAX_PATH is 260). A longer one (a
// portable install deep in a folder) converts nothing and says so up front; installing FM4's own
// packs works at any length. Flag it rather than stage elsewhere, so a
// portable install keeps everything in its own folder.
constexpr size_t kMaxConvertUserPath = 100;
bool ConvertPathTooLong(const Layout& layout) {
#ifdef _WIN32
  return DisplayPath(PacksFolder(layout)).size() > kMaxConvertUserPath;
#else
  (void)layout;
  return false;
#endif
}

// Any FM4ever.exe running, from any folder (a shortcut, another copy, the dev tree's: they may share this
// install's saves folder). The arcade step never runs beside one. Looked at once a second.
bool AnyFm4everRunning() {
#ifdef _WIN32
  static uint64_t last = 0;
  static bool running = false;
  const uint64_t now = SDL_GetTicks();
  if (last && now - last < 1000) return running;
  last = now;
  running = false;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return false;
  PROCESSENTRY32W e = {};
  e.dwSize = sizeof(e);
  for (BOOL ok = Process32FirstW(snap, &e); ok && !running; ok = Process32NextW(snap, &e)) {
    running = _wcsicmp(e.szExeFile, L"FM4ever.exe") == 0;
  }
  CloseHandle(snap);
  return running;
#else
  static uint64_t last = 0;
  static bool running = false;
  const uint64_t now = SDL_GetTicks();
  if (last && now - last < 1000) return running;
  last = now;
  running = AnyProcessNamed(kGameExeName);
  return running;
#endif
}

// The first line of setup's own logs: which setup wrote them (FM4ever's one version), so a
// tester's log names its build.
#ifndef FM4EVER_VERSION_STRING
#define FM4EVER_VERSION_STRING ""
#endif
constexpr const char* kSetupVersionLine = "FM4ever Setup " FM4EVER_VERSION_STRING;

// The update checker: where it asks and the page it opens, set in one place
// (setup\CMakeLists.txt, FM4EVER_RELEASES_REPO: the public repository).
#ifndef FM4EVER_RELEASES_API
#define FM4EVER_RELEASES_API ""
#endif
#ifndef FM4EVER_RELEASES_PAGE
#define FM4EVER_RELEASES_PAGE ""
#endif
#ifndef FM4EVER_DEV_TOOLS
#define FM4EVER_DEV_TOOLS 0
#endif
// NVIDIA DLSS: on Windows (D3D12 and Vulkan) and Linux (Vulkan); its frame generation files
// on Windows only.
#if defined(_WIN32) || defined(__linux__)
constexpr bool kDlssHere = true;
#else
constexpr bool kDlssHere = false;
#endif
#ifdef _WIN32
constexpr bool kDlssFrameGenHere = true;
constexpr const char* kDlssFileText = "nvngx_dlss.dll";
#else
constexpr bool kDlssFrameGenHere = false;
constexpr const char* kDlssFileText = "libnvidia-ngx-dlss.so";
#endif
constexpr int kUpdateTimeoutMs = 4000;  // each step: name lookup, connect, send, receive
// Linux: a new AppImage copies a new FM4ever into the install, beside the in-app update.
#ifdef _WIN32
constexpr bool kProgramCopiedIn = false;
#else
constexpr bool kProgramCopiedIn = true;
#endif
// The question and the setting say what goes out: only the request (the player's privacy line).
constexpr const char* kUpdateAskTitle = "Check for new versions of FM4ever?";
// Where setup updates itself (Windows; Linux with libcurl's download functions).
constexpr const char* kUpdateAskTextUpdates =
    "Setup and the game can check GitHub for the latest version when they start. Nothing about you or your PC is "
    "sent, and nothing is downloaded until you press Update in Setup. You can change this in App options.";
constexpr const char* kUpdateSettingTextUpdates =
    "When Setup or the game starts, it can check GitHub, where FM4ever is published, for the latest version. The "
    "game shows a notice on the mode select when there is one. Nothing about you or your PC is sent. Setup "
    "downloads a new version only when you press Update.";
// Linux with the check only: the player downloads the new AppImage and opens it.
constexpr const char* kUpdateAskTextCheckOnly =
    "Setup and the game can check GitHub for the latest version when they start. Nothing about you or your PC is "
    "sent, and nothing is downloaded. You can change this in App options.";
constexpr const char* kUpdateSettingTextCheckOnly =
    "When Setup or the game starts, it can check GitHub, where FM4ever is published, for the latest version. The "
    "game shows a notice on the mode select when there is one. Nothing about you or your PC is sent, and nothing is "
    "downloaded.";
const char* UpdateAskText() { return InAppUpdateAvailable() ? kUpdateAskTextUpdates : kUpdateAskTextCheckOnly; }
const char* UpdateSettingText() { return InAppUpdateAvailable() ? kUpdateSettingTextUpdates : kUpdateSettingTextCheckOnly; }
// When there is no Update now (Linux): how to update by hand.
#ifdef _WIN32
constexpr const char* kUpdateHowText = "";
#else
constexpr const char* kUpdateHowText = "To update, download the new FM4ever Setup AppImage and open it.";
#endif

std::string Plural(int n, const char* one, const char* many) {
  return std::to_string(n) + " " + (n == 1 ? one : many);
}

// In Light's order. Update / Update waiting: installed ported cars or tracks with a newer version.
const char* kLightWords[] = {"Installed", "Found", "Not found", "Not provided", "Update", "Update waiting"};

ImU32 LightColor(Light l) {
  switch (l) {
    case Light::kInstalled: return kGreen;
    case Light::kFound: return kYellow;
    case Light::kUpdate: return kYellow;
    case Light::kNotFound: return kRed;
    default: return kNotProvided;
  }
}

enum class Glyph { kCheck, kDown, kCross, kDash, kPlay, kDot, kBang, kSearch, kNumber, kUpdate };

// A round light with its icon drawn as lines, so it never depends on a font's symbols.
void DrawGlyphCircle(ImDrawList* dl, ImVec2 c, float r, ImU32 color, Glyph g, bool filled,
                     ImU32 ink = kBackground) {
  if (filled) dl->AddCircleFilled(c, r, color, 24);
  else dl->AddCircle(c, r - 1, color, 24, std::max(1.5f, r * 0.16f));
  const ImU32 k = filled ? ink : color;
  const float t = std::max(1.6f, r * 0.2f);
  switch (g) {
    case Glyph::kCheck: {
      ImVec2 p[3] = {{c.x - r * 0.45f, c.y + r * 0.02f}, {c.x - r * 0.12f, c.y + r * 0.35f}, {c.x + r * 0.47f, c.y - r * 0.33f}};
      dl->AddPolyline(p, 3, k, 0, t);
      break;
    }
    case Glyph::kDown:
      dl->AddLine({c.x, c.y - r * 0.5f}, {c.x, c.y + r * 0.42f}, k, t);
      dl->AddLine({c.x - r * 0.38f, c.y + r * 0.05f}, {c.x, c.y + r * 0.45f}, k, t);
      dl->AddLine({c.x + r * 0.38f, c.y + r * 0.05f}, {c.x, c.y + r * 0.45f}, k, t);
      break;
    case Glyph::kCross:
      dl->AddLine({c.x - r * 0.38f, c.y - r * 0.38f}, {c.x + r * 0.38f, c.y + r * 0.38f}, k, t);
      dl->AddLine({c.x + r * 0.38f, c.y - r * 0.38f}, {c.x - r * 0.38f, c.y + r * 0.38f}, k, t);
      break;
    case Glyph::kDash:
      dl->AddLine({c.x - r * 0.4f, c.y}, {c.x + r * 0.4f, c.y}, k, t);
      break;
    case Glyph::kPlay:
      dl->AddTriangleFilled({c.x - r * 0.3f, c.y - r * 0.42f}, {c.x - r * 0.3f, c.y + r * 0.42f}, {c.x + r * 0.45f, c.y}, k);
      break;
    case Glyph::kDot:
      dl->AddCircleFilled(c, r * 0.18f, k);
      break;
    case Glyph::kBang:
      dl->AddLine({c.x, c.y - r * 0.5f}, {c.x, c.y + r * 0.12f}, k, t);
      dl->AddCircleFilled({c.x, c.y + r * 0.42f}, t * 0.7f, k);
      break;
    case Glyph::kSearch:
      dl->AddCircle({c.x - r * 0.1f, c.y - r * 0.1f}, r * 0.32f, k, 16, t);
      dl->AddLine({c.x + r * 0.13f, c.y + r * 0.13f}, {c.x + r * 0.45f, c.y + r * 0.45f}, k, t);
      break;
    case Glyph::kNumber:
      break;
    case Glyph::kUpdate: {
      // a round arrow ("do again"): three quarters of a ring from the right round the bottom and left to the top, its
      // head there pointing on to the right, the gap at the top right
      const float rr = r * 0.42f;
      constexpr float kPi = 3.14159265f;
      dl->PathArcTo(c, rr, 0.0f, 1.5f * kPi - 0.25f, 20);
      dl->PathStroke(k, 0, t);
      const ImVec2 top(c.x - r * 0.06f, c.y - rr);
      dl->AddTriangleFilled({top.x + r * 0.30f, top.y}, {top.x - r * 0.08f, top.y - r * 0.26f}, {top.x - r * 0.08f, top.y + r * 0.26f}, k);
      break;
    }
  }
}

Glyph LightGlyph(Light l) {
  switch (l) {
    case Light::kInstalled: return Glyph::kCheck;
    case Light::kFound: return Glyph::kDown;
    case Light::kNotFound: return Glyph::kCross;
    case Light::kUpdate: return Glyph::kUpdate;
    default: return Glyph::kDash;
  }
}

// A light drawn as a ring rather than filled: the grey ones that ask nothing of the player.
bool LightFilled(Light l) { return l != Light::kNotProvided && l != Light::kUpdateWaiting; }

void FileDialogCallback(void* userdata, const char* const* files, int) {
  if (!files) {  // an error; a cancel is an empty list
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "file dialog: %s", SDL_GetError());
    return;
  }
  std::vector<fs::path> paths;
  for (const char* const* f = files; *f; ++f) paths.push_back(PathFromUtf8(*f));
  if (!paths.empty()) static_cast<SetupApp*>(userdata)->QueuePaths(std::move(paths));
}

// The DLSS line's "Choose nvngx_dlss.dll...": one file, not scanned.
void DlssDialogCallback(void* userdata, const char* const* files, int) {
  if (!files) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "file dialog: %s", SDL_GetError());
    return;
  }
  if (*files) static_cast<SetupApp*>(userdata)->QueueDlssPick(PathFromUtf8(*files));
}

// The frame generation card's "Choose sl.dlss_g.dll...".
void DlssgDialogCallback(void* userdata, const char* const* files, int) {
  if (!files) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "file dialog: %s", SDL_GetError());
    return;
  }
  if (*files) static_cast<SetupApp*>(userdata)->QueueDlssPick(PathFromUtf8(*files), true);
}

// Custom music's "Choose a folder...": one folder, not scanned.
void MusicDialogCallback(void* userdata, const char* const* files, int) {
  if (!files) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "folder dialog: %s", SDL_GetError());
    return;
  }
  if (*files) static_cast<SetupApp*>(userdata)->QueueMusicPick(PathFromUtf8(*files));
}

// The packs folder's "Another folder...".
void PacksDialogCallback(void* userdata, const char* const* files, int) {
  if (!files) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "folder dialog: %s", SDL_GetError());
    return;
  }
  if (*files) static_cast<SetupApp*>(userdata)->QueuePacksPick(PathFromUtf8(*files));
}

// App options' "Choose a zip file...".
void UpdateZipDialogCallback(void* userdata, const char* const* files, int) {
  if (!files) {
    SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "file dialog: %s", SDL_GetError());
    return;
  }
  if (*files) static_cast<SetupApp*>(userdata)->QueueUpdateZip(PathFromUtf8(*files));
}

// The list of packs setup's own folder carries: bin\inventory.json (a release, and the build's copy), else the
// repository's content\inventory.json two folders up (a development tree). An inventory.json an older, flat layout
// left beside the exe is never read: its update removes it.
bool LoadOwnInventory(Inventory& out, std::string* error) {
  if (LoadInventory(BinFolder(ExecutableFolder()) / "inventory.json", out, error)) return true;
  std::string second;
  if (!LoadInventory(ExecutableFolder() / ".." / ".." / "content" / "inventory.json", out, &second)) return false;
  if (error) error->clear();
  return true;
}

// The fixes of FM4's own car models (fm4setup/car_fixes.h): made from the installed FM4 packs, the package
// written only when it differs from the one in place. Quiet: each car's line and any failure go to `log`, nothing is
// an error of what called it (a failure is tried again next time).
void QuietCarFixes(const Layout& layout, const std::function<void(const std::string&)>& log) {
  if (PacksFolderMissing(layout)) {  // Never into a drive that isn't there (or another under its letter)
    log("car fixes: the packs folder isn't there (tried again next time)");
    return;
  }
  CarFixesResult fixes;
  std::string err;
  const bool ok = ApplyCarFixes(layout, &fixes, &err);
  for (const std::string& line : fixes.lines) log("car fixes: " + line);
  if (!ok) log("car fixes: not written (tried again next time): " + err);
  else if (fixes.changed) log(std::string("car fixes: package ") + kCarFixesPackage + " updated");
}

}  // namespace

// ---------------------------------------------------------------------------------- lifetime

SetupApp::SetupApp(SDL_Window* window, float scale, const SetupOptions& options)
    : options_(options), window_(window), scale_(scale) {
  start_ticks_ = SDL_GetTicks();
  // --shots acts as if installed in a scratch folder; the list of packs is always the exe's own.
  const fs::path exe_dir = options.install_dir.empty() ? ExecutableFolder() : PathFromUtf8(options.install_dir);
  // The player's settings file (FM4ever.exe's fm4_user_config default), or a test copy.
  user_config_ = options.user_config.empty() ? exe_dir / "fm4.user.toml" : PathFromUtf8(options.user_config);
  layout_ = ResolveLayout(exe_dir, options.user_override.empty() ? fs::path() : PathFromUtf8(options.user_override),
                          options.user_config.empty() ? fs::path() : user_config_);
  ReloadLayout();  // the packs folder's drive kind and the removable drives with it
  LoadOwnInventory(inv_, &inventory_error_);
  needs_ = ComputePackNeeds(inv_);
  // What setup builds the game code with, next to it.
  kit_ = FindGameBuildKit(ExecutableFolder());
  LoadFonts();

  ImGuiStyle& style = ImGui::GetStyle();
  ImGui::StyleColorsDark(&style);
  style.WindowRounding = 0;
  style.ChildRounding = 8;
  style.FrameRounding = 6;
  style.PopupRounding = 12;
  style.GrabRounding = 4;
  style.ScrollbarRounding = 4;
  style.ScrollbarSize = 10;
  style.WindowBorderSize = 0;
  style.ChildBorderSize = 1;
  style.FrameBorderSize = 1;
  style.FramePadding = ImVec2(16, 8);
  style.ItemSpacing = ImVec2(10, 8);
  ImVec4* c = style.Colors;
  c[ImGuiCol_WindowBg] = V(kBackground);
  c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_PopupBg] = V(kPanel);
  c[ImGuiCol_Border] = V(kLine2);
  c[ImGuiCol_Text] = V(kText);
  c[ImGuiCol_TextDisabled] = V(kDim);
  c[ImGuiCol_FrameBg] = V(kField);
  c[ImGuiCol_Button] = V(kButton);
  c[ImGuiCol_ButtonHovered] = V(Rgb(0x2E2E33));
  c[ImGuiCol_ButtonActive] = V(Rgb(0x38383E));
  c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ScrollbarGrab] = V(kLine2);
  c[ImGuiCol_ScrollbarGrabHovered] = V(Rgb(0x4A4A50));
  c[ImGuiCol_ScrollbarGrabActive] = V(Rgb(0x5A5A60));
  c[ImGuiCol_NavCursor] = V(kAccent);
  c[ImGuiCol_CheckMark] = V(kAccent);
  c[ImGuiCol_FrameBgHovered] = V(Rgb(0x1A1A1D));
  c[ImGuiCol_FrameBgActive] = V(Rgb(0x222225));
  c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.01f, 0.01f, 0.02f, 0.66f);
  base_style_ = style;
  {
    // The text size the player picked (Install folder page), kept with the install.
    const SetupNotes notes = LoadSetupNotes(layout_.paths.user);
    large_text_ = notes.large_text;
    profile_later_ = notes.profile_later;
    update_pref_ = notes.update_check;  // the update checker's answer; the game reads it too
    update_dismissed_ = notes.update_dismissed;
    homespace_off_ = notes.homespace_off;  // homespaces left out or removed: their rows stay unticked
    for (const std::string& key : homespace_off_) unticked_.insert("homespace." + key);
  }
  ApplyStyle();
  LoadProfile();
  LoadRememberedRoots();
  // A new version unzipped into a new folder: the install with the game files, named on Required game files
  earlier_install_ = EarlierInstallWithGame(layout_);
  if (!earlier_install_.empty()) {
    SDL_Log("install: this folder (%s) has no game files; the install in %s has them (a new version unzipped into a new "
            "folder starts over: update that install instead)",
            PathToUtf8(layout_.exe_dir).c_str(), PathToUtf8(earlier_install_).c_str());
  }
  // An earlier update comes before anything else runs: the scan, the arcade step and the rest wait for
  // it. With no .fm4update folder there is nothing to settle, and nothing is written to the install folder.
  std::error_code update_ec;
  if (!options_.no_writes && (options_.finish_update || fs::exists(LongPath(UpdateFolder(exe_dir)), update_ec))) {
    StartUpdateSettle(options_.finish_update ? 30000 : 1000);  // the old setup may still be closing
  } else {
    BeginNormalStart();
  }
}

void SetupApp::BeginNormalStart() {
  if (normal_started_) return;
  normal_started_ = true;
  // The arcade folder for the player's ROM zips, in every install (a new one, a portable one, one an update just
  // settled); never in a development copy. Empty: the arcade step finds nothing in it.
  if (!options_.no_writes && !layout_.from_config && !layout_.user_override) {
    const ConverterFiles conv = FindConverter(ExecutableFolder());
    std::vector<ArcadeCar> cars;
    std::string err, note;
    const bool listed =
        conv.ok() && LoadArcadeRegistry(conv.root / "scripts" / "data" / "arcade_cars.json", cars, &err);
    CreateArcadeFolder(layout_, listed ? &cars : nullptr, &note);
    if (!note.empty()) SDL_Log("%s", note.c_str());
  }
  if (options_.headless_update) return;
  // A move of the packs folder that stopped part way: undone or finished before anything reads the store.
  if (!options_.no_writes) {
    const std::string recovered = RecoverPacksMove(layout_, user_config_);
    if (!recovered.empty()) {
      SDL_Log("%s", recovered.c_str());
      ReloadLayout();
    }
  }
  if (settle_ran_) {
    // The files beside setup may have gone back or forward since the constructor read them.
    std::string why;
    Inventory fresh;
    if (LoadOwnInventory(fresh, &why)) {
      std::lock_guard<std::mutex> lock(mu_);
      state_ = {};
      have_state_ = false;
      inv_ = std::move(fresh);
      inventory_error_.clear();
      needs_ = ComputePackNeeds(inv_);
    }
    kit_ = FindGameBuildKit(ExecutableFolder());
  }
  if (update_pref_ == UpdatePref::kOn) StartUpdateCheck();  // in the background; nothing waits for it
  std::vector<fs::path> roots = remembered_;
  if (!layout_.disc2_packages.empty()) roots.push_back(layout_.disc2_packages);
  if (!layout_.dlc_packages.empty()) roots.push_back(layout_.dlc_packages);
  for (const std::string& r : options_.roots) roots.push_back(PathFromUtf8(r));
  StartScan(roots, false);
  StartPromptPictures();  // beside the scan; PLAY FM4EVER doesn't wait for it
  StartDlssCheck({});  // the DLSS line's light
}

void SetupApp::StartPromptPictures() {
  if (options_.no_writes || prompts_busy_) return;
  if (prompts_worker_.joinable()) prompts_worker_.join();
  prompts_busy_ = true;
  prompts_worker_ = std::thread([this] {
    ComposePromptPictures();
    prompts_busy_ = false;
  });
}

SetupApp::~SetupApp() { Shutdown(); }

// The first step that isn't done: Install folder while the game files aren't installed (a first run
// starts at step 1), then Profile, then Content for a set-up install.
SetupApp::Page SetupApp::StartPage() {
  ContentState st;
  {
    std::lock_guard<std::mutex> lock(mu_);
    st = state_;
  }
  auto installed = [&](const char* id) {
    const SourceState* s = st.Find(id);
    return s && s->light == Light::kInstalled;
  };
  if (!installed("fm4.disc1") || !installed("fm4.disc2") || !installed("fm4.tu8")) return Page::kInstall;
  if (!ProfileOk() && !profile_later_) return Page::kProfile;
  return Page::kContent;
}

// Sizes: Windows' display scaling (DPI) x the text size (Normal
// 1.3, Large 1.5). Fonts are rasterised at the size they are
// drawn (ImGui 1.92), so the text stays crisp at any of them.
void SetupApp::ApplyStyle() {
  text_scale_ = large_text_ ? 1.5f : 1.3f;
  ImGuiStyle& style = ImGui::GetStyle();
  style = base_style_;
  style.ScaleAllSizes(scale_ * text_scale_);
  style.FontScaleDpi = scale_;
  style.FontScaleMain = text_scale_;
  style.FontSizeBase = 15.0f;
}

void SetupApp::SetDpiScale(float scale) {
  if (scale <= 0 || scale == scale_) return;
  scale_ = scale;
  ApplyStyle();
  LoadProfile();
}

void SetupApp::SetLargeText(bool large) {
  if (large == large_text_) return;
  large_text_ = large;
  ApplyStyle();
  LoadProfile();
  SaveSetupPrefs();
}

void SetupApp::Shutdown() {
  cancel_ = true;
  // the arcade step's builds end at once; a last phase already begun (seconds) is finished with the window gone
  if (arcade_busy_ && window_) SDL_HideWindow(window_);
  StopArcade();
  update_preview_cancel_ = true;
  JoinPreview();
  JoinWorker();
  // the controller pictures (seconds at most) are finished with the window gone
  if (prompts_busy_ && window_) SDL_HideWindow(window_);
  if (prompts_worker_.joinable()) prompts_worker_.join();
  dlss_download_cancel_ = true;  // a download from NVIDIA stops at once
  if (dlss_worker_.joinable()) dlss_worker_.join();
  if (steam_worker_.joinable()) steam_worker_.join();
  if (music_count_) music_count_->cancel = true;
  if (music_worker_.joinable()) music_worker_.join();
}

bool SetupApp::CanClose() {
  if ((job_ == Job::kUpdate || job_ == Job::kUpdateCheck) && !worker_done_) {
    UpdateView v;
    {
      std::lock_guard<std::mutex> lock(mu_);
      v = update_view_;
    }
    if (v.building) {
      // As the install's game-code step: it stops at once, what is done is kept, close again to leave.
      cancel_ = true;
      modal_ = {};
      modal_.kind = Modal::Kind::kError;
      modal_.title = "Stopping after this one";
      modal_.text = "Setup is finishing the item it is installing, so nothing is left half installed. "
                    "Close the window again once it has stopped.";
    } else if (job_ == Job::kUpdateCheck || (update_work_ == UpdateWork::kRun && v.stage != UpdateStage::kReplace)) {
      // Before the files are replaced, closing means a cancel; the window closes once it has stopped.
      cancel_ = true;
      update_close_after_ = true;
    }
    // Replacing the files, or putting an earlier update right: a few seconds, held until they are over.
    return false;
  }
  if (job_ == Job::kInstall && !worker_done_) {
    cancel_ = true;
    modal_ = {};
    modal_.kind = Modal::Kind::kError;
    modal_.title = "Stopping after this one";
    modal_.text = "Setup is finishing the item it is installing, so nothing is left half installed. "
                  "Close the window again once it has stopped.";
    return false;
  }
  if (job_ == Job::kUninstall && !worker_done_) {
    modal_ = {};
    modal_.kind = Modal::Kind::kError;
    modal_.title = "Uninstalling";
    modal_.text = "Setup is removing FM4ever. Close the window once it has finished.";
    return false;
  }
  if (job_ == Job::kMovePacks && !worker_done_) {
    // A copy stops at once and leaves the packs where they were; the switch and the removal of the old copy are
    // short and finish first.
    packs_cancel_ = true;
    modal_ = {};
    modal_.kind = Modal::Kind::kError;
    modal_.title = "Moving the optional content";
    modal_.text = "Setup is stopping the move. Your optional content stays where it was until a move is complete. Close the "
                  "window again once it has stopped.";
    return false;
  }
  return true;
}

void SetupApp::SetLogo(ImTextureID tex, int w, int h) {
  logo_ = tex;
  logo_size_ = ImVec2(float(w), float(h));
}

void SetupApp::LoadFonts() {
  ImGuiIO& io = ImGui::GetIO();
  std::string fonts;
#ifdef _WIN32
  char windir[MAX_PATH] = {};
  GetWindowsDirectoryA(windir, MAX_PATH);
  fonts = std::string(windir) + "\\Fonts\\";
#else
  // Linux: the open fonts setup brings in fonts/ beside it (Selawik, which has Segoe UI's metrics, and the
  // DIN-like Barlow for the headings; THIRD-PARTY-NOTICES.txt), else the system's DejaVu.
  fonts = PathToUtf8(ExecutableFolder() / "fonts") + "/";
  const std::string system_fonts = "/usr/share/fonts/TTF/";  // Arch / SteamOS
#endif
  auto load = [&](const char* name) -> ImFont* {
    std::error_code ec;
    if (!fs::exists(fonts + name, ec)) return nullptr;
    return io.Fonts->AddFontFromFileTTF((fonts + name).c_str(), 15.0f);
  };
#ifdef _WIN32
  body_ = load("segoeui.ttf");
  if (!body_) body_ = load("DejaVuSans.ttf");
  if (!body_) body_ = io.Fonts->AddFontDefault();
  bold_ = load("segoeuib.ttf");
  if (!bold_) bold_ = load("DejaVuSans-Bold.ttf");
  if (!bold_) bold_ = body_;
  head_ = load("bahnschrift.ttf");  // Windows' own DIN-like face, close to FM4's headings
  if (!head_) head_ = bold_;
#else
  auto load_system = [&](const char* name) -> ImFont* {
    std::error_code ec;
    if (!fs::exists(system_fonts + name, ec)) return nullptr;
    return io.Fonts->AddFontFromFileTTF((system_fonts + name).c_str(), 15.0f);
  };
  // Selawik 1.01's ellipsis and low double quote are composites whose glyph box covers only their first part, so
  // the rasteriser crops them ("..." drew as "."); those two come from the DejaVu fallback below instead.
  auto load_selawik = [&](const char* name) -> ImFont* {
    static const ImWchar kCroppedGlyphs[] = {0x201E, 0x201E, 0x2026, 0x2026, 0};
    std::error_code ec;
    if (!fs::exists(fonts + name, ec)) return nullptr;
    ImFontConfig cfg;
    cfg.GlyphExcludeRanges = kCroppedGlyphs;
    return io.Fonts->AddFontFromFileTTF((fonts + name).c_str(), 15.0f, &cfg);
  };
  body_ = load_selawik("selawk.ttf");
  if (!body_) body_ = load_system("DejaVuSans.ttf");
  if (!body_) body_ = io.Fonts->AddFontDefault();
  bold_ = load_selawik("selawkb.ttf");
  if (!bold_) bold_ = load_system("DejaVuSans-Bold.ttf");
  if (!bold_) bold_ = body_;
  head_ = load("Barlow-Regular.ttf");
  if (!head_) head_ = bold_;
  // Selawik and Barlow lack characters setup's text uses (the buttons' arrows): DejaVu Sans, merged behind each
  // face, draws only what the face before it has no glyph for. Merged sources keep the face's own line metrics.
  auto merge_fallback = [&](ImFont* font, const char* name) {
    std::string path = fonts + name;
    std::error_code ec;
    if (!fs::exists(path, ec)) path = system_fonts + name;
    if (!font || !fs::exists(path, ec)) return;
    ImFontConfig cfg;
    cfg.MergeMode = true;
    cfg.DstFont = font;
    io.Fonts->AddFontFromFileTTF(path.c_str(), 15.0f, &cfg);
  };
  merge_fallback(body_, "DejaVuSans.ttf");
  if (bold_ != body_) merge_fallback(bold_, "DejaVuSans-Bold.ttf");
  if (head_ != body_ && head_ != bold_) merge_fallback(head_, "DejaVuSans.ttf");
#endif
}

void SetupApp::QueuePaths(std::vector<fs::path> paths) {
  std::lock_guard<std::mutex> lock(mu_);
  for (auto& p : paths) pending_paths_.push_back(std::move(p));
}

void SetupApp::QueueMusicPick(fs::path path) {
  std::lock_guard<std::mutex> lock(mu_);
  music_picked_.push_back(std::move(path));
}

void SetupApp::QueuePacksPick(fs::path path) {
  std::lock_guard<std::mutex> lock(mu_);
  packs_picked_.push_back(std::move(path));
}

void SetupApp::QueueDlssPick(fs::path path, bool frame_gen) {
  std::lock_guard<std::mutex> lock(mu_);
  dlss_picked_.emplace_back(std::move(path), frame_gen);
}

// On a thread of its own (a signature check reads the whole 60 MB file): whether DLSS can run here,
// the picked file's checks and its copy into the DLSS folder, then the folder's file's checks.
void SetupApp::StartDlssCheck(fs::path picked, bool frame_gen, bool download) {
  if (dlss_worker_.joinable()) dlss_worker_.join();
  dlss_busy_ = true;
  const fs::path folder = layout_.paths.dlss;
  const bool writes = !options_.no_writes;
  if (download && writes) {
    dlss_download_cancel_ = false;
    dlss_download_done_ = 0;
    dlss_download_total_ = 0;
    dlss_downloading_ = frame_gen ? 2 : 1;
  }
  dlss_worker_ = std::thread([this, picked = std::move(picked), frame_gen, download, folder, writes] {
    DlssState s;
    {
      std::lock_guard<std::mutex> lock(mu_);
      s = dlss_;
    }
    s.checked = true;
    s.possible = DlssPossibleHere(&s.not_possible);
    s.refused.clear();
    s.refused_detail.clear();
    s.error.clear();
    s.fg_refused.clear();
    s.fg_refused_detail.clear();
    s.fg_error.clear();
    if (download && writes) {
      // Download from NVIDIA: the pinned file(s) from NVIDIA's GitHub, checked, then the importer's own
      // checks and copy. On any failure the folder keeps what it had; the message says what happened.
      NvidiaDownloadOptions o;
      o.cancel = &dlss_download_cancel_;
      o.progress = [this](uint64_t done, uint64_t total) {
        dlss_download_done_ = done;
        dlss_download_total_ = total;
      };
      const NvidiaDownloadResult r = frame_gen ? DownloadNvidiaDlssg(folder, o) : DownloadNvidiaDlss(folder, o);
      (frame_gen ? s.fg_error : s.error) = r.message;
      SDL_Log("%s download from NVIDIA: %s, %llu bytes (%s)", frame_gen ? "frame generation" : "DLSS",
              NvidiaDownloadOutcomeName(r.outcome), static_cast<unsigned long long>(r.bytes), r.detail.c_str());
    } else if (!picked.empty() && frame_gen) {
      const DlssgFilesCheck c = CheckDlssgFiles(picked);
      if (!c.usable()) {
        s.fg_refused = c.problem;
        s.fg_refused_detail = c.detail;
        SDL_Log("frame generation files refused: %s (%s)", PathToUtf8(picked).c_str(), c.detail.c_str());
      } else if (writes) {
        std::string error;
        if (!ImportDlssgFiles(picked, folder, &error)) {
          s.fg_error = "The frame generation files couldn't be added: " + error + ".";
        }
        SDL_Log("frame generation files %s: %s (%s)", s.fg_error.empty() ? "added" : "not added",
                PathToUtf8(picked).c_str(), c.detail.c_str());
      }
    } else if (!picked.empty()) {
      const DlssFileCheck c = CheckDlssFile(picked);
      if (!c.usable()) {
        s.refused = c.problem;
        s.refused_detail = c.detail;
        SDL_Log("DLSS file refused: %s (%s)", PathToUtf8(picked).c_str(), c.detail.c_str());
      } else if (writes) {
        std::string error;
        if (!ImportDlssFile(picked, folder, &error)) {
          s.error = "The DLSS file couldn't be added: " + error + ".";
        }
        SDL_Log("DLSS file %s: %s (%s)", s.error.empty() ? "added" : "not added", PathToUtf8(picked).c_str(),
                c.detail.c_str());
      }
    }
    std::error_code ec;
    const fs::path file = InstalledDlssFile(folder);
    s.present = !file.empty();
    s.check = s.present ? CheckDlssFile(file) : DlssFileCheck{};
    const fs::path plugin = folder / kDlssgPluginName;
    s.fg_present = fs::is_regular_file(plugin, ec) || fs::is_regular_file(folder / kDlssgModelName, ec);
    s.fg = s.fg_present ? CheckDlssgFiles(plugin) : DlssgFilesCheck{};
    {
      std::lock_guard<std::mutex> lock(mu_);
      dlss_ = s;
    }
    dlss_downloading_ = 0;
    dlss_busy_ = false;
  });
}

void SetupApp::QueueUpdateZip(fs::path path) {
  std::lock_guard<std::mutex> lock(mu_);
  update_zip_picked_.push_back(std::move(path));
}

void SetupApp::OnDrop(const char* path) { dropped_.push_back(PathFromUtf8(path)); }

void SetupApp::OnDropComplete() {
  // Nothing dropped during an update waits for it: the files around setup are changing.
  if (job_ == Job::kUpdate || job_ == Job::kUpdateCheck || update_screen_ != UpdateScreen::kNone) dropped_.clear();
  if (!dropped_.empty()) QueuePaths(std::move(dropped_));
  dropped_.clear();
}

bool SetupApp::GameRunning() const {
  if (shot_running_) return true;
#ifdef _WIN32
  static uint64_t last = 0;
  static bool running = false;
  const uint64_t now = SDL_GetTicks();
  if (now - last < 1000 && last) return running;
  last = now;
  running = false;
  // Only this install's FM4ever.exe: a game started from another folder (another copy, the dev tree)
  // blocked installing here.
  running = ProcessRunningFrom(layout_.exe_dir / "FM4ever.exe");
  return running;
#else
  static uint64_t last = 0;
  static bool running = false;
  const uint64_t now = SDL_GetTicks();
  if (now - last < 1000 && last) return running;
  last = now;
  running = ProcessRunningFrom(layout_.exe_dir / kGameExeName);
  return running;
#endif
}

// ---------------------------------------------------------------------------------- the worker

void SetupApp::JoinWorker() {
  if (worker_.joinable()) worker_.join();
}

void SetupApp::LoadRememberedRoots() {
  std::ifstream f(layout_.paths.user / "fm4_setup_sources.txt", std::ios::binary);
  std::string line;
  while (std::getline(f, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty()) remembered_.push_back(PathFromUtf8(line));
  }
}

void SetupApp::SaveRememberedRoots() {
  if (options_.no_writes) return;
  std::error_code ec;
  fs::create_directories(layout_.paths.user, ec);
  std::ofstream f(layout_.paths.user / "fm4_setup_sources.txt", std::ios::binary | std::ios::trunc);
  for (const fs::path& p : remembered_) f << PathToUtf8(p) << "\n";
}

void SetupApp::StartScan(std::vector<fs::path> roots, bool user_added) {
  JoinWorker();
  if (user_added) {
    for (const fs::path& r : roots) {
      if (std::find(remembered_.begin(), remembered_.end(), r) == remembered_.end()) remembered_.push_back(r);
    }
    SaveRememberedRoots();
  }
  job_ = Job::kScan;
  worker_done_ = false;
  scan_files_ = 0;
  cancel_ = false;
  worker_ = std::thread([this, roots = std::move(roots), user_added] {
    // Each step's time in the log.
    const uint64_t t0 = SDL_GetTicks();
    std::atomic<uint64_t> code_ms{0};
    // The game code's check (its DLLs hashed, about half a second) beside the scan rather than after it.
    std::thread code([this, &code_ms, t0] {
      RefreshGameCode();
      code_ms = SDL_GetTicks() - t0;
    });
    ScanResult added;
    ScanPaths(roots, inv_, added, &cancel_, [this](uint64_t n) { scan_files_ = n; });
    const uint64_t scan_ms = SDL_GetTicks() - t0;
    // FM4 files setup can't use, and the update it found: which print, media ID, update, so a tester's log says
    for (const FoundFile& f : added.files) {
      if (const std::string line = FoundProblemLogLine(inv_, f); !line.empty()) SDL_Log("scan: %s", line.c_str());
    }
    ScanResult merged;
    {
      std::lock_guard<std::mutex> lock(mu_);
      merged = scan_;
    }
    merged.Merge(added);
    ContentState st = ComputeState(inv_, layout_, merged);
    const uint64_t state_ms = SDL_GetTicks() - t0 - scan_ms;
    // The required game files as this setup sees them, and where (a report after an update says whether setup
    // still found the install's game files, and in which folder); the folder that holds them recorded for a later
    // version unzipped elsewhere.
    {
      auto word = [&](const char* id) -> const char* {
        const SourceState* s = st.Find(id);
        return !s ? "unknown" : s->not_needed ? "not needed" : s->light == Light::kInstalled ? "installed"
               : s->light == Light::kFound ? "found" : "missing";
      };
      SDL_Log("state: Disc 1 %s, Title Update %s, Disc 2 %s (game files in %s, data in %s%s)", word("fm4.disc1"),
              word("fm4.tu8"), word("fm4.disc2"), PathToUtf8(layout_.paths.game).c_str(),
              PathToUtf8(layout_.paths.user).c_str(), layout_.paths.portable ? ", portable" : "");
      if (const SourceState* tu = st.Find("fm4.tu8"); tu && tu->light == Light::kInstalled && tu->edition) {
        SDL_Log("state: the Title Update installed is %s", tu->edition->display_name.c_str());
      }
      // the content folder's packages setup didn't put there: a tester's log names them
      for (const std::string& line : ForeignPackageLogLines(ForeignPackages(inv_, layout_))) {
        SDL_Log("store: %s", line.c_str());
      }
      if (!options_.no_writes && !RecordProgramFolder(layout_)) {
        SDL_Log("state: couldn't record this program folder in %s", PathToUtf8(layout_.paths.user).c_str());
      }
    }
    code.join();
    SDL_Log("scan: %zu folders and files to look through, %llu files in %.1f s; what's installed %.1f s; the game "
            "code checked in %.1f s; done %.1f s after setup started",
            roots.size(), static_cast<unsigned long long>(added.files_seen), scan_ms / 1000.0, state_ms / 1000.0,
            code_ms.load() / 1000.0, (SDL_GetTicks() - start_ticks_) / 1000.0);
    {
      std::lock_guard<std::mutex> lock(mu_);
      scan_ = std::move(merged);
      state_ = std::move(st);
      have_state_ = true;
      if (user_added) {
        last_added_ = std::move(added);
        show_found_ = true;
      }
    }
    worker_done_ = true;
  });
}

// The required game file to add next, in the page's order
// whichever was added first: Disc 1, Disc 2, the Title
// Update. Its id, or nullptr when all three are in (found,
// installed, or not needed by this Disc 1's edition).
static const char* NextGameFile(const ContentState& st) {
  for (const char* id : {"fm4.disc1", "fm4.disc2", "fm4.tu8"}) {
    const SourceState* s = st.Find(id);
    if (!(s && (s->not_needed || s->light == Light::kInstalled || s->light == Light::kFound))) return id;
  }
  return nullptr;
}

// Its name in "Next, add <name>" and "Add <name>...".
static const char* GameFileName(const char* id) {
  return std::string(id) == "fm4.disc1" ? "Disc 1" : std::string(id) == "fm4.disc2" ? "Disc 2" : "the Title Update";
}

// The update a title update row needs, as a player looks for it: FM4's "Title Update 0.0.4.8", FM3's
// "Title Update #4" (its display name's number, as XboxUnity and the update's own name have it), else "the newest one".
static std::string NeededUpdateName(const InventorySource& s) {
  if (s.game == "fm4") return "Title Update 0.0.4.8";
  const size_t hash = s.display_name.find('#');
  if (hash != std::string::npos) {
    size_t end = hash + 1;
    while (end < s.display_name.size() && std::isdigit(static_cast<unsigned char>(s.display_name[end]))) ++end;
    if (end > hash + 1) return "Title Update " + s.display_name.substr(hash, end - hash);
  }
  return "the newest one";
}

// Whether any of the three is in yet (before that, nothing is "next": a fresh page shows no yellow).
static bool AnyGameFileIn(const ContentState& st) {
  for (const char* id : {"fm4.disc1", "fm4.disc2", "fm4.tu8"}) {
    const SourceState* s = st.Find(id);
    if (s && (s->light == Light::kInstalled || s->light == Light::kFound)) return true;
  }
  return false;
}

// A row the install plan can take (PlanInstall): Disc 1, the update, FM4's packs, when found; and a
// found source of ported cars with cars still to convert, or installed ones to update (PlanConversion).
static bool Installable(const SourceState& ss) {
  const InventorySource& s = *ss.src;
  if (IsPortSourceRow(s) && (ss.light == Light::kFound || ss.light == Light::kUpdate)) {
    return ss.ports_default > ss.ports_installed + ss.ports_waiting ||
           ss.tracks_total > ss.tracks_installed + ss.tracks_waiting || ss.ports_update + ss.tracks_update > 0;
  }
  if (ss.light != Light::kFound || IsPortSourceRow(s)) return false;
  return s.id == "fm4.disc1" || s.id == "fm4.tu8" || (s.game == "fm4" && (s.kind == "dlc" || s.kind == "disc2_pack"));
}

// the choice per row: unticked rows stay yellow.
// The title update waits for Disc 1 (its .xexp
// files go next to Disc 1's executables).
std::vector<InstallItem> SetupApp::Planned(Scope scope, bool ticked_only) {
  ContentState st;
  {
    std::lock_guard<std::mutex> lock(mu_);
    st = state_;
  }
  const SourceState* disc1 = st.Find("fm4.disc1");
  const bool disc1_in = disc1 && disc1->light == Light::kInstalled;
  bool disc1_planned = false;
  std::vector<InstallItem> out;
  for (InstallItem& it : PlanInstall(st)) {
    if (ticked_only && unticked_.count(it.source_id)) continue;
    const InventorySource* s = inv_.Find(it.source_id);
    const bool game_item = it.kind != InstallItem::Kind::kPackage || (s && s->kind == "disc2_pack");
    if ((scope == Scope::kGame && !game_item) || (scope == Scope::kOptional && game_item)) continue;
    if (it.kind == InstallItem::Kind::kDisc1) disc1_planned = true;
    if (it.kind == InstallItem::Kind::kTitleUpdate && !disc1_in && !disc1_planned) continue;
    out.push_back(std::move(it));
  }
  return out;
}

ConvertPlan SetupApp::PlannedCars(bool ticked_only) {
  ContentState st;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (!have_state_) return {};
    st = state_;
  }
  // The converter reads FM4's own files: the game and its update must be in.
  for (const char* id : {"fm4.disc1", "fm4.tu8"}) {
    const SourceState* s = st.Find(id);
    if (!s || s->light != Light::kInstalled) return {};
  }
  const ConverterFiles conv = FindConverter(ExecutableFolder());
  if (!conv.ok() || ConvertPathTooLong(layout_)) return {};
  static const std::set<std::string> kNone;
  ConvertPlan plan = PlanConversion(inv_, st, ticked_only ? unticked_ : kNone);
  // The tracks need the track builder beside the converter (a setup without it builds none).
  std::error_code ec;
  if (!fs::exists(conv.root / "scripts" / "tracks" / "fm3env.py", ec)) {
    plan.tracks.clear();
    plan.track_stage_bytes = plan.track_install_bytes = 0;
  }
  // FM3's scenery packs need theirs (fm3cut.py)
  if (!fs::exists(conv.root / "scripts" / "tracks" / "fm3cut.py", ec)) {
    std::erase_if(plan.tracks, [](const InventoryTrack* t) { return t->builder == "fm3cut"; });
  }
  // FM1's Tokyo Circuit needs its builder and the patches that ship with it (a build of setup without FM1's art)
  if (!fs::exists(conv.root / "scripts" / "tracks" / "fm1env.py", ec) ||
      !fs::exists(conv.root / "bundle" / "data" / "art" / "fm1tracks" / "tokyo" / "patches" / "patches.json", ec)) {
    std::erase_if(plan.tracks, [](const InventoryTrack* t) { return t->builder == "fm1env"; });
  }
  if (!options_.only_tracks.empty() || !options_.only_cars.empty()) {
    // --only-tracks / --only-cars (tests): only the tracks named
    const std::set<std::string> only(options_.only_tracks.begin(), options_.only_tracks.end());
    std::vector<const InventoryTrack*> keep;
    uint64_t stage = 0, install = 0;
    for (const InventoryTrack* t : plan.tracks) {
      if (!only.count(t->key)) continue;
      keep.push_back(t);
      stage += plan.track_stage_bytes / std::max<size_t>(1, plan.tracks.size());
      install += t->size;
    }
    if (keep.size() < 2) plan.track_builds_extra = 0;  // one track: nothing builds beside it
    plan.tracks = keep;
    plan.track_stage_bytes = stage;
    plan.track_install_bytes = install;
  }
  if (!options_.only_cars.empty() || !options_.only_tracks.empty()) {
    // --only-cars (tests): these cars alone, the space and the sources they need
    const std::set<std::string> only(options_.only_cars.begin(), options_.only_cars.end());
    std::vector<const InventoryPort*> keep;
    for (const InventoryPort* p : plan.cars) {
      if (only.count(p->media)) keep.push_back(p);
    }
    plan.cars = keep;
    std::set<std::string> games;
    for (const InventoryPort* p : keep) {
      const SourceState* s = st.Find(p->source);
      if (s) games.insert(s->src->game);
    }
    plan.games = games;
  }
  return plan;
}

void SetupApp::StartInstall(Scope scope) {
  if (job_ == Job::kMovePacks) return;  // The packs are moving; the card says so
  std::vector<InstallItem> items = Planned(scope);
  const ConvertPlan cars = scope == Scope::kGame ? ConvertPlan{} : PlannedCars();
  // FM4ever's own homespaces: the ticked ones in, the unticked installed ones out
  const HomespacePlan rooms = scope == Scope::kGame ? HomespacePlan{} : PlannedHomespaces();
  const bool rooms_work = !rooms.install.empty() || !rooms.remove.empty();
  if (scope != Scope::kGame) {
    // the player's choice kept (fm4_setup.txt): a room left unticked stays so on the next start
    std::set<std::string> off;
    for (const InventoryHomespace& h : inv_.homespaces) {
      if (unticked_.count(HomespaceTick(h))) off.insert(h.key);
    }
    if (off != homespace_off_) {
      homespace_off_ = off;
      SaveSetupPrefs();
    }
  }
  // The game code: built for this PC once Disc 1 and the update are in, when the DLLs next to
  // FM4ever.exe are not the tested ones (or Disc 1 / the update are installed now).
  bool game_files = false;
  for (const InstallItem& it : items) game_files = game_files || it.kind != InstallItem::Kind::kPackage;
  bool code_ready;
  // Disc 1 and the update (when its print needs
  // one) installed already or in this install:
  // without them the build can only fail.
  bool game_complete = true;
  {
    std::lock_guard<std::mutex> lock(mu_);
    // A kit of another version than the game builds nothing that fits it: never built then.
    code_ready = code_ready_ || !code_facts_.kit_fits;
    for (const char* id : {"fm4.disc1", "fm4.tu8"}) {
      if (std::string_view(id) == "fm4.tu8" && !state_.NeedsUpdate()) continue;
      const SourceState* s = state_.Find(id);
      const bool queued = std::any_of(items.begin(), items.end(), [&](const InstallItem& it) { return it.source_id == id; });
      game_complete = game_complete && (queued || (s && s->light == Light::kInstalled));
    }
  }
  const bool build_code = scope != Scope::kOptional && kit_.ok() &&
                          (GameCodeNeeded() || (game_files && game_complete && !code_ready));
  // The arcade set's newer version, ticked: the player's press is the go-ahead; the arcade step converts
  // its cars again once this install is done (or at once, with nothing else to install), with its toast as ever.
  if (scope != Scope::kGame && ArcadeUpdateCars() > 0 && !unticked_.count(kArcadeRow)) {
    std::lock_guard<std::mutex> lock(mu_);
    arcade_update_requested_ = true;
    arcade_due_ = true;
  }
  // The shared strings pack built at an older revision (a release changed what it holds: the make logos) or not there
  // at all (the logos are part of every install, the game files' install too): built with this install (by the cars'
  // or tracks' step when they run, else by the names line, after the game files and packs).
  const bool strings_work = StringsUpdate(&items);
  if (items.empty() && cars.cars.empty() && cars.tracks.empty() && !build_code && !rooms_work && !strings_work) return;
  StopArcade();  // the arcade step waits for the install (it writes the same content store); due again after it
  // Disc 1 and the update go next to the game; packs to the saves' folder (another drive for a
  // normal install). Space per drive.
  uint64_t need = 0, need_game = 0, need_user = 0;
  for (const InstallItem& item : items) {
    const InventorySource* s = inv_.Find(item.source_id);
    const uint64_t size = s ? s->size : 0;
    need += size;
    (item.kind == InstallItem::Kind::kPackage ? need_user : need_game) += size;
    // A package in a zip is unzipped beside the content store first, then installed.
    if (item.kind == InstallItem::Kind::kPackage && !item.member.empty()) need_user += size;
  }
  // The game code: the generated code, objects and DLLs, beside the game.
  if (build_code) {
    need += kGameBuildBytes;
    need_game += kGameBuildBytes;
  }
  // The ported cars: their staged sources and build folders while converting, then the cars; the tracks
  // the same, after the cars' staging is gone (the larger of the two at a time). Side by side the tracks
  // build in the cars' staging while the cars' build folders are there, and their build folders are there at once:
  // more space, so without it they follow the cars one at a time, as before.
  const bool parallel = InstallJobs(options_.jobs) > 1;
  const bool tracks_beside_cars = parallel && !cars.cars.empty() && !cars.tracks.empty() && cars.games.count("fm3") > 0;
  const uint64_t convert_installs = (cars.cars.empty() ? 0 : cars.install_bytes) + cars.track_install_bytes;
  const uint64_t convert_one_by_one =
      std::max(cars.cars.empty() ? 0 : cars.stage_bytes, cars.track_stage_bytes) + convert_installs;
  const uint64_t convert_side_by_side =
      (tracks_beside_cars ? cars.stage_bytes + cars.track_stage_bytes : convert_one_by_one - convert_installs) +
      cars.track_builds_extra + convert_installs;
  bool tracks_side_by_side = parallel;
  uint64_t convert_bytes = parallel ? convert_side_by_side : convert_one_by_one;
  // The packs and the conversions' staging go to the packs folder (the user folder unless moved).
  if (parallel && convert_side_by_side > convert_one_by_one) {
    const fs::path& drive = PacksFolder(layout_);
    const uint64_t others = SameDrive(layout_.paths.game, PacksFolder(layout_)) ? need : need_user;
    if (!CheckSpace(drive, others + convert_side_by_side).ok) {
      tracks_side_by_side = false;
      convert_bytes = convert_one_by_one;
    }
  }
  need += convert_bytes;
  need_user += convert_bytes;
  // a room is put together beside the content store, then swapped in for the one there: twice its size at the most
  need += 2 * rooms.install_bytes;
  need_user += 2 * rooms.install_bytes;
  std::string why;
  // The packs' drive isn't connected: nothing goes in until it is (or the packs go back to the saves).
  if (PacksFolderMissing(layout_)) {
    ModalPacksMissing();
    return;
  }
  if (!CanWriteTo(layout_.paths.user, &why)) {
    ModalReadOnly(why);
    return;
  }
  if (PacksFolder(layout_) != layout_.paths.user && !CanWriteTo(PacksFolder(layout_), &why)) {
    ModalReadOnly(why, PacksFolder(layout_));
    return;
  }
  if (build_code && !CanWriteTo(GameBuildWork(layout_.exe_dir), &why)) {
    ModalReadOnly(why);
    return;
  }
  SpaceCheck space;
  const bool same_drive = SameDrive(layout_.paths.game, PacksFolder(layout_));
  if (same_drive) {
    space = CheckSpace(PacksFolder(layout_), need);
  } else {
    space = CheckSpace(layout_.paths.game, need_game);
    if (space.ok) space = CheckSpace(PacksFolder(layout_), need_user);
    need = space.needed;
  }
  if (!space.ok) {
    ModalSpace(space, need);
    return;
  }
  JoinWorker();
  job_ = Job::kInstall;
  worker_done_ = false;
  cancel_ = false;
  install_finished_ = false;
  // The game code and the cars show in the queue as more lines. Their
  // weight in the overall bar is their expected time, as bytes copied in
  // that time (the copies run at about 100 MB/s): by size they were a
  // sliver, so the bar sat near full while they took minutes. Game code:
  // ~85 s recompiling + ~108 s compiling on 8 cores; cars: CarsWeight.
  InstallItem code_item;
  code_item.display_name = kGameCodeLine;
  code_item.bytes = GameCodeWeight();
  InstallItem cars_item;
  cars_item.display_name = "Ported cars: " + Plural(int(cars.cars.size()), "car", "cars");
  const int jobs = InstallJobs(options_.jobs);
  cars_item.bytes = CarsWeight(cars.cars.size(), size_t(std::count_if(cars.cars.begin(), cars.cars.end(), [](const InventoryPort* p) {
                                 return p->game == "fm2023";
                               })), jobs);
  // The ported tracks: one more line, after the cars (beside them).
  InstallItem tracks_item;
  tracks_item.display_name = "Ported tracks: " + Plural(int(cars.tracks.size()), "track", "tracks");
  tracks_item.bytes = TracksWeight(cars.tracks, !cars.cars.empty() && cars.games.count("fm3") > 0,
                                   tracks_side_by_side ? jobs : 1);
  // FM4 packs installed while ported cars are in (their names cache is there) and no conversion runs:
  // the shared strings pack is rebuilt on the packs now installed (a conversion builds it anyway).
  bool fm4_packs = false;
  for (const InstallItem& it : items) {
    const InventorySource* s = inv_.Find(it.source_id);
    fm4_packs = fm4_packs || (it.kind == InstallItem::Kind::kPackage && s && s->game == "fm4");
  }
  // A homespace of FM4ever's own put in or taken out: the strings pack follows it too (its stamp names the
  // room's package), with no names cache needed (hzbatch.py strings builds it for an installed room).
  std::error_code nec;
  const bool refresh_names = (fm4_packs || rooms_work || strings_work) && cars.cars.empty() && cars.tracks.empty() &&
                             FindConverter(ExecutableFolder()).ok() && !ConvertPathTooLong(layout_) &&
                             (rooms_work || strings_work || fs::exists(layout_.paths.user / kNamesCache, nec));
  // The line's name: the make logos when that is all the pack brings this player (none of the ported content is
  // installed or goes in, or only its newer revision is the reason), else the names
  std::string names_line = kNamesLine;
  {
    std::lock_guard<std::mutex> lock(mu_);
    const bool no_ported = state_.ports_installed == 0 && state_.tracks_installed == 0 &&
                           state_.installed_homespaces.empty() && !rooms_work;
    const bool logos_only = strings_work && !rooms_work && !fm4_packs;
    if (refresh_names && (logos_only || no_ported)) names_line = kLogosLine;
    names_line_ = names_line;
  }
  InstallItem names_item;
  names_item.display_name = names_line;
  names_item.bytes = NamesWeight();
  // The rooms' line: "The Photo Studio" (put in or updated), "Removing The Photo Studio" (only taken out).
  InstallItem rooms_item;
  rooms_item.display_name = !rooms.install.empty() ? HomespacesText(rooms.install) : "Removing " + HomespacesText(rooms.remove);
  rooms_item.bytes = (uint64_t(5) * rooms.install.size() + rooms.remove.size()) * kBytesPerSecond;
  const size_t extra = (build_code ? 1 : 0) + (cars.cars.empty() ? 0 : 1) + (cars.tracks.empty() ? 0 : 1) +
                       (refresh_names ? 1 : 0) + (rooms_work ? 1 : 0);
  const uint64_t extra_bytes = (build_code ? code_item.bytes : 0) + (cars.cars.empty() ? 0 : cars_item.bytes) +
                               (cars.tracks.empty() ? 0 : tracks_item.bytes) + (refresh_names ? names_item.bytes : 0) +
                               (rooms_work ? rooms_item.bytes : 0);
  auto queue = [cars, build_code, code_item, cars_item, tracks_item, refresh_names, names_item, rooms_work,
                rooms_item](std::vector<InstallItem> base) {
    if (rooms_work) base.push_back(rooms_item);
    if (build_code) base.push_back(code_item);
    if (!cars.cars.empty()) base.push_back(cars_item);
    if (!cars.tracks.empty()) base.push_back(tracks_item);
    if (refresh_names) base.push_back(names_item);
    return base;
  };
  {
    std::lock_guard<std::mutex> lock(mu_);
    install_items_ = queue(items);
    line_state_.assign(install_items_.size(), LineState{});
    install_progress_ = {};
    install_progress_.count = install_items_.size();
    install_progress_.current = install_items_.front().display_name;
    install_outcome_ = {};
    convert_cars_ = cars.cars.size();
    converted_ = 0;
    convert_error_.clear();
    convert_details_.clear();
    convert_tracks_ = cars.tracks.size();
    built_tracks_ = 0;
    track_error_.clear();
    track_details_.clear();
    foreign_notice_.clear();
    career_left_out_.clear();
    career_notice_.clear();
    restore_rows_.clear();
    career_details_.clear();
    restore_after_.clear();
    code_building_ = build_code;
    code_built_ = false;
    code_error_.clear();
    code_details_.clear();
    homespaces_in_.clear();
    homespaces_out_.clear();
    homespace_error_.clear();
    homespace_details_.clear();
    homespace_line_ = rooms_work ? rooms_item.display_name : std::string();
  }
  worker_ = std::thread([this, items, cars, cars_item, tracks_item, code_item, build_code, extra, extra_bytes, queue,
                         refresh_names, names_item, tracks_side_by_side, rooms, rooms_work, rooms_item]() mutable {
    InstallOutcome outcome;
    std::string error;
    // The controller pictures begun at start (StartPromptPictures) finish first: SDL starts their
    // Python with every inheritable handle of this process, so a file being written into the staging
    // folder at that moment stays open in it until the script ends, and the folder can't be renamed
    // into the content store (Windows; an install started at once on a fresh folder). Seconds at most.
    while (prompts_busy_) SDL_Delay(50);
    if (!PrepareInstall(items, &error)) {
      outcome.status = InstallStatus::kFailed;
      outcome.error = error;
    } else if (!items.empty()) {
      {
        std::lock_guard<std::mutex> lock(mu_);
        install_items_ = queue(items);
      }
      auto on_progress = [this, extra, extra_bytes](const InstallProgress& p) {
        std::lock_guard<std::mutex> lock(mu_);
        install_progress_ = p;
        // the game code's and the cars' lines count in the totals too
        install_progress_.count = p.count + extra;
        install_progress_.overall_total = p.overall_total + extra_bytes;
      };
      // A file refused by its SHA-1 (another edition or dump, a damaged copy) is marked, and when setup
      // found another file for the same row the install goes on with that one: a bad copy never stops
      // it while a good one is there.
      outcome = InstallPackagesWithAlternatives(items, layout_, cancel_, on_progress,
                                                [this](const InstallItem& bad, InstallItem& next) {
                                                  std::lock_guard<std::mutex> lock(mu_);
                                                  return RejectAndNext(scan_, bad, next);
                                                });
    }
    uint64_t before = 0;
    for (const InstallItem& it : items) before += it.bytes;
    // Once the packages are in (the converters read them), the steps run side by side: the game code beside
    // the conversions, the tracks beside the cars, every job within one budget of cores and memory (fm4setup/jobs.h).
    // With --jobs=1 one after another, each one job at a time, as before.
    const bool packages_in = outcome.status == InstallStatus::kDone;
    JobBudget budget(InstallJobs(options_.jobs), InstallJobMemory());
    const bool parallel = budget.slots() > 1;
    JobBudget* shared = parallel ? &budget : nullptr;
    if (parallel && packages_in) {
      SDL_Log("install: %d jobs at once, %llu MB for them", budget.slots(),
              static_cast<unsigned long long>(budget.memory() >> 20));
    }
    // an earlier run's stopped replaces, swept from the whole store before the steps below install side by side
    if (packages_in && !cancel_) SweepPackLeftovers();
    // FM4ever's own homespaces first: seconds, on every core, before the steps that share them
    if (rooms_work && packages_in && !cancel_) {
      std::string herr, hdetails;
      const bool ok = RunHomespaces(rooms, rooms_item.display_name, &herr, &hdetails);
      std::lock_guard<std::mutex> lock(mu_);
      if (!ok) {
        homespace_error_ = herr;
        homespace_details_ = hdetails;
      }
      EndLineLocked(QueueIndex(install_items_, rooms_item.display_name));
    }
    auto code_step = [&] {
      if (build_code && packages_in && !cancel_) {
        std::string cerr, details;
        const bool ok = RunGameCodeBuild(before, code_item.bytes, &cerr, &details, shared);
        std::lock_guard<std::mutex> lock(mu_);
        code_built_ = ok && !cancel_;
        code_made_ = code_made_ || code_built_;
        if (!ok) {
          code_error_ = cerr;
          code_details_ = details;
        }
        EndLineLocked(QueueIndex(install_items_, kGameCodeLine));
      }
      if (packages_in && !cancel_) ComposePromptPictures();
    };
    // A failed game code build stops the conversions only when they come after it: side by side they don't need it
    // and what they convert stays installed.
    std::thread code_thread;
    if (parallel) code_thread = std::thread(code_step);
    else code_step();
    bool code_failed;
    {
      std::lock_guard<std::mutex> lock(mu_);
      code_failed = !parallel && !code_error_.empty();
    }
    before += build_code ? code_item.bytes : 0;
    const uint64_t tracks_before = before + (cars.cars.empty() ? 0 : cars_item.bytes);
    auto tracks_step = [&](const Overlap& o) {
      std::string terr, details;
      int built = 0;
      const bool ok = RunTrackConversion(TracksOnly(cars), tracks_before, tracks_item.bytes, &terr, &details, &built, o);
      std::lock_guard<std::mutex> lock(mu_);
      built_tracks_ = built;
      if (!ok) {
        track_error_ = terr;
        track_details_ = details;
      }
      EndLineLocked(QueueIndex(install_items_, "Ported tracks:"));
    };
    Gate prepared, cars_done;
    std::thread tracks_thread;
    const bool convert = packages_in && !cancel_ && !code_failed;
    if (!cars.cars.empty() && convert) {
      Overlap o;
      o.budget = shared;
      o.prepared = &prepared;
      if (parallel && tracks_side_by_side && !cars.tracks.empty()) {
        // the tracks start once their files are staged with the cars' (kTracksStaged), in that staging
        o.staged = [&] {
          Overlap t;
          t.budget = shared;
          t.prepared = &prepared;
          t.cars_done = &cars_done;
          tracks_thread = std::thread(tracks_step, t);
        };
      }
      std::string cerr, details;
      int converted = 0;
      const bool ok = RunConversion(cars, before, cars_item.bytes, &cerr, &details, &converted, o);
      std::lock_guard<std::mutex> lock(mu_);
      converted_ = converted;
      if (!ok) {
        convert_error_ = cerr;
        convert_details_ = details;
      }
      EndLineLocked(QueueIndex(install_items_, "Ported cars:"));
    }
    prepared.Open();
    cars_done.Open();
    if (tracks_thread.joinable()) {
      tracks_thread.join();
    } else if (!cars.tracks.empty() && convert && !cancel_) {
      Overlap t;
      t.budget = tracks_side_by_side ? shared : nullptr;  // side by side among themselves when there is the space
      tracks_step(t);
    }
    if (code_thread.joinable()) code_thread.join();
    before = tracks_before + (cars.tracks.empty() ? 0 : tracks_item.bytes);
    {
      // a staging the cars' step kept for the tracks (kTracksStaged) whose step didn't run (stopped in between):
      // the link to the game removed first, then the folder
      const fs::path stage = PacksFolder(layout_) / "fm4_convert";
      std::error_code ec;
      if (fs::exists(stage / kTracksStaged, ec)) {
        fs::remove(stage / "data" / "extracted" / "disc1", ec);
        fs::remove_all(stage, ec);
      }
    }
    if (refresh_names && outcome.status == InstallStatus::kDone && !cancel_) {
      std::string cerr, details;
      const bool ok = RunNamesRefresh(before, names_item.bytes, &cerr, &details);
      std::lock_guard<std::mutex> lock(mu_);
      if (!ok) {
        // only a room went in: its name is what may be missing
        if (items.empty() && !rooms.install.empty()) {
          cerr = "The names list wasn't updated, so " + HomespacesText(rooms.install) +
                 " may show without a name. Install again to try once more; if it happens again, it's a fault in FM4ever.";
        }
        // (with FM4 packs just installed it is their names too: an error then, as for the names line)
        const bool fm4_pack_in = std::any_of(items.begin(), items.end(), [this](const InstallItem& it) {
          const InventorySource* s = inv_.Find(it.source_id);
          return it.kind == InstallItem::Kind::kPackage && s && s->game == "fm4";
        });
        if (names_line_ == kLogosLine && !fm4_pack_in && (!items.empty() || rooms.install.empty())) {
          // only the manufacturer logos and career opponents (a quiet step): FM4's own stay (and the old pack, if
          // there was one); the next update or install tries again. Logged, never an install's error.
          SDL_Log("manufacturer logos and career opponents: not made (tried again next time): %s", cerr.c_str());
        } else {
          convert_error_ = cerr;
          convert_details_ = details;
        }
      }
      EndLineLocked(QueueIndex(install_items_, names_line_));
    }
    // The fixes of FM4's own car models (fm4setup/car_fixes.h), after every install: made from the
    // installed FM4 packs and Disc 1's car files, written only when they differ from the package in place (a pack
    // installed again gets them again). A quiet step: logged, never an install's error.
    if (outcome.status == InstallStatus::kDone && !cancel_ && !options_.no_writes) {
      QuietCarFixes(layout_, [](const std::string& line) { SDL_Log("%s", line.c_str()); });
    }
    ScanResult scan;
    {
      std::lock_guard<std::mutex> lock(mu_);
      scan = scan_;
    }
    ContentState st = ComputeState(inv_, layout_, scan);
    // A third-party pack whose string or camera zip would hide FM4ever's in the game: said after the install
    // (everything is installed; the builders never read it), never as a fault of FM4ever's
    const std::vector<StorePackage> foreign = ForeignPackages(inv_, layout_);
    for (const std::string& line : ForeignPackageLogLines(foreign)) SDL_Log("store: %s", line.c_str());
    // A pack whose cars aren't among the career races' opponents, and what is wrong with it
    std::set<std::string> left_out;
    {
      std::lock_guard<std::mutex> lock(mu_);
      left_out = career_left_out_;
    }
    Fm4FileReport career_files;
    const std::string career = CareerPacksNotice(inv_, layout_, left_out, InstallJobs(options_.jobs), &career_files);
    NoteRestore(career_files.Rows(), "");
    RefreshGameCode();
#ifdef __linux__
    // The app menu's FM4ever and FM4ever Setup (desktop_entry.h), for this install; not for a development
    // copy or a test's folder.
    if (!options_.no_writes && options_.install_dir.empty() && !layout_.from_config && !layout_.user_override) {
      std::string why;
      if (!WriteMenuEntries(layout_.exe_dir, layout_.exe_dir / "art" / "linux" / "fm4ever.png", XdgDataHome(), &why)) {
        SDL_Log("menu entries not written: %s", why.c_str());
      }
    }
#endif
    {
      std::lock_guard<std::mutex> lock(mu_);
      install_outcome_ = outcome;
      state_ = std::move(st);
      foreign_notice_ = outcome.status == InstallStatus::kDone ? ForeignPacksNotice(foreign) : std::string();
      career_notice_ = career;
      career_details_ = Fm4FilesDetails(career_files);
      install_finished_ = true;
    }
    worker_done_ = true;
  });
}

bool SetupApp::AutoInstallOptional(std::string* report) {
  if (!WaitForUpdateWork()) {
    *report = "an earlier update isn't settled";
    return false;
  }
  JoinWorker();  // the first scan
  job_ = Job::kNone;
  modal_ = {};
  const auto t0 = std::chrono::steady_clock::now();
  StartInstall(options_.install_all ? Scope::kAll : Scope::kOptional);
  if (job_ != Job::kInstall) {
    *report = modal_.title.empty() ? std::string("nothing to install") : modal_.title + ": " + modal_.text;
    return false;
  }
  std::string last;
  std::vector<int> seen;
  // Each line's start and end, with the time since the press (the steps run side by side).
  auto say_lines = [&] {
    std::vector<std::pair<std::string, int>> lines;
    {
      std::lock_guard<std::mutex> lock(mu_);
      for (size_t k = 0; k < install_items_.size() && k < line_state_.size(); ++k) {
        if (install_items_[k].source_id.empty()) lines.push_back({install_items_[k].display_name, line_state_[k].state});
        else lines.push_back({"", 0});
      }
    }
    seen.resize(lines.size(), 0);
    const int secs = int(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    for (size_t k = 0; k < lines.size(); ++k) {
      if (lines[k].first.empty() || lines[k].second == seen[k]) continue;
      if (seen[k] == 0 && lines[k].second == 2) std::printf("[%d:%02d] %s: started\n", secs / 60, secs % 60, lines[k].first.c_str());
      std::printf("[%d:%02d] %s: %s\n", secs / 60, secs % 60, lines[k].first.c_str(),
                  lines[k].second == 1 ? "started" : "done");
      seen[k] = lines[k].second;
    }
    std::fflush(stdout);
  };
  while (!worker_done_) {
    InstallProgress p;
    {
      std::lock_guard<std::mutex> lock(mu_);
      p = install_progress_;
    }
    const std::string line = std::to_string(p.index + 1) + "/" + std::to_string(p.count) + " " + p.current + ": " + p.phase;
    if (line != last) {
      std::printf("%s\n", line.c_str());
      std::fflush(stdout);
      last = line;
    }
    say_lines();
    SDL_Delay(500);
  }
  JoinWorker();
  say_lines();
  {
    const int secs = int(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    std::printf("[%d:%02d] install finished\n", secs / 60, secs % 60);
  }
  job_ = Job::kNone;
  ModalInstallDone();  // the player's dialog, as text
  std::lock_guard<std::mutex> lock(mu_);
  // every step's failure counts (a track that didn't build was reported as installed)
  const bool ok = install_outcome_.status == InstallStatus::kDone && convert_error_.empty() && track_error_.empty() &&
                  code_error_.empty();
  *report = std::string(ok ? "installed" : "failed") + ": " + modal_.title + ": " + modal_.text +
            (modal_.tech.empty() ? "" : "\n-- details --\n" + modal_.tech);
  return ok;
}

bool SetupApp::AutoInstallGame(std::string* report) {
  if (!WaitForUpdateWork()) {
    *report = "an earlier update isn't settled";
    return false;
  }
  JoinWorker();  // the first scan
  job_ = Job::kNone;
  modal_ = {};
  StartInstall(Scope::kGame);
  if (job_ != Job::kInstall) {
    *report = modal_.title.empty() ? std::string("nothing to install") : modal_.title + ": " + modal_.text;
    return false;
  }
  std::string last;
  while (!worker_done_) {
    InstallProgress p;
    {
      std::lock_guard<std::mutex> lock(mu_);
      p = install_progress_;
    }
    const std::string line = std::to_string(p.index + 1) + "/" + std::to_string(p.count) + " " + p.current + ": " +
                             p.phase + " (" + std::to_string(p.current_total ? p.current_done * 100 / p.current_total : 0) +
                             " %)";
    if (line != last) {
      std::printf("%s\n", line.c_str());
      std::fflush(stdout);
      last = line;
    }
    SDL_Delay(1000);
  }
  JoinWorker();
  job_ = Job::kNone;
  std::lock_guard<std::mutex> lock(mu_);
  const bool ok = install_outcome_.status == InstallStatus::kDone && code_error_.empty() && (!code_building_ || code_built_);
  *report = std::string(ok ? "installed" : "failed") + ": " + std::to_string(install_outcome_.installed) + " items" +
            (code_built_ ? ", the game code built and checked" : "") +
            (install_outcome_.error.empty() ? "" : "\n" + install_outcome_.failed + ": " + install_outcome_.error) +
            (code_error_.empty() ? "" : "\n" + code_error_ + "\n" + code_details_);
  return ok;
}
// ---------------------------------------------------------------------------------- the game code

bool SetupApp::GameCodeNeeded() {
  std::lock_guard<std::mutex> lock(mu_);
  if (!kit_.ok() || !code_checked_ || code_ready_ || !have_state_) return false;
  // Nothing a build could put right: the DLLs are the kit's already (the stamp is what failed), or the kit is
  // of another version than the game, so what it builds wouldn't fit. The version banner says what to do instead.
  if (code_facts_.dlls_ok || !code_facts_.kit_fits) return false;
  for (const char* id : {"fm4.disc1", "fm4.tu8"}) {
    const SourceState* s = state_.Find(id);
    if (!s || s->light != Light::kInstalled) return false;
  }
  return true;
}

// The game in the program folder, read once per run from its file: only an update changes it, and an update
// starts a new setup. The file is what starts next, so it wins; what a game that sent the player here said
// (--game-code-for) counts only when the file can't be read. With no game to read, setup's own version, as before.
// On whichever thread asks first (the game-code check's, or the update check's).
const InstalledGame& GameInFolderOnce(GameInFolderCache& cache, const fs::path& exe_dir, const std::string& game_said) {
  std::call_once(cache.once, [&] {
    const uint64_t t0 = SDL_GetTicks();
    InstalledGame g = ReadInstalledGame(exe_dir);
    if (!game_said.empty() && g.version != game_said) {
      SDL_Log("game code: the game said version %s; its file reads %s (%s)", game_said.c_str(),
              g.version.empty() ? "nothing" : g.version.c_str(), g.from.c_str());
      if (g.version.empty()) {
        g.version = game_said;
        g.stamp_form = kGameCodeStampForm;  // a game that passes it reads this form
        g.from = "the game's start of setup";
      }
    }
    if (g.version.empty()) {
      g.version = FM4EVER_VERSION_STRING;
      g.stamp_form = kGameCodeStampForm;
    }
    SDL_Log("game code: the game in this folder is %s (%s), read in %llu ms", g.version.c_str(), g.from.c_str(),
            static_cast<unsigned long long>(SDL_GetTicks() - t0));
    cache.game = std::move(g);
  });
  return cache.game;
}

// Game code an earlier FM4ever built here (any of its modules, or its stamp), whatever its version.
bool SetupApp::OldGameCodeHere() const {
  std::error_code ec;
  const fs::path dir = GameCodeFolder(layout_.exe_dir);
  if (fs::exists(dir / kGameCodeStampName, ec)) return true;
  for (const GameModule& m : kGameModules) {
    if (fs::exists(dir / GameModuleFile(m, kHostGameBuildTarget), ec)) return true;
  }
  return false;
}

void SetupApp::RefreshGameCode() {
  // An install from before bin\ (0.4.12 and older, here unzipped over by hand or updated by a setup that couldn't
  // finish): its game code beside the exe, moved into bin\ first so it isn't built again for nothing. Not on a
  // development copy, whose folders are its build's.
  if (kit_.ok() && !options_.no_writes && !layout_.from_config) {
    UpdateControl quick;
    quick.rename_tries = 1;
    quick.delete_tries = 1;
    MoveFlatGameCode(layout_.exe_dir, quick);
  }
  // The game in this folder: the stamp is the version and form that game compares, read from its own file,
  // never setup's own version.
  const InstalledGame game = GameInFolderOnce(*game_cache_, layout_.exe_dir, options_.game_code_for);
  // The stamp the game checks: written whenever setup finds the game code right, so a first install's
  // build and an install from before the stamp get theirs. Not on a development copy, whose folders are set by hand,
  // unless its config asks for the check: a package with a folder set by hand must not lock itself out. During an
  // update CompleteUpdate writes it. Never for game code from a kit of another version than the game.
  const bool stamp_here = kit_.ok() && !options_.no_writes && (!layout_.from_config || layout_.require_game_stamp);
  if (stamp_here && update_unfinished_) {
    // The build that ended an update whose first build failed or was stopped.
    const std::string kit_version = ReadKitVersion(layout_.exe_dir);
    if ((kit_version.empty() || kit_version == game.version) && GameCodeReady(kit_, layout_.exe_dir)) {
      std::string why;
      UpdateLock lock;
      if (lock.Acquire(layout_.exe_dir, 0, &why) && CompleteUpdate(lock, layout_.exe_dir, kit_, UpdateControl{}, &why)) {
        update_unfinished_ = false;
        UpdateLog("update: complete, with the game code built afterwards");
      } else {
        UpdateLog("update: not complete yet: " + why);
      }
    }
  }
  // The DLLs against the kit, the kit against the game, the stamp for the game's version and form, and the game's own
  // check as it then stands (fm4setup/game_version.h): setup calls the game code ready only when the game would start.
  const GameCodeCheck c = CheckGameCode(layout_.exe_dir, kit_, game, FM4EVER_VERSION_STRING, stamp_here && !update_unfinished_,
                                        layout_.require_game_stamp);
  SDL_Log("game code: the game is %s (%s, stamp form %d), setup %s, the kit %s; the DLLs %s; the game %s", game.version.c_str(),
          game.from.c_str(), game.stamp_form, FM4EVER_VERSION_STRING,
          c.kit_version.empty() ? "of no stated version" : c.kit_version.c_str(), c.facts.dlls_ok ? "the kit's" : "not the kit's",
          c.facts.game_accepts ? "accepts them" : "would refuse them");
  if (c.stamp_written) SDL_Log("game code: stamp written for the game's version %s", game.version.c_str());
  if (c.stamp_removed) SDL_Log("game code: not the kit's: their stamp removed, so the game refuses them too");
  if (!c.stamp_error.empty()) SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "game code: the stamp wasn't written: %s", c.stamp_error.c_str());
  // Without the kit (a build of setup without it) there is nothing setup could build: not asked for.
  const bool ready = !kit_.ok() || c.facts.dlls_ok;
  std::lock_guard<std::mutex> lock(mu_);
  code_ready_ = ready && c.facts.kit_fits && c.facts.game_accepts;
  code_checked_ = true;
  game_ = game;
  kit_version_ = c.kit_version;
  version_mix_ = c.mix;
  code_facts_ = c.facts;
}

std::string SetupApp::InstalledVersion() const {
  return GameInFolderOnce(*game_cache_, layout_.exe_dir, options_.game_code_for).version;
}

void StepGate::Open() {
  {
    std::lock_guard<std::mutex> lock(mu_);
    open_ = true;
  }
  cv_.notify_all();
}

void StepGate::Wait() {
  std::unique_lock<std::mutex> lock(mu_);
  cv_.wait(lock, [&] { return open_; });
}

// The queue's lines: each step reports its own line; the overall bar is the packages (all in by then) and every
// line's share of its weight, so lines that run at once all count; the page's current line is the first one running.
void SetupApp::ReportLineLocked(size_t k, double frac, const std::string& current, const std::string& phase) {
  if (line_state_.size() != install_items_.size()) line_state_.resize(install_items_.size());
  if (k >= line_state_.size()) return;
  LineState& s = line_state_[k];
  if (s.state != 2) s.state = 1;
  s.frac = std::min(1.0, std::max(0.0, frac));
  s.current = current;
  s.phase = phase;
  SumLinesLocked();
}

void SetupApp::EndLineLocked(size_t k) {
  if (line_state_.size() != install_items_.size()) line_state_.resize(install_items_.size());
  if (k >= line_state_.size()) return;
  line_state_[k].state = 2;
  line_state_[k].frac = 1.0;
  SumLinesLocked();
}

void SetupApp::SumLinesLocked() {
  InstallProgress& p = install_progress_;
  uint64_t done = 0;
  size_t first = install_items_.size();
  for (size_t k = 0; k < install_items_.size(); ++k) {
    const InstallItem& it = install_items_[k];
    if (!it.source_id.empty()) {
      done += it.bytes;  // a package: in before any line starts
      continue;
    }
    const LineState& s = line_state_[k];
    done += s.state == 2 ? it.bytes : uint64_t(s.frac * double(it.bytes));
    if (s.state == 1 && first == install_items_.size()) first = k;
  }
  p.count = install_items_.size();
  p.overall_total = QueueBytes(install_items_);
  p.overall_done = std::min(done, p.overall_total);
  if (first == install_items_.size()) return;
  const LineState& s = line_state_[first];
  p.index = first;
  p.current = s.current;
  p.phase = s.phase;
  p.current_total = install_items_[first].bytes;
  p.current_done = uint64_t(s.frac * double(p.current_total));
}

bool SetupApp::RunGameCodeBuild(uint64_t before, uint64_t weight, std::string* error, std::string* details,
                                JobBudget* budget) {
  (void)before, (void)weight;  // the line's place and weight are its queue item's (ReportLineLocked)
  // The safety net: DLLs unlike the tested ones, built in a work folder that held an earlier run's
  // files (generated code or objects from another version), are recompiled once from an empty work folder before
  // the error is shown. Only setup's work folder is emptied; a clean recompile takes about 5 minutes on a Steam Deck.
  const fs::path work = GameBuildWork(layout_.exe_dir);
  bool ok = false;
  RunGameCodeWithCleanRetry(
      GameBuildWorkHasFiles(work),
      [&](bool from_start) {
        if (from_start) {
          error->clear();
          details->clear();
        }
        bool not_tested = false;
        ok = RunGameCodeBuildOnce(from_start, error, details, budget, &not_tested);
        return ok ? GameCodeRunEnd::kDone : not_tested ? GameCodeRunEnd::kNotTested : GameCodeRunEnd::kFailed;
      },
      [&] {
        std::string flat = *details;
        std::replace(flat.begin(), flat.end(), '\n', ' ');
        SDL_Log("game code: not the tested build (%s); emptying %s and recompiling once from the start", flat.c_str(),
                PathToUtf8(work).c_str());
        std::string why;
        if (!EmptyGameBuildWork(work, &why)) SDL_Log("game code: %s (recompiling anyway)", why.c_str());
      });
  return ok;
}

bool SetupApp::RunGameCodeBuildOnce(bool from_start, std::string* error, std::string* details, JobBudget* budget,
                                    bool* not_tested) {
  const fs::path work = GameBuildWork(layout_.exe_dir);
  std::error_code ec;
  fs::create_directories(work, ec);
  // The time so far beside the percentage: a clock that
  // keeps going shows the build is alive on a slow PC.
  const auto started = std::chrono::steady_clock::now();
  auto report = [&](double frac, const char* phase) {
    // the second run says so until its check
    if (from_start && std::strcmp(phase, "checking") != 0 && std::strcmp(phase, "done") != 0) {
      phase = "recompiling from the start";
    }
    const int secs = int(std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
    char clock[16];
    std::snprintf(clock, sizeof(clock), "%d:%02d", secs / 60, secs % 60);
    std::lock_guard<std::mutex> lock(mu_);
    size_t k = install_items_.size();
    for (size_t i = 0; i < install_items_.size(); ++i) {
      if (install_items_[i].display_name == kGameCodeLine) k = i;
    }
    frac = std::min(1.0, std::max(0.0, frac));
    ReportLineLocked(k, frac, kGameCodeLine,
                     std::string(phase) + " \xC2\xB7 " + std::to_string(int(frac * 100)) + " % \xC2\xB7 " + clock);
  };
  // 1. The code generator: only when the game, its update or FM4ever's function map changed. The prints with the
  // title update built in have no .xexp files.
  bool with_update = true;
  {
    std::lock_guard<std::mutex> lock(mu_);
    with_update = state_.NeedsUpdate();
  }
  const std::string key = CodegenKey(kit_, layout_.paths.game);
  const fs::path key_file = work / "codegen.key";
  std::string old_key;
  {
    std::ifstream in(key_file, std::ios::binary);
    std::getline(in, old_key);
  }
  const bool fresh = old_key == key && fs::exists(work / "fm4" / "generated" / "default" / "sources.cmake", ec);
  // The generator's share of the bar: 8.5 s of setup's 8.5 s + 92 s here with SDK
  // patch 0139 (77 s before it), about the same ratio on a 4-core / 8-thread PC.
  const double gen_share = fresh ? 0.0 : 0.08;
  double speed_factor = 0;  // the generator's: this PC's seconds per measured second
  if (!fresh) {
    fs::remove(key_file, ec);
    std::vector<std::string> cmd;
    std::string why;
    report(0, "recompiling your game");
    if (!PrepareCodegen(kit_, layout_.paths.game, work, &cmd, &why, with_update)) {
      *error = "Setup couldn't prepare to recompile your game.";
      *details = why;
      return false;
    }
    // one job of the shared budget: the generator's analysis is one thread; it writes the C++ on every
    // core, but only for its last 2 to 3 seconds here (SDK patch 0139)
    if (budget && !budget->Acquire(kCodegenJobBytes, &cancel_)) return true;
    struct Slot {
      JobBudget* b;
      ~Slot() {
        if (b) b->Release(kCodegenJobBytes);
      }
    } slot{budget};
    Process gen;
    const fs::path log = work / "codegen.log";
    // The code generator needs the runtime DLLs (rexruntime.dll, the C++ runtime) that ship beside its kit:
    // the setup folder, which is also the install folder except with --install-dir (tests).
#ifdef _WIN32
    const char* const kRuntimeSearch = "PATH+";
#else
    const char* const kRuntimeSearch = "LD_LIBRARY_PATH+";  // librexruntime.so beside FM4ever
#endif
    if (!gen.Start(cmd, work / "fm4", log, {{kRuntimeSearch, PathToUtf8(kit_.root.parent_path())}}, &why)) {
      *error = "Setup couldn't start recompiling your game.";
      *details = why;
      return false;
    }
    CodegenProgress cp;
    const auto t0 = std::chrono::steady_clock::now();
    int code = 0;
    while (!gen.Poll(&code)) {
      if (cancel_) {
        gen.Kill();
        return true;  // stopped: the next install starts it again
      }
      const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      std::ifstream in(log, std::ios::binary);
      std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      cp.Feed(text, secs);
      report(gen_share * cp.Fraction(secs), "recompiling your game");
      SDL_Delay(200);
    }
    if (code != 0) {
      std::ifstream in(log, std::ios::binary);
      std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      *error = "Your game couldn't be recompiled.";
      *details = "exit code " + std::to_string(code) + "\n" +
                 (text.size() > 6000 ? text.substr(text.size() - 6000) : text) + "\n(the whole log: " +
                 PathToUtf8(log) + "; " + kSetupVersionLine + ")";
      return false;
    }
    std::ofstream(key_file, std::ios::binary | std::ios::trunc) << key << "\n";
    speed_factor = cp.SpeedFactor();
    SDL_Log("game code: recompiled in %.0f s", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
  }
  // Every print builds the tested DLLs: a smaller image size the code generator took from the installed
  // executables (the Rev 1 line's facades) is written up to the tested build's.
  {
    std::string why;
    if (!NormalizeGeneratedImageSizes(work / "fm4" / "generated", &why)) {
      *error = "The recompiled game code is incomplete.";
      *details = why;
      return false;
    }
  }
  // 2. Compile and link, as many at a time as the PC's cores and memory
  // allow, for the PC's CPU (x86-64-v3 where it runs it, else x86-64-v2).
  const GameBuildInputs inputs = SetupBuildInputs(kit_, work);
  const GameBuildPlan plan = PlanGameBuild(inputs);
  if (!plan.error.empty()) {
    *error = "The recompiled game code is incomplete.";
    *details = plan.error;
    return false;
  }
  const int jobs = GameBuildJobs();
  // One compiler's speed until the first file finishes: about 0.2 MB of source a second here with every core
  // busy (252.6 MB in 93.7 s on 16 threads), scaled by the generator's speed on this PC.
  const double prior_rate = 0.2e6 / std::max(1.0, speed_factor);
  const GameBuildOutcome out = RunGameBuild(
      plan, work, jobs, cancel_,
      [&](const GameBuildProgress& g) {
        const bool linking = std::string(g.phase) == "linking";
        const double f = linking ? (g.total ? double(g.done) / double(g.total) : 0.0) : g.fraction;
        const double rest = 1.0 - gen_share;
        report(linking ? gen_share + rest * (0.95 + 0.04 * f) : gen_share + rest * 0.95 * f,
               linking ? "linking" : "compiling");
      },
      prior_rate, budget);
  SDL_Log("game code: compiled and linked (%zu compiled, %zu kept, up to %d at a time), %.0f s since it started", out.compiled,
          out.reused, jobs, std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
  if (out.cancelled || cancel_) return true;
  if (!out.ok) {
    *error = out.error;
    *details = out.details + "\n(" + std::to_string(jobs) + " at a time; " + PathToUtf8(work) + ")";
    return false;
  }
  // 3. The same as the build tested? Then into bin\ beside FM4ever.exe.
  report(0.99, "checking");
  std::map<std::string, std::string> expected;
  std::string why;
  if (!ReadExpectedHashes(kit_.expected, inputs.level, expected, &why)) {
    *error = "Setup is missing a file it checks the game code with.";
    *details = PathToUtf8(kit_.expected) + ": " + why;
    return false;
  }
  const std::vector<std::string> bad = HashMismatches(work, expected);
  if (!bad.empty()) {
    *error = "The game code recompiled on this PC is not the same as the one FM4ever was tested with.";
    for (const std::string& b : bad) {
      *details += b + ": built " + Sha256File(work / b) + ", expected " + expected[b] + "\n";
    }
    *details += std::string("(") + CpuLevelName(inputs.level) + "; " + PathToUtf8(work) + ")";
    if (not_tested) *not_tested = true;
    return false;
  }
  // Into the program folder's bin\, where FM4ever.exe loads them from (Linux: beside FM4ever).
  const fs::path bin = GameCodeFolder(layout_.exe_dir);
  fs::create_directories(bin, ec);
  for (const GameModule& m : kGameModules) {
    const fs::path tmp = bin / (std::string(m.dll) + ".new");
    fs::copy_file(work / m.dll, tmp, fs::copy_options::overwrite_existing, ec);
    if (!ec) fs::rename(tmp, bin / m.dll, ec);
    if (ec) {
      fs::remove(tmp, ec);
      *error = "The game code couldn't be put in FM4ever's folder.";
      *details = PathToUtf8(bin / m.dll) + ": " + ec.message();
      return false;
    }
  }
  // A flat layout's copies beside the exe are of no use now (bin\'s win): gone, as are their stamp's.
  if (!layout_.from_config) {
    UpdateControl quick;
    quick.rename_tries = 1;
    quick.delete_tries = 1;
    MoveFlatGameCode(layout_.exe_dir, quick);
  }
  // The debug files are the developers' to keep (the DLLs are identical); the player's disk space is not.
  for (const GameModule& m : kGameModules) fs::remove(work / (fs::path(m.dll).stem().string() + ".pdb"), ec);
  report(1.0, "done");
  return true;
}
// ---------------------------------------------------------------------------------- converting

namespace {

// One run of the converter's Python: arguments, extra environment, each output line to `line` (on
// this thread), `stop` checked while it runs (the caller makes the stop file). SDL's process API, so
// the same code runs on Linux and macOS. Returns the exit code, -1 if it could not start. kill: when it
// turns true the process is ended (the arcade step's builds, which leave nothing half done outside their
// staging).
int RunPython(const std::vector<std::string>& args, const std::vector<std::pair<std::string, std::string>>& env,
              const fs::path& cwd, const std::function<void(const std::string&)>& line,
              const std::atomic<bool>* kill = nullptr) {
  std::vector<const char*> argv;
  for (const std::string& a : args) argv.push_back(a.c_str());
  argv.push_back(nullptr);
  SDL_Environment* e = SDL_CreateEnvironment(true);
  for (const auto& [k, v] : env) SDL_SetEnvironmentVariable(e, k.c_str(), v.c_str(), true);
  SDL_PropertiesID props = SDL_CreateProperties();
  SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, argv.data());
  SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ENVIRONMENT_POINTER, e);
  const std::string cwd8 = PathToUtf8(cwd);
  SDL_SetStringProperty(props, SDL_PROP_PROCESS_CREATE_WORKING_DIRECTORY_STRING, cwd8.c_str());
  SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_NULL);
  SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP);
  SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_STDERR_TO_STDOUT_BOOLEAN, true);
  SDL_Process* proc = SDL_CreateProcessWithProperties(props);
  SDL_DestroyProperties(props);
  SDL_DestroyEnvironment(e);
  if (!proc) {
    line(std::string("could not start ") + args[0] + ": " + SDL_GetError());
    return -1;
  }
  SDL_IOStream* out = SDL_GetProcessOutput(proc);
  std::string pending;
  char buf[4096];
  int code = -1;
  bool exited = false, killed = false;
  for (;;) {
    if (kill && *kill && !killed && !exited) {
      SDL_KillProcess(proc, true);
      killed = true;
    }
    const size_t n = out ? SDL_ReadIO(out, buf, sizeof(buf)) : 0;
    if (n) {
      pending.append(buf, n);
      for (size_t at; (at = pending.find('\n')) != std::string::npos;) {
        std::string l = pending.substr(0, at);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        line(l);
        pending.erase(0, at + 1);
      }
      continue;
    }
    if (exited) break;
    if (SDL_WaitProcess(proc, false, &code)) {
      exited = true;  // drain what is left
      continue;
    }
    if (out && SDL_GetIOStatus(out) == SDL_IO_STATUS_EOF) {
      SDL_WaitProcess(proc, true, &code);
      exited = true;
      continue;
    }
    SDL_Delay(20);
  }
  if (!pending.empty()) line(pending);
  SDL_DestroyProcess(proc);
  return code;
}

// The converters' environment with the FM4 files they read listed (scripts\data\fm4reads.py) under <stage>\reads,
// as `name`'s (hzbatch.py names each car itself). The lists are looked at only when something didn't convert.
constexpr const char* kFm4ReadsFolder = "reads";
constexpr const char* kSharedReads = "shared", *kPrepareReads = "prepare";
std::vector<std::pair<std::string, std::string>> WithReads(std::vector<std::pair<std::string, std::string>> env,
                                                           const Layout& layout, const fs::path& stage,
                                                           const std::string& name) {
  env.push_back({"FM4_READS", PathToUtf8(stage / kFm4ReadsFolder)});
  env.push_back({"FM4_READS_NAME", name});
  env.push_back({"FM4_READS_GAME", PathToUtf8(layout.paths.game)});
  env.push_back({"FM4_READS_UPDATE", PathToUtf8(layout.paths.update)});
  env.push_back({"FM4_READS_STORE", DisplayPath(ContentStore(layout) / "00000002")});
  return env;
}

// FM4ever's faults and the player's are told apart: what didn't convert is ours only once the FM4 files its
// conversion read are the original ones.
constexpr const char* kOurFault = "This is an FM4ever bug, not a problem with your files.";

// convert_sources.py's lines about files that aren't the ones it knows: FM4's own (its installed packs, its update), or
// the other games'.
struct StagingFaults {
  int fm4 = 0, others = 0;
  void Line(const std::string& l) {
    const size_t at = l.rfind("MISMATCH ", 0) == 0 ? 9 : l.rfind("MISSING ", 0) == 0 ? 8 : 0;
    if (!at) return;
    const bool own = l.compare(at, 15, "horizon/fm4dlc/") == 0 || l.compare(at, 17, "research/tu_media") == 0;
    ++(own ? fm4 : others);
  }
};

// The FM4 files that something which didn't convert has read, against the original ones. Only asked after a
// failure: a run that converts everything checks nothing.
class Fm4Faults {
 public:
  Fm4Faults(const Inventory& inv, const Layout& layout, const fs::path& stage, int jobs, const std::atomic<bool>& cancel,
            std::ostream& log)
      : files_(inv, layout), folder_(stage / kFm4ReadsFolder), jobs_(jobs), cancel_(cancel), log_(log) {}

  // `lists`: whose reads (a car's MediaName, a track's key, "shared", "prepare"). Nothing is checked once stopped.
  Fm4FileReport Of(const std::vector<std::string>& lists) {
    if (cancel_) return {};
    const auto t0 = std::chrono::steady_clock::now();
    const Fm4FileReport r = files_.Check(LoadFm4Reads(folder_, lists), jobs_, &cancel_);
    const std::string found = Fm4FilesDetails(r);
    char secs[32];
    std::snprintf(secs, sizeof(secs), "%.1f", std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    log_ << "setup: " << r.checked << " FM4 files read by " << NameList(lists) << " checked in " << secs << " s: "
         << (found.empty() ? "all original\n" : "\n" + found);
    seen_.Add(r);
    return r;
  }
  // Everything found so far, one line per file (Details).
  std::string Details() const { return Fm4FilesDetails(seen_); }

 private:
  Fm4FileChecker files_;
  fs::path folder_;
  int jobs_;
  const std::atomic<bool>& cancel_;
  std::ostream& log_;
  Fm4FileReport seen_;
};

// The cars (or tracks) that failed by what stopped them: an FM4 file (named), one that couldn't be checked, or FM4ever.
struct FailedByCause {
  std::vector<std::string> ours, unchecked, fm4;
  Fm4FileReport files;
  void Add(const std::string& name, const Fm4FileReport& r) {
    (!r.problems.empty() ? fm4 : !r.no_list.empty() ? unchecked : ours).push_back(name);
    if (!r.problems.empty()) files.Add(r);
  }
  bool empty() const { return ours.empty() && unchecked.empty() && fm4.empty(); }
  // "2 cars of 5 couldn't be converted: a and b. <others> <why>" for each cause; `others` once, with the last.
  std::string Text(size_t total, const char* one, const char* many, const char* done, const std::string& others) const {
    std::string s;
    const auto add = [&](const std::vector<std::string>& names, const std::string& why, bool last) {
      if (names.empty()) return;
      s += (s.empty() ? "" : " ") + Plural(int(names.size()), one, many) + " of " + std::to_string(total) + " couldn't be " + done +
           ": " + NameList(names) + "." + (last ? others : "") + " " + why;
    };
    add(ours, kOurFault, unchecked.empty() && fm4.empty());
    add(unchecked, kFm4FilesNoList, fm4.empty());
    add(fm4, Fm4FilesText(files), true);
    return s;
  }
};
// Why a whole step failed.
std::string CauseText(const Fm4FileReport& r) {
  return !r.problems.empty() ? Fm4FilesText(r) : !r.no_list.empty() ? std::string(kFm4FilesNoList) : std::string(kOurFault);
}
}  // namespace

void SetupApp::SweepPackLeftovers() {
  const ConverterFiles conv = FindConverter(ExecutableFolder());
  std::error_code ec;
  const fs::path script = conv.root / "scripts" / "data" / "pack_install.py";
  if (options_.no_writes || !conv.ok() || !fs::is_regular_file(script, ec)) return;
  const fs::path store = ContentStore(layout_) / "00000002";
  if (!fs::is_directory(store, ec)) return;
  const std::vector<std::pair<std::string, std::string>> env = {
      {"PYTHONUTF8", "1"}, {"PYTHONIOENCODING", "utf-8"}, {"PYTHONDONTWRITEBYTECODE", "1"}, {"PYTHONUNBUFFERED", "1"}};
  const int rc = RunPython({PathToUtf8(conv.python), PathToUtf8(script), "--sweep", PathToUtf8(store)}, env, conv.root,
                           [](const std::string& l) { SDL_Log("install: %s", l.c_str()); });
  if (rc != 0) SDL_Log("install: the content store's leftovers weren't swept (exit %d)", rc);
}

bool SetupApp::RunConversion(const ConvertPlan& plan, uint64_t before, uint64_t weight, std::string* error,
                             std::string* details, int* converted, const Overlap& overlap) {
  (void)before, (void)weight;  // the line's place and weight are its queue item's (ReportLineLocked)
  // the track installs wait for the strings pack (it names the tracks installed when it is built): opened once it is
  // built, or on any way out of here
  struct OpenAtEnd {
    Gate* g;
    ~OpenAtEnd() {
      if (g) g->Open();
    }
  } open_prepared{overlap.prepared};
  const auto t_start = std::chrono::steady_clock::now();
  auto since = [](std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
  };
  const ConverterFiles conv = FindConverter(ExecutableFolder());
  // A short folder beside the saves (paths stay well under Windows' limit), removed at the end.
  const fs::path stage = PacksFolder(layout_) / "fm4_convert";
  const fs::path stop = stage / "stop";
  const fs::path log_path = layout_.paths.user / "fm4_convert.log";
  std::error_code ec;
  auto unlink_game = [&] {
    // data\extracted\disc1 is a link to the installed game: remove the link itself, never what it
    // points at, before the folder goes.
    fs::remove(stage / "data" / "extracted" / "disc1", ec);
  };
  unlink_game();
  fs::remove_all(stage, ec);
  fs::create_directories(stage, ec);
  PrivateLogFile log(log_path, std::ios::binary | std::ios::trunc);
  log << kSetupVersionLine << "\n";
  std::vector<std::string> tail;
  ContentState st;
  {
    std::lock_guard<std::mutex> lock(mu_);
    st = state_;
  }
  // the tracks that follow the cars are staged with them (below): their games' sources too (FM1's disc)
  ConvertPlan sources_plan = plan;
  if (plan.games.count("fm3")) {
    for (const InventoryTrack* t : plan.tracks) sources_plan.games.insert(t->game);
  }
  std::ofstream(stage / "sources.json", std::ios::binary) << ConvertSourcesJson(inv_, st, layout_, sources_plan);

  // Progress: staging the sources is the first third of the cars' line, converting the next six
  // tenths, installing the rest.
  std::map<std::string, std::string> names;
  for (const InventoryPort* p : plan.cars) names[p->media] = p->name.empty() ? p->media : p->name;
  auto report = [&](double frac, const std::string& current, const std::string& phase) {
    std::lock_guard<std::mutex> lock(mu_);
    ReportLineLocked(QueueIndex(install_items_, "Ported cars:"), frac, current, phase);
  };
  int built = 0, installed = 0, failed = 0, donor_sound = 0;
  bool strings_built = false, finished = false;
  // the cars that didn't convert, by name (the message names them), and whether one ran out of memory
  std::vector<std::string> failed_names;
  std::vector<std::string> memory_names;  // those that ran out of memory
  struct FailedCar {
    std::string media, status;
  };
  std::vector<FailedCar> failed_cars;  // the same cars as failed_names
  StagingFaults staging_faults;
  auto name_of = [&](const std::string& media) { return names.count(media) ? names[media] : media; };
  InstallTracker tracker;  // which cars the install step put in, for the record of their revisions
  // shows: the line's progress follows the lines (off for the cars side by side: their lines come in car order,
  // after the cars; the bar follows the cars as they end)
  auto on_line = [&](double base, double span, bool shows = true) {
    return [&, base, span, shows](const std::string& l) {
      log << l << "\n";
      tail.push_back(l);
      if (tail.size() > 40) tail.erase(tail.begin());
      staging_faults.Line(l);
      ConvertProgress cp;
      if (!ParseProgressLine(l, cp)) return;
      NoteCareerLine(cp);
      tracker.OnProgress(cp);
      if (cp.step == "patches") strings_built = true;  // the strings pack comes first
      if (cp.step == "done") finished = true;
      if (cp.step == "built" && cp.status != "OK") {
        ++failed;
        failed_names.push_back(name_of(cp.car));
        failed_cars.push_back({cp.car, cp.status});
        if (RanOutOfMemory(cp.status)) memory_names.push_back(failed_names.back());
      }
      if (!shows && (cp.step == "build" || cp.step == "strings" || cp.step == "patches")) return;
      if (cp.step == "prepare") {
        report(base + span * (cp.total ? double(cp.done) / double(cp.total) : 0.0), "Ported cars: getting their files",
               "reading your discs and packs");
      } else if (cp.step == "strings" || cp.step == "patches") {
        report(base, "Ported cars: preparing", "names and database changes");
      } else if (cp.step == "build") {
        report(base + span * (cp.total ? double(cp.done) / double(cp.total) : 0.0),
               "Converting " + (names.count(cp.car) ? names[cp.car] : cp.car),
               ("car " + std::to_string(cp.done + 1) + " of " + std::to_string(cp.total)).c_str());
      } else if (cp.step == "built" && cp.status == "OK") {
        ++built;
        // built with its sound donor's FM4 engine sound: its own (Forza Motorsport (2023)'s) couldn't be made
        if (cp.what == "donor engine sound") ++donor_sound;
      } else if (cp.step == "install") {
        ++installed;
        report(base + span * (cp.total ? double(cp.done) / double(cp.total) : 0.0), "Ported cars: installing",
               ("car " + std::to_string(cp.done + 1) + " of " + std::to_string(cp.total)).c_str());
      }
    };
  };
  // Cancel: a stop file the converter checks between cars (a car is never left half built). Staging the files
  // (prepare) writes only its own staging folder, so when it hasn't stopped 10 s after the stop file (one long
  // read: a disc image's folder pass, a damaged package) it is ended.
  std::atomic<bool> watching{true}, end_prepare{false};
  std::thread watcher([&] {
    std::error_code wec;
    Uint64 cancelled_at = 0;
    while (watching) {
      if (cancel_ && !fs::exists(stop, wec)) std::ofstream(stop) << "stop\n";
      if (cancel_ && !cancelled_at) cancelled_at = SDL_GetTicks();
      if (cancelled_at && SDL_GetTicks() - cancelled_at > 10000) end_prepare = true;
      SDL_Delay(100);
    }
  });
  const std::string py = PathToUtf8(conv.python);
  const std::string scripts = PathToUtf8(conv.root / "scripts" / "data");
  // FM4_JOBS=1: a converter's own zips on one thread; setup runs the converters side by side instead (and
  // with --jobs=1 everything is one job at a time)
  const std::vector<std::pair<std::string, std::string>> env = {
      {"FM4_DATA", PathToUtf8(stage / "data")}, {"PYTHONUTF8", "1"}, {"PYTHONIOENCODING", "utf-8"},
      {"PYTHONDONTWRITEBYTECODE", "1"}, {"PYTHONUNBUFFERED", "1"}, {"FM4_JOBS", "1"}};
  const auto build_env = WithReads(env, layout_, stage, kSharedReads);
  bool ok = true;
  std::string why;
  // 1. The donor games' files out of the player's sources. With ported tracks to build after the cars (their
  // FM3 sources are in this sources.json when FM3's cars are converted too), their files are staged in the same
  // pass, so each disc image is read once: the staging then stays for RunTrackConversion
  // (kTracksStaged).
  std::vector<std::string> prepare = {py, scripts + "/convert_sources.py", "prepare", PathToUtf8(stage / "sources.json"),
                                      PathToUtf8(stage), "--bundle", PathToUtf8(conv.root / "bundle"), "--progress",
                                      "--stop-file", PathToUtf8(stop)};
  const bool tracks_follow = !plan.tracks.empty() && plan.games.count("fm3") > 0;
  if (tracks_follow) prepare.insert(prepare.end(), {"--also-tracks", TrackKeys(plan)});
  int rc = RunPython(prepare, WithReads(env, layout_, stage, kPrepareReads), stage, on_line(0.0, 0.33), &end_prepare);
  Fm4Faults fm4_faults(inv_, layout_, stage, InstallJobs(options_.jobs), cancel_, log);
  if (rc == 2 || (rc != 0 && end_prepare)) ok = false, why = "stopped";
  else if (rc != 0) {
    ok = false;
    const Fm4FileReport fm4 = fm4_faults.Of({kPrepareReads});
    if (!fm4.problems.empty() && (rc != 3 || staging_faults.others == 0)) {
      why = "Setup couldn't convert the ported cars. " + Fm4FilesText(fm4);
      NoteRestore(fm4.Rows(), "the cars");
    } else if (rc == 3) {
      // every file checked first: Details ends with the list (convert_sources.py's MISMATCH / MISSING lines)
      why = "Some of the cars' files on your discs or packs aren't the versions FM4ever knows: another "
            "edition or dump, or a damaged copy. Details lists them.";
      if (!fm4.problems.empty()) {
        why += " " + Fm4FilesText(fm4);
        NoteRestore(fm4.Rows(), "the cars");
      }
    } else {
      why = "Setup couldn't read the cars' files from your discs and packs. Check they are still where "
            "setup found them, then install again.";
    }
  }
  log << "setup: the files staged in " << int(since(t_start)) << " s\n";
  // The cars that didn't convert, named (with many at once the log's last lines may be another car's).
  auto failed_text = [&] {
    std::string s;
    if (!memory_names.empty()) {
      s = "Your PC ran out of memory converting " + NameList(memory_names) + ". Close other programs and install again.";
    }
    const std::string others_in = failed_names.size() < plan.cars.size() ? " The other cars are installed." : "";
    // The rest by what stopped them. A car of an all-or-nothing pack that only waited for another one goes with that
    // one; the database rows are made before the cars, from the files read for all of them.
    std::map<std::string, Fm4FileReport> known;
    FailedByCause by_cause;
    for (size_t i = 0; i < failed_cars.size(); ++i) {
      if (std::find(memory_names.begin(), memory_names.end(), failed_names[i]) != memory_names.end()) continue;
      const FailedCar* c = &failed_cars[i];
      if (c->status.rfind("FAILED (pack)", 0) == 0) {
        for (const FailedCar& other : failed_cars) {
          if (c->status.find(", and " + other.media + " did not build") != std::string::npos) c = &other;
        }
      }
      if (!known.count(c->media)) {
        std::vector<std::string> lists{c->media};
        if (c->status.rfind("FAILED (database)", 0) == 0) lists.push_back(kSharedReads);
        known[c->media] = fm4_faults.Of(lists);
      }
      by_cause.Add(failed_names[i], known[c->media]);
    }
    if (by_cause.empty()) return s + others_in;
    NoteRestore(by_cause.files.Rows(), "the cars");
    return s + (s.empty() ? "" : " ") + by_cause.Text(plan.cars.size(), "car", "cars", "converted", others_in);
  };
  // The conversion itself stopped, for every car: the FM4 files any of it read.
  auto stopped_text = [&] {
    std::vector<std::string> lists{kSharedReads};
    for (const InventoryPort* p : plan.cars) lists.push_back(p->media);
    const Fm4FileReport fm4 = fm4_faults.Of(lists);
    NoteRestore(fm4.Rows(), "the cars");
    return "Setup couldn't convert the ported cars. " + CauseText(fm4);
  };
  // The tracks' files staged with these (kTracksStaged): with the steps side by side they build now, beside the cars.
  bool tracks_beside = false;
  if (ok && overlap.staged && tracks_follow && !cancel_ && TracksStaged(stage / kTracksStaged, plan)) {
    tracks_beside = true;
    overlap.staged();
  }
  // 2. Convert (the shared strings pack first: on the FM4 packs installed now, with the names of the
  // cars converted before, kept in the names cache).
  const std::string store = DisplayPath(ContentStore(layout_) / "00000002");
  const std::string names_cache = PathToUtf8(layout_.paths.user / kNamesCache);
  std::vector<std::string> options = {"--out", PathToUtf8(stage / "out"), "--progress", "--fm4-store", store,
                                      "--names-cache", names_cache};
  // Forza Motorsport (2023)'s cars: the game's folder the scan found, read in place (never a folder of the scripts' own)
  if (plan.games.count("fm2023")) {
    if (const SourceState* g = st.Find("fm2023.steam"); g && !g->found.empty()) {
      options.insert(options.end(), {"--fm2023", PathToUtf8(g->found)});
    }
  }
  std::vector<std::string> build = {py, scripts + "/hzbatch.py", "build"};
  for (const InventoryPort* p : plan.cars) build.push_back(p->media);
  build.insert(build.end(), options.begin(), options.end());
  build.insert(build.end(), {"--stop-file", PathToUtf8(stop)});
  const auto t_build = std::chrono::steady_clock::now();
  if (ok && overlap.budget) {
    // Side by side: hzbatch.py build in its parts. build-prep (the strings pack, the database patches, each
    // car's plan), then one build-car per car, as many at once as the budget allows (FM2023's longer ones first), each
    // car's lines into the log in car order, then build-finish: the same packs, batch.json and log as build.
    std::vector<std::string> prep = {py, scripts + "/hzbatch.py", "build-prep"};
    for (const InventoryPort* p : plan.cars) prep.push_back(p->media);
    prep.insert(prep.end(), options.begin(), options.end());
    report(0.33, "Ported cars: preparing", "names and database changes");
    rc = RunPython(prep, build_env, stage, on_line(0.33, 0.0), &cancel_);
    if (overlap.prepared) overlap.prepared->Open();
    log << "setup: prepared in " << int(since(t_build)) << " s\n";
    JsonValue jobs_doc;
    std::string jerr;
    {
      std::ifstream jf(stage / "out" / "_batch" / "jobs.json", std::ios::binary);
      const std::string text((std::istreambuf_iterator<char>(jf)), std::istreambuf_iterator<char>());
      if (rc == 0 && (!ParseJson(text, jobs_doc, &jerr) || !jobs_doc.Find("jobs") || !jobs_doc.Find("jobs")->IsArray())) {
        rc = -1;
        log << "setup: the car list of build-prep wasn't read: " << jerr << "\n";
      }
    }
    if (rc == 0 && !cancel_) {
      std::vector<PoolJob> jobs;
      std::vector<std::string> media;
      for (const JsonValue& j : jobs_doc.Find("jobs")->array) {
        const bool newer = j.Bool("newer");
        media.push_back(j.Str("media"));
        PoolJob job;
        job.memory = newer ? kNewerCarJobBytes : kCarJobBytes;
        job.seconds = newer ? double(kNewerCarSeconds) : 4.0;
        std::vector<std::string> args = {py, scripts + "/hzbatch.py", "build-car", media.back()};
        args.insert(args.end(), options.begin(), options.end());
        job.run = [args, &build_env, &stage](const std::function<void(const std::string&)>& line) {
          return RunPython(args, build_env, stage, line);
        };
        jobs.push_back(std::move(job));
      }
      const size_t total = jobs.size();
      size_t ended = 0;
      int crashed = 0;
      auto released = on_line(0.33, 0.6, false);
      RunPool(
          jobs, *overlap.budget, 0, &cancel_,
          [&](size_t i, const PoolResult& r) {
            for (const std::string& l : r.lines) released(l);
            // a car whose process ended with no record (build-car records every car it fails on)
            if (r.ran && r.code != 0) {
              ++crashed;
              failed_names.push_back(name_of(media[i]));
              failed_cars.push_back({media[i], ""});
              if (std::any_of(r.lines.begin(), r.lines.end(), [](const std::string& l) {
                    return RanOutOfMemory(l);
                  })) {
                memory_names.push_back(failed_names.back());
              }
              log << "setup: " << media[i] << ": its converter ended with exit code " << r.code
                  << " and no record: not converted\n";
            }
          },
          [&](size_t, const PoolResult&) {
            ++ended;
            report(0.33 + 0.6 * double(ended) / double(std::max<size_t>(total, 1)), "Converting ported cars",
                   std::to_string(ended) + " of " + std::to_string(total) + " cars done");
          });
      failed += crashed;
      log << "setup: " << total << " cars converted, up to " << overlap.budget->slots() << " at a time, in "
          << int(since(t_build)) << " s\n";
      std::vector<std::string> finish = {py, scripts + "/hzbatch.py", "build-finish"};
      finish.insert(finish.end(), options.begin(), options.end());
      rc = RunPython(finish, build_env, stage, on_line(0.93, 0.0, false));
    }
    if (cancel_ && !finished) why = "stopped";
    if (rc != 0 && !finished) {
      ok = false;
      if (why.empty()) why = stopped_text();
    } else if (failed > 0) {
      why = failed_text();

    }
    if (ok && donor_sound > 0) {
      const bool one = donor_sound == 1;
      why += std::string(why.empty() ? "" : " ") + Plural(donor_sound, "car", "cars") + (one ? " plays" : " play") +
             " an FM4 engine sound instead of " + (one ? "its" : "their") +
             " own: setup couldn't convert the Forza Motorsport (2023) sound." + (why.empty() ? std::string(" ") + kOurFault : "");
    }
  } else if (ok) {
    rc = RunPython(build, build_env, stage, on_line(0.33, 0.6));
    if (overlap.prepared) overlap.prepared->Open();
    log << "setup: converted in " << int(since(t_build)) << " s\n";
    if (rc != 0 && !finished) {
      // stopped part way (a fault of FM4ever's): the cars finished before it, with the strings pack, still go in
      ok = false;
      why = stopped_text();
    } else if (failed > 0) {
      why = failed_text();

    }
    if (ok && donor_sound > 0) {
      const bool one = donor_sound == 1;
      why += std::string(why.empty() ? "" : " ") + Plural(donor_sound, "car", "cars") + (one ? " plays" : " play") +
             " an FM4 engine sound instead of " + (one ? "its" : "their") +
             " own: setup couldn't convert the Forza Motorsport (2023) sound." + (why.empty() ? std::string(" ") + kOurFault : "");
    }
  }
  // 3. Install what was converted, as hzbatch.py install does (the shared strings pack too).
  if (strings_built && (ok || built > 0)) {
    std::vector<std::string> inst = {py, scripts + "/hzbatch.py", "install", PathToUtf8(PacksFolder(layout_)), "--out",
                                     PathToUtf8(stage / "out"), "--progress", "--only"};
    for (const InventoryPort* p : plan.cars) inst.push_back(p->media);
    const int irc = RunPython(inst, env, stage, on_line(0.93, 0.07));
    if (irc != 0) {
      ok = false;
      why = "The converted cars couldn't be installed. Install again to try once more.";
    }
    // Each car's revision once it is in; a car that didn't build was skipped by the install, its old pack untouched.
    // With it, the engine sound of a car that gets its own: its own or its sound donor's; and whether a
    // Horizon car had Horizon's title update.
    std::string rerr;
    std::lock_guard<std::mutex> record(record_mu_);
    const std::vector<std::string> in = tracker.Installed(irc == 0);
    if (!RecordInstalled(PortsRecordPath(layout_), CarRevisions(plan, in), CarSounds(plan, in, tracker),
                         CarTitleUpdates(inv_, st, plan, in), &rerr)) {
      log << "the record of the installed revisions: " << rerr << "\n";
    }
  }
  log << "setup: the cars' step took " << int(since(t_start)) << " s\n";
  watching = false;
  watcher.join();
  log.close();
  if (tracks_beside) {
    // the tracks build in this staging now (RunTrackConversion removes it at its end): only the cars' build folders
    // (gigabytes) and this run's own files go
    fs::remove_all(stage / "out", ec);
  } else if (tracks_follow && !cancel_ && fs::exists(stage / kTracksStaged, ec)) {
    // the tracks' files are staged too: the staging stays for RunTrackConversion, without the cars' build
    // folders (gigabytes) and this run's own files
    fs::remove_all(stage / "out", ec);
    fs::remove(stage / "sources.json", ec);
  } else {
    unlink_game();
    fs::remove_all(stage, ec);
  }
  *converted = installed;
  if (cancel_ && why == "stopped") {
    *error = "";
    return true;  // stopped by what finished is installed
  }
  if (!why.empty() || !ok) {
    *error = why.empty() ? "Setup couldn't convert the ported cars. " + std::string(kOurFault) : why;
    for (const std::string& l : tail) *details += l + "\n";
    *details += fm4_faults.Details();
    *details += "(the whole log: " + PathToUtf8(log_path) + "; " + kSetupVersionLine + ")";
    return false;
  }
  return true;
}

// The loading screen's controller pictures: FM4ever ships, per pad style, the pad with its
// lines and labels on nothing (art\prompts\<style>\loading_overlay.png); the picture itself sits on
// the game's own backdrop, so it is put together here from the player's installed game
// (scripts\data\prompt_pictures.py: Media\UI\Textures.zip's backdrop, the overlay over it, loading.png
// beside it; the old pad comes out by art\prompts\loading_backdrop_patch.png, a difference patch on the
// player's backdrop). Nothing of the game's ships. Done when a style's loading.png is missing or older
// than its overlay, the patch or the game's file; quick (about 20 s) and quiet: without it the game shows
// its own picture there. Its output goes to fm4_prompts.log beside the saves.
void SetupApp::ComposePromptPictures() {
  if (options_.no_writes) return;
  std::lock_guard<std::mutex> one_at_a_time(prompts_mu_);
  const ConverterFiles conv = FindConverter(ExecutableFolder());
  if (!conv.ok()) return;
  const fs::path textures = layout_.paths.game / "Media" / "UI" / "Textures.zip";
  std::error_code ec;
  if (!fs::is_regular_file(textures, ec)) return;
  // The art folder, as FM4ever.exe finds it: fm4.toml's fm4_wide_art_dir (relative to the exe).
  fs::path art = layout_.exe_dir / "art";
  {
    std::ifstream toml(layout_.exe_dir / "fm4.toml", std::ios::binary);
    for (std::string line; std::getline(toml, line);) {
      const size_t key = line.find("fm4_wide_art_dir");
      const size_t q0 = line.find('"'), q1 = line.rfind('"');
      if (key == std::string::npos || line.find_first_not_of(" \t") != key || q0 == std::string::npos ||
          q1 <= q0) {
        continue;
      }
      const fs::path dir = ResolveSetting(layout_.exe_dir, line.substr(q0 + 1, q1 - q0 - 1));
      if (!dir.empty()) art = dir;
    }
  }
  const fs::path prompts = art / "prompts";
  bool stale = false;
  auto game_time = fs::last_write_time(textures, ec);
  {
    std::error_code pec;
    const auto patch_time = fs::last_write_time(prompts / "loading_backdrop_patch.png", pec);
    if (!pec && patch_time > game_time) game_time = patch_time;
  }
  for (const char* style : {"xbox", "playstation", "nintendo", "nintendo_swap"}) {
    const fs::path overlay = prompts / style / "loading_overlay.png";
    const fs::path picture = prompts / style / "loading.png";
    if (!fs::is_regular_file(overlay, ec)) continue;
    std::error_code pec;
    const auto made = fs::last_write_time(picture, pec);
    if (pec || made < fs::last_write_time(overlay, ec) || made < game_time) stale = true;
  }
  if (!stale) return;
  SDL_Log("controller pictures: out of date, making them");
  const uint64_t t0 = SDL_GetTicks();
  PrivateLogFile log(layout_.paths.user / "fm4_prompts.log", std::ios::binary | std::ios::trunc);
  log << kSetupVersionLine << "\n";
  const std::vector<std::pair<std::string, std::string>> env = {
      {"PYTHONUTF8", "1"}, {"PYTHONIOENCODING", "utf-8"}, {"PYTHONDONTWRITEBYTECODE", "1"}, {"PYTHONUNBUFFERED", "1"}};
  // (the script makes the styles side by side, one process each)
  const int rc = RunPython({PathToUtf8(conv.python), PathToUtf8(conv.root / "scripts" / "data" / "prompt_pictures.py"),
                            PathToUtf8(textures), PathToUtf8(prompts)},
                           env, prompts, [&log](const std::string& l) { log << l << "\n"; });
  log << "exit " << rc << "\n";
  SDL_Log("controller pictures: made in %.1f s (exit %d)", (SDL_GetTicks() - t0) / 1000.0, rc);
}

// After FM4 packs are installed: the shared strings pack again, on the packs installed now, from the names
// cache (no donor game needed; hzbatch.py strings). Only FM4's update files, the link to the game and the
// bundle are staged.
bool SetupApp::RunNamesRefresh(uint64_t before, uint64_t weight, std::string* error, std::string* details) {
  const ConverterFiles conv = FindConverter(ExecutableFolder());
  const fs::path stage = PacksFolder(layout_) / "fm4_convert";
  const fs::path log_path = layout_.paths.user / "fm4_convert.log";
  std::error_code ec;
  auto unlink_game = [&] { fs::remove(stage / "data" / "extracted" / "disc1", ec); };
  unlink_game();
  fs::remove_all(stage, ec);
  fs::create_directories(stage, ec);
  PrivateLogFile log(log_path, std::ios::binary | std::ios::trunc);
  log << kSetupVersionLine << "\n";
  std::vector<std::string> tail;
  ContentState st;
  {
    std::lock_guard<std::mutex> lock(mu_);
    st = state_;
  }
  std::ofstream(stage / "sources.json", std::ios::binary) << ConvertSourcesJson(inv_, st, layout_, ConvertPlan{});
  (void)before, (void)weight;  // the line's place and weight are its queue item's (ReportLineLocked)
  auto report = [&](double frac, const char* phase) {
    std::lock_guard<std::mutex> lock(mu_);
    ReportLineLocked(install_items_.empty() ? 0 : install_items_.size() - 1, frac, names_line_, phase);
  };
  auto on_line = [&](const std::string& l) {
    log << l << "\n";
    tail.push_back(l);
    if (tail.size() > 40) tail.erase(tail.begin());
    if (ConvertProgress cp; ParseProgressLine(l, cp)) NoteCareerLine(cp);
  };
  const std::string py = PathToUtf8(conv.python);
  const std::string scripts = PathToUtf8(conv.root / "scripts" / "data");
  const std::vector<std::pair<std::string, std::string>> env = {
      {"FM4_DATA", PathToUtf8(stage / "data")}, {"PYTHONUTF8", "1"}, {"PYTHONIOENCODING", "utf-8"},
      {"PYTHONDONTWRITEBYTECODE", "1"}, {"PYTHONUNBUFFERED", "1"}};
  report(0.0, "getting ready");
  int rc = RunPython({py, scripts + "/convert_sources.py", "prepare", PathToUtf8(stage / "sources.json"),
                      PathToUtf8(stage), "--bundle", PathToUtf8(conv.root / "bundle"), "--strings-only"},
                     env, stage, on_line);
  if (rc == 0) {
    report(0.3, "names and pictures for the new packs");
    rc = RunPython({py, scripts + "/hzbatch.py", "strings", "--if-changed", "--out", PathToUtf8(stage / "out"),
                    "--fm4-store", DisplayPath(ContentStore(layout_) / "00000002"), "--names-cache",
                    PathToUtf8(layout_.paths.user / kNamesCache), "--install", PathToUtf8(PacksFolder(layout_))},
                   env, stage, on_line);
  }
  report(1.0, "done");
  log.close();
  unlink_game();
  fs::remove_all(stage, ec);
  if (rc != 0) {
    *error = "The names list wasn't updated for the packs just installed, so their cars may show without a "
             "name. Install again to try once more; if it happens again, it's a fault in FM4ever.";
    for (const std::string& l : tail) *details += l + "\n";
    *details += "(the whole log: " + PathToUtf8(log_path) + "; " + kSetupVersionLine + ")";
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------------- the arcade cars

// When due and the window is idle: the arcade folder looked at (only there: fm4setup/arcade.h), and its cars
// converted on the arcade thread. Nothing is shown; with no arcade folder nothing is written either.
void SetupApp::MaybeStartArcade() {
  if (!arcade_due_ || options_.no_writes || arcade_busy_ || job_ != Job::kNone) return;
  if (PacksFolderMissing(layout_)) return;  // The packs' drive isn't connected
  // Not until an earlier update is settled, nor under one of its screens.
  if (!normal_started_ || update_unfinished_ || update_screen_ != UpdateScreen::kNone) return;
  if (arcade_worker_.joinable()) arcade_worker_.join();
  ContentState st;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (!have_state_) return;
    st = state_;
  }
  if (GameRunning() || AnyFm4everRunning()) return;  // never while a game runs; due again on a later frame
  arcade_due_ = false;
  // The converter reads FM4's own files: the game and its update must be in.
  for (const char* id : {"fm4.disc1", "fm4.tu8"}) {
    const SourceState* s = st.Find(id);
    if (!s || s->light != Light::kInstalled) return;
  }
  const ConverterFiles conv = FindConverter(ExecutableFolder());
  std::error_code ec;
  if (!conv.ok() || ConvertPathTooLong(layout_) || !fs::exists(conv.root / "scripts" / "data" / "model3car.py", ec)) return;
  ArcadeScan scan = ScanArcadeFolder(ArcadeFolder(layout_));
  if (!scan.folder) return;
  std::vector<ArcadeCar> cars;
  std::string err;
  // The set's revision against the record: installed cars of an older one are converted again only when
  // the player pressed the update button; otherwise they are counted for Optional content's line.
  ArcadeRevision rev;
  if (!LoadArcadeRegistry(conv.root / "scripts" / "data" / "arcade_cars.json", cars, &err, &rev.set_rev)) {
    scan.log.push_back("arcade: the cars' list wasn't read: " + err);
    cars.clear();
  }
  rev.recorded = LoadPortsRecord(PortsRecordPath(layout_)).revs;
  {
    std::lock_guard<std::mutex> lock(mu_);
    rev.update = arcade_update_requested_;
  }
  ArcadePlan plan = PlanArcade(cars, scan, layout_,
                               ArcadeDonorsOf(conv.root / "bundle" / "data" / "horizon" / "fm4packs.json", layout_), &rev);
  {
    std::lock_guard<std::mutex> lock(mu_);
    arcade_behind_ = rev.update ? 0 : plan.behind;
    arcade_update_requested_ = false;  // asked once: this run takes it, or it can't be made now
  }
  if (rev.update) scan.log.push_back("arcade: updating " + std::to_string(plan.behind) + " cars to the set's revision " + std::to_string(rev.set_rev));
  for (const std::string& l : plan.log) scan.log.push_back(l);
  if (plan.jobs.empty() && plan.remove.empty()) {
    if (!scan.log.empty()) {
      // nothing to convert; what was found (or found wrong) goes in the log only
      PrivateLogFile log(layout_.paths.user / "fm4_arcade.log", std::ios::binary | std::ios::trunc);
      log << kSetupVersionLine << "\n";
      for (const std::string& l : scan.log) log << l << "\n";
      log << "arcade: nothing to convert\n";
    }
    return;
  }
  arcade_stop_ = false;
  arcade_busy_ = true;
  arcade_worker_ = std::thread([this, plan = std::move(plan), lines = std::move(scan.log)]() mutable {
    RunArcade(std::move(plan), std::move(lines));
    arcade_busy_ = false;
  });
}

void SetupApp::StopArcade() {
  arcade_stop_ = true;
  if (arcade_worker_.joinable()) arcade_worker_.join();
  arcade_stop_ = false;
}

// On the arcade thread, in two phases.
// 1. Building (stopped at once by arcade_stop_: nothing outside the staging is written): FM4's files the builds
//    read staged (convert_sources.py prepare: the game linked, its update's and the installed packs' files, the
//    bundle), then every planned car built into the staging (model3car.py build, from the player's ROM zips;
//    voices from the sets found, never a recording).
// 2. The store (short, run to its end once begun; - PLAY waits for the step): the
//    installed cars removed when the set can't be complete (as hzcar.py uninstall
//    does), or the built set installed together (model3car.py install, the ported
//    cars' content store; a car that didn't build and none goes in), and the shared
//    strings pack rebuilt, which names the arcade cars (hzbatch.py strings).
// Log: <user>\fm4_arcade.log. The staging is deleted at the end.
void SetupApp::RunArcade(ArcadePlan plan, std::vector<std::string> scan_log) {
  const std::vector<ArcadeJob>& jobs = plan.jobs;
  const Layout layout = layout_;
  const ConverterFiles conv = FindConverter(ExecutableFolder());
  const fs::path stage = PacksFolder(layout) / "fm4_arcade";
  std::error_code ec;
  auto unlink_game = [&] { fs::remove(stage / "data" / "extracted" / "disc1", ec); };
  unlink_game();
  fs::remove_all(stage, ec);
  fs::create_directories(stage, ec);
  PrivateLogFile log(layout.paths.user / "fm4_arcade.log", std::ios::binary | std::ios::trunc);
  log << kSetupVersionLine << "\n";
  for (const std::string& l : scan_log) log << l << "\n";
  auto on_line = [&log](const std::string& l) { log << l << "\n"; };
  ContentState st;
  {
    std::lock_guard<std::mutex> lock(mu_);
    st = state_;
  }
  std::ofstream(stage / "sources.json", std::ios::binary) << ConvertSourcesJson(inv_, st, layout, ConvertPlan{});
  const std::string py = PathToUtf8(conv.python);
  const std::string scripts = PathToUtf8(conv.root / "scripts" / "data");
  const std::string store = DisplayPath(ContentStore(layout) / "00000002");
  const std::vector<std::pair<std::string, std::string>> env = {
      {"FM4_DATA", PathToUtf8(stage / "data")}, {"PYTHONUTF8", "1"}, {"PYTHONIOENCODING", "utf-8"},
      {"PYTHONDONTWRITEBYTECODE", "1"}, {"PYTHONUNBUFFERED", "1"}, {"FM4_JOBS", "1"}};
  int installed = 0, failed = 0, removed = 0;
  // the toast (a car to build): the staging, each car, the store and names
  if (!jobs.empty()) {
    std::lock_guard<std::mutex> lock(mu_);
    arcade_toast_ = {true, int(jobs.size()) + 2, 0, SDL_GetTicks()};
  }
  // ---- 1. building: the staging only
  int rc = 0;
  if (!jobs.empty() || !plan.remove.empty()) {  // the builds and the names pack read them
    log << "== FM4's files\n";
    rc = RunPython({py, scripts + "/convert_sources.py", "prepare", PathToUtf8(stage / "sources.json"), PathToUtf8(stage),
                    "--bundle", PathToUtf8(conv.root / "bundle")},
                   env, stage, on_line, &arcade_stop_);
  }
  ArcadeToastStep(1);
  if (rc != 0 && !arcade_stop_) {
    log << "arcade: FM4's files for the cars weren't staged (exit " << rc << "): nothing converted\n";
    failed = int(jobs.size());
  }
  // the converters' --out folder: prepare's bundle puts each car's car-select picture there (FM4's garage
  // render the dev build captured, out\<MediaName>\art\; without one the importer draws it)
  const fs::path out = stage / "out";
  std::vector<char> built(jobs.size(), 0);
  std::vector<double> secs(jobs.size(), 0.0);
  // The cars side by side, as many at once as the cores and memory allow (--jobs=1: one at a time), each car's
  // lines into the log in the plan's order; a stop ends the running builds at once (a part-built car stays in the
  // staging only).
  JobBudget budget(InstallJobs(options_.jobs), InstallJobMemory());
  std::vector<PoolJob> pool;
  for (const ArcadeJob& j : jobs) {
    PoolJob p;
    p.memory = kArcadeCarJobBytes;
    std::vector<std::string> args = {py, scripts + "/model3car.py"};
    for (const std::string& a : ArcadeBuildArgs(j, out, ContentStore(layout) / "00000002")) args.push_back(a);
    p.run = [this, args, &env, &stage](const std::function<void(const std::string&)>& line) {
      return RunPython(args, env, stage, line, &arcade_stop_);
    };
    pool.push_back(std::move(p));
  }
  int ended = 0;
  if (rc == 0 && !arcade_stop_) {
    RunPool(
        pool, budget, 0, &arcade_stop_,
        [&](size_t i, const PoolResult& r) {
          const ArcadeJob& j = jobs[i];
          if (!r.ran || arcade_stop_) return;
          log << "== " << j.car.media << " (" << PathToUtf8(j.rom.filename()) << ")\n";
          for (const std::string& l : r.lines) log << l << "\n";
          if (r.code != 0 || !fs::is_directory(out / j.car.media / "pack" / PathFromUtf8(j.car.package), ec)) {
            log << "arcade: " << j.car.media << " not converted (exit " << r.code << ")\n";
            ++failed;
          } else {
            built[i] = 1;
            fs::remove_all(out / j.car.media / "stage", ec);  // the package is what goes in
          }
          secs[i] = r.seconds;
        },
        [&](size_t, const PoolResult&) { ArcadeToastStep(++ended + 1); });
  }
  // ---- 2. the store: only when the building ran to its end; then without a stop
  bool stored = false;
  if (rc == 0 && !arcade_stop_) {
    stored = true;
    // the arcade cars all or none (PlanArcade): when the set can't be complete, the installed ones go
    for (const ArcadeCar& c : plan.remove) {
      const fs::path cs = ContentStore(layout);
      std::error_code rec;
      fs::remove_all(cs / "00000002" / PathFromUtf8(c.package), rec);
      if (!rec) fs::remove(cs / "Headers" / "00000002" / PathFromUtf8(c.package + ".header"), rec);
      if (rec) {
        log << "arcade: " << c.media << " not removed (" << rec.message() << ")\n";
      } else {
        ++removed;
        log << "arcade: " << c.media << " removed (the arcade set is incomplete)\n";
        std::string rerr;
        if (!ForgetInstalled(PortsRecordPath(layout), {c.package}, &rerr)) log << "arcade: the record: " << rerr << "\n";
      }
    }
    // the set together: a car that didn't build and none of them goes in
    const bool broken = std::find(built.begin(), built.end(), char(0)) != built.end();
    for (size_t i = 0; i < jobs.size(); ++i) {
      const ArcadeJob& j = jobs[i];
      if (!built[i]) continue;
      if (broken) {
        log << "arcade: " << j.car.media << " not installed (another arcade car didn't convert)\n";
        ++failed;
        continue;
      }
      const int irc = RunPython({py, scripts + "/model3car.py", "install", j.car.media, PathToUtf8(PacksFolder(layout)),
                                 "--out", PathToUtf8(out)},
                                env, stage, on_line);
      if (irc == 0) {
        ++installed;
        char buf[64];
        std::snprintf(buf, sizeof(buf), " (built in %.1f s)", secs[i]);
        log << "arcade: " << j.car.media << " installed" << buf << "\n";
        // its revision, now that it is in
        std::string rerr;
        if (!RecordInstalled(PortsRecordPath(layout), {{j.car.package, plan.set_rev}}, &rerr)) {
          log << "arcade: the record: " << rerr << "\n";
        }
      } else {
        ++failed;
        log << "arcade: " << j.car.media << " not installed (exit " << irc << ")\n";
      }
    }
    // their names (the strings pack names every arcade car; its ported cars' names from the names cache)
    if (installed > 0 || removed > 0) {
      log << "== names\n";
      const int nrc = RunPython({py, scripts + "/hzbatch.py", "strings", "--cars-from-cache", "--out",
                                 PathToUtf8(stage / "out"), "--fm4-store", store, "--names-cache",
                                 PathToUtf8(layout.paths.user / kNamesCache), "--install", PathToUtf8(PacksFolder(layout))},
                                env, stage, on_line);
      if (nrc != 0) log << "arcade: the names pack wasn't rebuilt (exit " << nrc << ")\n";
    }
    ArcadeToastStep(int(jobs.size()) + 2);
  }
  log << "arcade: " << installed << " installed, " << failed << " not converted"
      << (removed ? ", " + std::to_string(removed) + " removed" : std::string())
      << (arcade_stop_ && !stored ? ", stopped before the store was touched (all on the next start)"
                                                         : "")
      << "\n";
  log.close();
  unlink_game();
  fs::remove_all(stage, ec);
  std::lock_guard<std::mutex> lock(mu_);
  arcade_installed_ = installed;
  arcade_failed_ = failed;
  arcade_toast_.on = false;  // the toast fades out
}

void SetupApp::ArcadeToastStep(int done) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!arcade_toast_.on || done <= arcade_toast_.done) return;
  arcade_toast_.done = std::min(done, arcade_toast_.total);
  arcade_toast_.step_ms = SDL_GetTicks();
}

bool SetupApp::AutoInstallArcade(std::string* report) {
  if (!WaitForUpdateWork()) {
    *report = "an earlier update isn't settled";
    return false;
  }
  JoinWorker();  // the first scan
  job_ = Job::kNone;
  arcade_due_ = true;
  MaybeStartArcade();
  if (!arcade_busy_ && !arcade_worker_.joinable()) {
    *report = "nothing converted (no arcade folder, nothing in it to convert, or the game not installed)";
    return true;
  }
  if (options_.arcade_stop_after_s > 0) {
    // a stop as a game starting or setup closing makes it (tests: nothing reaches the store before the last phase)
    const uint64_t until = SDL_GetTicks() + uint64_t(options_.arcade_stop_after_s) * 1000;
    while (arcade_busy_ && SDL_GetTicks() < until) SDL_Delay(50);
    arcade_stop_ = true;
  }
  if (arcade_worker_.joinable()) arcade_worker_.join();
  std::lock_guard<std::mutex> lock(mu_);
  *report = "arcade: " + std::to_string(arcade_installed_) + " installed, " + std::to_string(arcade_failed_) +
            " not converted (" + PathToUtf8(layout_.paths.user / "fm4_arcade.log") + ")";
  return arcade_failed_ == 0;
}

// The ported tracks: their files out of the player's discs and packs (convert_sources.py
// prepare --tracks: only the files the builds read, each checked by its SHA-1; the art that ships with setup), each
// track built (scripts\tracks\fm3env.py build: the contrast flags and the car cube fix are part of it) and
// installed, its build folder deleted, then the shared strings pack rebuilt so it names the tracks now installed
// (hzbatch.py strings, the ported cars' names from the names cache). The staging is deleted at the end.
bool SetupApp::RunTrackConversion(const ConvertPlan& plan, uint64_t before, uint64_t weight, std::string* error,
                                  std::string* details, int* built, const Overlap& overlap) {
  (void)before;  // the line's place is its queue item's (ReportLineLocked)
  const auto t_start = std::chrono::steady_clock::now();
  auto since = [](std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
  };
  const ConverterFiles conv = FindConverter(ExecutableFolder());
  const fs::path stage = PacksFolder(layout_) / "fm4_convert";
  const fs::path stop = stage / "stop";
  const fs::path log_path = layout_.paths.user / "fm4_tracks.log";
  std::error_code ec;
  auto unlink_game = [&] { fs::remove(stage / "data" / "extracted" / "disc1", ec); };
  // The cars' staging may hold the tracks' files already (RunConversion, --also-tracks): then it stays and
  // this run stages nothing. Anything else there is an earlier run's: removed (never beside the cars' step, which
  // starts this one only once the files are staged).
  const bool prestaged = overlap.cars_done || TracksStaged(stage / kTracksStaged, plan);
  if (!prestaged) {
    unlink_game();
    fs::remove_all(stage, ec);
  }
  fs::create_directories(stage, ec);
  PrivateLogFile log(log_path, std::ios::binary | std::ios::trunc);
  log << kSetupVersionLine << "\n";
  std::vector<std::string> tail;
  ContentState st;
  {
    std::lock_guard<std::mutex> lock(mu_);
    st = state_;
  }
  // beside the cars' step, the staging's sources.json is theirs (and read already); the tracks need none of their own
  if (!overlap.cars_done) {
    std::ofstream(stage / "sources.json", std::ios::binary) << ConvertSourcesJson(inv_, st, layout_, plan);
  }
  auto report = [&](double frac, const std::string& current, const std::string& phase) {
    std::lock_guard<std::mutex> lock(mu_);
    ReportLineLocked(QueueIndex(install_items_, "Ported tracks:"), frac, current, phase);
  };
  // Shares of the line: staging, each track by its expected time, the names.
  const double total_s = double(weight / kBytesPerSecond);
  const double stage_s = prestaged ? 0.0 : TrackStageSeconds(plan.tracks);
  const double stage_share = stage_s / total_s, names_share = 10.0 / total_s;
  StagingFaults staging_faults;
  auto on_line = [&](double base, double span) {
    return [&, base, span](const std::string& l) {
      log << l << "\n";
      tail.push_back(l);
      if (tail.size() > 40) tail.erase(tail.begin());
      staging_faults.Line(l);
      ConvertProgress cp;
      if (!ParseProgressLine(l, cp)) return;
      NoteCareerLine(cp);
      if (span > 0 && cp.step == "prepare") {
        report(base + span * (cp.total ? double(cp.done) / double(cp.total) : 0.0), "Ported tracks: getting their files",
               "reading your discs and packs");
      }
    };
  };
  // Cancel: the stop file; staging the files (prepare) is ended when it hasn't stopped 10 s after it (as the cars').
  std::atomic<bool> watching{true}, end_prepare{false};
  std::thread watcher([&] {
    std::error_code wec;
    Uint64 cancelled_at = 0;
    while (watching) {
      if (cancel_ && !fs::exists(stop, wec)) std::ofstream(stop) << "stop\n";
      if (cancel_ && !cancelled_at) cancelled_at = SDL_GetTicks();
      if (cancelled_at && SDL_GetTicks() - cancelled_at > 10000) end_prepare = true;
      SDL_Delay(100);
    }
  });
  const std::string py = PathToUtf8(conv.python);
  const std::string scripts = PathToUtf8(conv.root / "scripts" / "data");
  const std::string tracks_py = PathToUtf8(conv.root / "scripts" / "tracks" / "fm3env.py");
  const std::string cut_py = PathToUtf8(conv.root / "scripts" / "tracks" / "fm3cut.py");
  const std::string fm1_py = PathToUtf8(conv.root / "scripts" / "tracks" / "fm1env.py");
  // FM4_JOBS: a builder's own zip threads; one with the builds side by side or one at a time (--jobs=1)
  const std::vector<std::pair<std::string, std::string>> env = {
      {"FM4_DATA", PathToUtf8(stage / "data")}, {"PYTHONUTF8", "1"}, {"PYTHONIOENCODING", "utf-8"},
      {"PYTHONDONTWRITEBYTECODE", "1"}, {"PYTHONUNBUFFERED", "1"}, {"FM4_JOBS", "1"}};
  Fm4Faults fm4_faults(inv_, layout_, stage, InstallJobs(options_.jobs), cancel_, log);
  std::string keys;
  for (const InventoryTrack* t : plan.tracks) keys += (keys.empty() ? "" : ",") + t->key;
  bool ok = true;
  std::string why;
  int installed = 0, failed = 0;
  std::vector<std::string> failed_names;  // the tracks that didn't build, named in the message
  std::vector<std::string> failed_keys;   // the same tracks' keys
  std::vector<std::string> memory_names;  // those of them that ran out of memory
  // 1. The tracks' files out of the player's sources (unless the cars' staging has them).
  report(0.0, "Ported tracks: getting their files", "reading your discs and packs");
  int rc = 0;
  if (prestaged) {
    log << "the tracks' files: staged with the cars' (" << kTracksStaged << ")\n";
  } else {
    rc = RunPython({py, scripts + "/convert_sources.py", "prepare", PathToUtf8(stage / "sources.json"),
                    PathToUtf8(stage), "--tracks", keys, "--bundle", PathToUtf8(conv.root / "bundle"), "--progress",
                    "--stop-file", PathToUtf8(stop)},
                   WithReads(env, layout_, stage, kPrepareReads), stage, on_line(0.0, stage_share), &end_prepare);
  }
  if (rc == 2 || (rc != 0 && end_prepare)) ok = false, why = "stopped";
  else if (rc != 0) {
    ok = false;
    const Fm4FileReport fm4 = fm4_faults.Of({kPrepareReads});
    if (!fm4.problems.empty() && (rc != 3 || staging_faults.others == 0)) {
      why = "Setup couldn't build the ported tracks. " + Fm4FilesText(fm4);
      NoteRestore(fm4.Rows(), "the tracks");
    } else if (rc == 3) {
      why = "Some of the tracks' files on your discs or packs aren't the versions FM4ever knows: another "
            "edition or dump, or a damaged copy. Details lists them.";
      if (!fm4.problems.empty()) {
        why += " " + Fm4FilesText(fm4);
        NoteRestore(fm4.Rows(), "the tracks");
      }
    } else {
      why = "Setup couldn't read the tracks' files from your discs and packs. Check they are still where "
            "setup found them, then install again.";
    }
  }
  // 2. Each track built and installed, its build folder deleted before the next (a short folder name: the
  // packs' files reach 143 characters below it). Side by side (overlap.budget): every track building at once in
  // its own build folder, the longest first, each one's lines into the log in track order; installed in track order
  // once built (and once the cars' strings pack is made, overlap.prepared), its build folder deleted then.
  const fs::path out = stage / "t";
  // a ported track (fm3env.py), FM3's scenery FM4 cut from a shared track (fm3cut.py) or FM1's Tokyo Circuit
  // (fm1env.py): the same steps
  auto builder_of = [&](const InventoryTrack& t) {
    return t.builder == "fm3cut" ? cut_py : t.builder == "fm1env" ? fm1_py : tracks_py;
  };
  auto build_args = [&](const InventoryTrack& t) {
    const bool cut = t.builder == "fm3cut", fm1 = t.builder == "fm1env";
    std::vector<std::string> bargs = {py, builder_of(t), "build", t.key, "--out", PathToUtf8(out)};
    if (!cut) bargs.insert(bargs.end(), {"--stage", PathToUtf8(out / t.key / "s")});
    if (fm1) {
      // from the staged disc files; the art from the patches that ship; minutes of work, so its progress and the stop
      // file count (FM3's builds take seconds)
      bargs.insert(bargs.end(), {"--source", PathToUtf8(stage / "data" / "fm1" / "disc1"), "--no-cache", "--art-patches",
                                 "--progress", "--stop-file", PathToUtf8(stop)});
    }
    return bargs;
  };
  // after a build (rc its exit code): installed, its revision recorded, its build folder deleted
  auto install_track = [&](const InventoryTrack& t, int rc) {
    if (rc == 0) {
      rc = RunPython({py, builder_of(t), "install", t.key, PathToUtf8(PacksFolder(layout_)), "--out", PathToUtf8(out)}, env,
                     stage, on_line(0.0, 0.0));
    }
    if (rc == 0) {
      ++installed;
      // its revision, now that it is in; a track that didn't build was never installed over
      std::string rerr;
      std::lock_guard<std::mutex> record(record_mu_);
      if (!RecordInstalled(PortsRecordPath(layout_), {{t.package, t.rev}}, &rerr)) {
        log << "the record of the installed revisions: " << rerr << "\n";
      }
    } else {
      ++failed;
      failed_names.push_back(t.name);
      failed_keys.push_back(t.key);
      log << "setup: " << t.key << " not built or not installed (exit code " << rc << ")\n";
    }
    fs::remove_all(out / t.key, ec);
  };
  const auto t_builds = std::chrono::steady_clock::now();
  if (ok && overlap.budget && !plan.tracks.empty()) {
    const size_t n = plan.tracks.size();
    std::mutex fm;
    std::vector<double> frac(n, 0.0);
    std::atomic<size_t> ended{0};
    double sum_s = 0;
    for (const InventoryTrack* t : plan.tracks) sum_s += double(TrackSeconds(t->key));
    auto show = [&] {
      double f = 0;
      std::string current = "Building ported tracks";
      size_t left = 0, last = 0;
      {
        std::lock_guard<std::mutex> lock(fm);
        for (size_t i = 0; i < n; ++i) {
          f += frac[i] * double(TrackSeconds(plan.tracks[i]->key));
          if (frac[i] < 1.0) ++left, last = i;
        }
      }
      if (left == 1) current = "Building " + plan.tracks[last]->name;
      report(stage_share + (1.0 - stage_share - names_share) * 0.95 * f / std::max(1.0, sum_s), current,
             std::to_string(ended) + " of " + std::to_string(n) + (n == 1 ? " track" : " tracks") + " done");
    };
    std::vector<PoolJob> jobs;
    for (const InventoryTrack* t : plan.tracks) {
      PoolJob job;
      job.memory = t->builder == "fm1env" ? kTokyoJobBytes : kTrackJobBytes;
      job.seconds = double(TrackSeconds(t->key));
      job.run = [&, bargs = build_args(*t), tenv = WithReads(env, layout_, stage, t->key)](
                    const std::function<void(const std::string&)>& line) { return RunPython(bargs, tenv, stage, line); };
      jobs.push_back(std::move(job));
    }
    show();
    RunPool(
        jobs, *overlap.budget, int(n), &cancel_,
        [&](size_t i, const PoolResult& r) {
          const InventoryTrack& t = *plan.tracks[i];
          log << "== " << t.key << "\n";
          for (const std::string& l : r.lines) {
            ConvertProgress cp;
            if (ParseProgressLine(l, cp)) continue;  // Tokyo's progress lines: the bar, not the log
            log << l << "\n";
            tail.push_back(l);
            if (tail.size() > 40) tail.erase(tail.begin());
          }
          if (!r.ran) return;  // stopped before it started
          if (r.code == 2 && t.builder == "fm1env") {
            ok = false, why = "stopped";
            fs::remove_all(out / t.key, ec);
            return;
          }
          if (r.code != 0 && std::any_of(r.lines.begin(), r.lines.end(), [](const std::string& l) {
                return RanOutOfMemory(l);
              })) {
            memory_names.push_back(t.name);
          }
          if (overlap.prepared) overlap.prepared->Wait();
          install_track(t, r.code);
          if (r.code == 0) log << "setup: " << t.key << " built in " << int(r.seconds) << " s\n";
        },
        [&](size_t i, const PoolResult&) {
          {
            std::lock_guard<std::mutex> lock(fm);
            frac[i] = 1.0;
          }
          ++ended;
          show();
        },
        [&](size_t i, const std::string& l) {
          ConvertProgress cp;
          if (ParseProgressLine(l, cp) && cp.step == "track" && cp.total) {
            {
              std::lock_guard<std::mutex> lock(fm);
              frac[i] = std::min(0.99, double(cp.done) / double(cp.total));
            }
            show();
          }
        });
    if (cancel_) ok = false, why = "stopped";
    log << "setup: " << n << " tracks built side by side in " << int(since(t_builds)) << " s\n";
  }
  double done_s = stage_s;
  for (size_t i = 0; ok && !overlap.budget && i < plan.tracks.size(); ++i) {
    const InventoryTrack& t = *plan.tracks[i];
    if (cancel_) {
      ok = false, why = "stopped";
      break;
    }
    const std::string phase = "track " + std::to_string(i + 1) + " of " + std::to_string(plan.tracks.size());
    report(done_s / total_s, "Building " + t.name, phase);
    log << "== " << t.key << "\n";
    const bool fm1 = t.builder == "fm1env";
    const std::vector<std::string> bargs = build_args(t);
    std::function<void(const std::string&)> build_line = on_line(0.0, 0.0);
    if (fm1) {
      build_line = [&](const std::string& l) {
        ConvertProgress cp;
        if (!ParseProgressLine(l, cp)) {
          log << l << "\n";
          tail.push_back(l);
          if (tail.size() > 40) tail.erase(tail.begin());
        } else if (cp.step == "track") {
          report((done_s + 0.95 * double(TrackSeconds(t.key)) * (cp.total ? double(cp.done) / double(cp.total) : 0.0)) / total_s,
                 "Building " + t.name, phase);
        }
      };
    }
    rc = RunPython(bargs, WithReads(env, layout_, stage, t.key), stage, build_line);
    if (rc == 2 && fm1) {
      ok = false, why = "stopped";
      fs::remove_all(out / t.key, ec);
      break;
    }
    if (rc == 0) report((done_s + 0.9 * double(TrackSeconds(t.key))) / total_s, "Installing " + t.name, phase);
    install_track(t, rc);
    done_s += double(TrackSeconds(t.key));
  }
  if (!overlap.budget) log << "setup: the tracks built in " << int(since(t_builds)) << " s\n";
  // Beside the cars' step: the names and the staging's removal wait for it to end.
  if (overlap.cars_done) {
    report(1.0 - names_share, "Ported tracks: adding their names", "waiting for the cars");
    overlap.cars_done->Wait();
  }
  // 3. The shared strings pack: the installed tracks' names (and the ported cars', from the names cache).
  bool names_failed = false;
  if (installed > 0) {
    report(1.0 - names_share, "Ported tracks: adding their names", "names");
    rc = RunPython({py, scripts + "/hzbatch.py", "strings", "--if-changed", "--cars-from-cache", "--out",
                    PathToUtf8(stage / "out"), "--fm4-store", DisplayPath(ContentStore(layout_) / "00000002"),
                    "--names-cache", PathToUtf8(layout_.paths.user / kNamesCache), "--install",
                    PathToUtf8(PacksFolder(layout_))},
                   env, stage, on_line(0.0, 0.0));
    names_failed = rc != 0;
  }
  report(1.0, "Ported tracks: done", "done");
  const bool out_of_memory = std::any_of(tail.begin(), tail.end(), [](const std::string& l) {
    return RanOutOfMemory(l);
  });
  if (ok && failed > 0) {
    // the tracks that didn't build, named; those that ran out of memory said apart (one at a time, the log's tail
    // tells it), then the rest by what stopped them: an FM4 file the build read, or FM4ever
    if (memory_names.empty() && out_of_memory) memory_names = failed_names;
    FailedByCause by_cause;
    for (size_t i = 0; i < failed_names.size(); ++i) {
      if (std::find(memory_names.begin(), memory_names.end(), failed_names[i]) != memory_names.end()) continue;
      by_cause.Add(failed_names[i], fm4_faults.Of({failed_keys[i]}));
    }
    if (!memory_names.empty()) {
      why = "Your PC ran out of memory building " + NameList(memory_names) + ". Close other programs and install again.";
    }
    const std::string others = installed ? " The other tracks are installed." : "";
    if (by_cause.empty()) {
      why += others;
    } else {
      NoteRestore(by_cause.files.Rows(), "the tracks");
      why += (why.empty() ? "" : " ") + by_cause.Text(plan.tracks.size(), "track", "tracks", "built", others);
    }
  }
  log << "setup: the tracks' step took " << int(since(t_start)) << " s\n";
  watching = false;
  watcher.join();
  log.close();
  unlink_game();
  fs::remove_all(stage, ec);
  *built = installed;
  if (cancel_ && why == "stopped") {
    *error = "";
    return true;  // stopped by the tracks finished before it are installed
  }
  if (ok && failed == 0 && names_failed) {
    why = "The ported tracks are installed, but their names weren't added to the game's lists. Install again to "
          "try once more; if it happens again, it's a fault in FM4ever.";
  }
  if (!why.empty()) {
    *error = why;
    for (const std::string& l : tail) *details += l + "\n";
    *details += fm4_faults.Details();
    *details += "(the whole log: " + PathToUtf8(log_path) + "; " + kSetupVersionLine + ")";
    return false;
  }
  return true;
}

// hzbatch.py's "career-left-out" line: a package whose cars aren't among the career races' opponents, its
// database unusable (any step that updates them, on that step's thread). Said once the install is over.
void SetupApp::NoteCareerLine(const ConvertProgress& p) {
  if (p.step != "career-left-out" || p.what.empty()) return;
  SDL_Log("career opponents: package %s left out: %s", p.what.c_str(), p.status.c_str());
  std::lock_guard<std::mutex> lock(mu_);
  career_left_out_.insert(p.what);
}

// FM4 files to put back, and what to install after that ("the cars"): one sentence at the end of the install's
// message (ModalInstallDone), whichever steps found them.
void SetupApp::NoteRestore(const std::vector<const InventorySource*>& rows, const std::string& after) {
  if (rows.empty()) return;
  std::lock_guard<std::mutex> lock(mu_);
  restore_rows_.insert(rows.begin(), rows.end());
  if (!after.empty()) restore_after_.insert(after);
}

// ---------------------------------------------------------------------------------- dialog texts

void SetupApp::ModalReadOnly(const std::string& why, const fs::path& packs_folder) {
  modal_ = {};
  modal_.kind = Modal::Kind::kError;
  modal_.title = "Can't write to this folder";
  if (!packs_folder.empty()) {
    // The packs folder picked in Setup.
    modal_.text = "Setup can't write to the optional content folder. Check that the drive isn't read-only, or choose "
                  "another place for it on Install type.";
    modal_.details = {{"Folder", PathToUtf8(packs_folder)}};
    modal_.tech = why;
    return;
  }
  modal_.text = layout_.paths.portable
                    ? "A portable install keeps your saves in its own folder, and Windows doesn't let FM4ever "
                      "write there. Move the FM4ever folder somewhere you own (a games folder on another drive, "
                      "or a USB drive), or choose a normal install."
                    : "Windows doesn't let FM4ever write to the folder for your saves and optional content.";
  modal_.details = {{"Folder", PathToUtf8(layout_.paths.user)}};
  modal_.tech = why;
}

// The packs folder's drive isn't connected: said before an install, which would otherwise put the packs
// nowhere (or onto another drive under the same letter).
void SetupApp::ModalPacksMissing() {
  modal_ = {};
  modal_.kind = Modal::Kind::kError;
  modal_.title = "Optional content folder not found";
  modal_.text = "Setup can't find your optional content folder. Connect the drive it is on and try again, or go to "
                "Install type and choose to keep the optional content with your saves.";
  modal_.details = {{"Folder", PathToUtf8(PacksFolder(layout_))}};
}

void SetupApp::ModalSpace(const SpaceCheck& space, uint64_t need) {
  modal_ = {};
  modal_.kind = Modal::Kind::kError;
  modal_.title = "Not enough disk space";
  modal_.text = "Nothing was installed. Free up space on that drive, or untick some packs.";
  modal_.details = {{"Drive", PathToUtf8(space.probe.root_path())},
                    {"Needed", SizeText(need) + " + 1 GB kept free"},
                    {"Free", SizeText(space.free) + " (" + SizeText(space.needed + kSpaceReserve - std::min(space.free, space.needed + kSpaceReserve)) + " short)"}};
}

// After an install (under mu_): what went in, or what stopped it.
void SetupApp::ModalInstallDone() {
  modal_ = {};
  modal_.kind = Modal::Kind::kInstallDone;
  const size_t n = install_outcome_.installed;
  // What went in: packages and converted cars.
  std::string what;
  if (n) what = Plural(int(n), "item", "items");
  if (code_built_) what += (what.empty() ? "" : " and ") + std::string("the game code for this PC");
  if (converted_) what += (what.empty() ? "" : " and ") + Plural(converted_, "ported car", "ported cars");
  if (built_tracks_) what += (what.empty() ? "" : " and ") + Plural(built_tracks_, "ported track", "ported tracks");
  if (!homespaces_in_.empty()) what += (what.empty() ? "" : " and ") + NameList(homespaces_in_);
  if (what.empty()) what = "nothing";
  const std::string removed = homespaces_out_.empty() ? std::string() : "Removed " + NameList(homespaces_out_) + ".";
  // The steps run side by side, so more than one can fail: every failure is said, the first one's title.
  auto joined = [](std::initializer_list<const std::string*> parts) {
    std::string s;
    for (const std::string* p : parts) {
      if (!p->empty()) s += (s.empty() ? "" : " ") + *p;
    }
    return s;
  };
  auto joined_tech = [](std::initializer_list<const std::string*> parts) {
    std::string s;
    for (const std::string* p : parts) {
      if (!p->empty()) s += (s.empty() ? "" : "\n\n") + *p;
    }
    return s;
  };
  if (install_outcome_.status == InstallStatus::kDone && !code_error_.empty()) {
    modal_.title = "The game code wasn't recompiled";
    modal_.text = joined({&code_error_, &convert_error_, &track_error_, &homespace_error_}) + " Installed: " + what +
                  ". Install again to try once more.";
    modal_.tech = joined_tech({&code_details_, &convert_details_, &track_details_, &homespace_details_});
  } else if (install_outcome_.status == InstallStatus::kDone && !homespace_error_.empty()) {
    // FM4ever's own homespaces, with anything else that failed beside them
    modal_.title = homespaces_in_.empty() && homespaces_out_.empty() ? "Not installed" : "Not everything was installed";
    modal_.text = joined({&homespace_error_, &convert_error_, &track_error_}) +
                  (what == "nothing" ? std::string() : " Installed: " + what + ".") + (removed.empty() ? "" : " " + removed);
    modal_.tech = joined_tech({&homespace_details_, &convert_details_, &track_details_});
  } else if (install_outcome_.status == InstallStatus::kDone && !convert_error_.empty() && !track_error_.empty() &&
             convert_cars_ > 0) {
    modal_.title = "Some ported cars and tracks weren't converted";
    modal_.text = joined({&convert_error_, &track_error_}) + (what == "nothing" ? std::string() : " Installed: " + what + ".");
    modal_.tech = joined_tech({&convert_details_, &track_details_});
  } else if (install_outcome_.status == InstallStatus::kDone && code_building_ && !code_built_ && cancel_) {
    modal_.title = "Stopped";
    modal_.text = "Stopped. Installed: " + what + "; the game code for this PC still needs recompiling.";
  } else if (install_outcome_.status == InstallStatus::kDone && !convert_error_.empty()) {
    modal_.title = convert_cars_ == 0      ? "Names not updated"
                   : converted_ == 0       ? "The ported cars weren't converted"
                                           : "Some ported cars weren't converted";
    // what to do (or that it's FM4ever's), then what did go in; the log lines stay behind Details
    modal_.text = convert_error_ + (what == "nothing" ? std::string() : " Installed: " + what + ".");
    modal_.tech = convert_details_;
  } else if (install_outcome_.status == InstallStatus::kDone && !track_error_.empty()) {
    modal_.title = built_tracks_ == 0 ? "The ported tracks weren't built" : "Some ported tracks weren't built";
    modal_.text = track_error_ + (what == "nothing" ? std::string() : " Installed: " + what + ".");
    modal_.tech = track_details_;
  } else if (install_outcome_.status == InstallStatus::kDone &&
             ((convert_cars_ && size_t(converted_) < convert_cars_) ||
              (convert_tracks_ && size_t(built_tracks_) < convert_tracks_)) &&
             cancel_) {
    modal_.title = "Stopped";
    const bool cars_left = convert_cars_ && size_t(converted_) < convert_cars_;
    const bool tracks_left = convert_tracks_ && size_t(built_tracks_) < convert_tracks_;
    modal_.text = "Stopped. Installed: " + what + "; the other " +
                  (cars_left && tracks_left ? "cars and tracks are" : cars_left ? "cars are" : "tracks are") +
                  " still waiting.";
  } else if (install_outcome_.status == InstallStatus::kDone && what == "nothing" && !removed.empty()) {
    modal_.title = "Removed";  // an installed homespace unticked, nothing else to do
    modal_.text = removed;
  } else if (install_outcome_.status == InstallStatus::kDone) {
    modal_.title = "Installed";
    modal_.text = "Installed " + what + ". " + (removed.empty() ? "" : removed + " ") +
                  "The game picks them up the next time it starts.";
  } else if (install_outcome_.status == InstallStatus::kCancelled) {
    modal_.title = "Stopped";
    modal_.text = "Stopped after " + Plural(int(n), "item", "items") +
                  ". What finished stays installed; the rest is still waiting.";
  } else {
    const bool wrong = install_outcome_.error.find("isn't the") != std::string::npos;
    // an optional pack (a download the player may leave out): it can be unticked (GitHub issue 1)
    const InventorySource* failed_src =
        install_outcome_.failed_source_id.empty() ? nullptr : inv_.Find(install_outcome_.failed_source_id);
    const bool optional_pack = failed_src && failed_src->kind == "dlc" && !failed_src->required;
    modal_.title = wrong ? (install_outcome_.failed.find("Disc 1") != std::string::npos ? "This isn't the right Disc 1"
                            : optional_pack                                            ? "Can't verify this copy"
                                                                                       : "This isn't the right file")
                         : "Install stopped";
    // the file it checked, by its full path:
    // the player may have more than one copy
    const std::string checked = install_outcome_.failed_path.empty()
                                    ? install_outcome_.failed
                                    : FoundText(install_outcome_.failed_path, install_outcome_.failed_member);
    modal_.text = !install_outcome_.reason.empty()
                      ? install_outcome_.failed + " " + install_outcome_.reason
                  : wrong && optional_pack
                      ? "Setup can't verify this copy of the " + install_outcome_.failed + " (" + checked +
                            "): it may be another version or a damaged copy. Untick it to install the rest, or use "
                            "another copy."
                  : wrong ? checked + " isn't the " + install_outcome_.failed +
                                " FM4ever is made for: another edition or dump, or a damaged copy. Pick another file."
                          : install_outcome_.failed + " could not be installed.";
    modal_.text += " Items before it were installed; the rest weren't.";
    modal_.tech = install_outcome_.failed + ": " + install_outcome_.error;
  }
  // an FM4 pack whose cars were left out of the career races, and how to put FM4's own files back
  if (install_outcome_.status == InstallStatus::kDone) {
    if (!career_notice_.empty()) modal_.text += " " + career_notice_;
    if (!career_details_.empty()) modal_.tech += (modal_.tech.empty() ? "" : "\n\n") + career_details_;
    if (!restore_rows_.empty()) {
      modal_.text += " " + RestoreFm4Text({restore_rows_.begin(), restore_rows_.end()}, layout_, ListText({restore_after_.begin(), restore_after_.end()}));
    }
  }
  // a third-party pack that hides FM4ever's names or cameras in the game, with the folder it is in
  if (!foreign_notice_.empty() && install_outcome_.status == InstallStatus::kDone) {
    modal_.text += " " + foreign_notice_;
    modal_.details.push_back({"Folder", PathToUtf8(ContentStore(layout_) / "00000002")});
  }
}

// The uninstaller's second confirmation before the saves go.
void SetupApp::ModalDeleteSaves() {
  modal_ = {};
  modal_.kind = Modal::Kind::kDeleteSaves;
  modal_.title = "Delete your saves too?";
  modal_.text = "These are deleted for good, along with FM4ever. Nothing else keeps a copy.";
  for (const UninstallPart& s : uninstall_plan_.saves) modal_.details.push_back({s.what, SizeText(s.bytes)});
}

void SetupApp::ModalImported(const SaveInfo& s, bool play) {
  modal_.title = "Imported";
  modal_.text = "The career of " + s.gamertag + " is in. " +
                (play ? std::string("The game plays as ") + s.gamertag + " from its next start."
                      : std::string("The current profile still plays."));
}

// --shots: one screen, set up without clicking (and without writing anything).
void SetupApp::ShotSetup(const ShotSpec& shot, bool large_text, float scale) {
  if (large_text != large_text_ || scale != scale_) {
    large_text_ = large_text;
    scale_ = scale;
    ApplyStyle();
  }
  start_page_chosen_ = true;
  shots_ = true;
  shot_code_needed_ = shot.code_needed;
  if (!Idle()) return;  // the scan first
  switch (shot.page) {
    case ShotSpec::Page::kInstall: page_ = Page::kInstall; break;
    case ShotSpec::Page::kGame: page_ = Page::kGame; break;
    case ShotSpec::Page::kProfile: page_ = Page::kProfile; break;
    case ShotSpec::Page::kContent: page_ = Page::kContent; break;
    case ShotSpec::Page::kSave: page_ = Page::kSave; break;
    case ShotSpec::Page::kDlss: page_ = Page::kDlss; break;
    case ShotSpec::Page::kMusic: page_ = Page::kMusic; break;
    case ShotSpec::Page::kOptions: page_ = Page::kOptions; break;
    case ShotSpec::Page::kProgress: page_ = Page::kContent; break;
    case ShotSpec::Page::kUninstall:
    case ShotSpec::Page::kUninstalling:
    case ShotSpec::Page::kUninstalled: page_ = Page::kUninstall; break;
  }
  const bool uninstall_shot = shot.page == ShotSpec::Page::kUninstall || shot.page == ShotSpec::Page::kUninstalling ||
                              shot.page == ShotSpec::Page::kUninstalled;
  uninstalled_ = shot.page == ShotSpec::Page::kUninstalled;
  shot_running_ = false;
  convert_cars_ = 0;
  convert_tracks_ = 0;
  shot_tech_ = show_tech_ = shot.variant == 4;  // a dialog with its Details open
  delete_saves_ = shot.dialog == ShotSpec::Dialog::kDeleteSaves;
  if (uninstall_shot) {
    ShotUninstallPlan(shot.variant == 1);
    if (shot.variant == 2 && shot.page == ShotSpec::Page::kUninstall) shot_running_ = true;
    if (shot.variant == 3) uninstall_plan_ = PlanUninstall(layout_);  // a development setup: refused
  }
  shot_dlss_ = shot.dlss;
  shot_arcade_ = shot.arcade;
  shot_updating_ = shot.updating;
  update_screen_ = UpdateScreen::kNone;
  // The update checker: a made-up check's result, a version above this one (the last number
  // + 1); no request.
  update_pref_ = shot.update == 0 ? UpdatePref::kOff : shot.update == 1 ? UpdatePref::kUnasked : UpdatePref::kOn;
  update_dismissed_.clear();
  update_.reset();
  if (shot.update >= 2) {
    auto s = std::make_shared<UpdateShared>();
    s->done = true;
    std::vector<uint32_t> v;
    std::string next = "0.4.11";
    if (ParseVersion(FM4EVER_VERSION_STRING, &v) && !v.empty()) {
      ++v.back();
      next.clear();
      for (size_t i = 0; i < v.size(); ++i) next += (i ? "." : "") + std::to_string(v[i]);
    }
    s->result.kind = shot.update == 4 ? UpdateCheckResult::Kind::kUpToDate : UpdateCheckResult::Kind::kNewer;
    s->result.latest = shot.update == 4 ? std::string(FM4EVER_VERSION_STRING) : next;
    s->result.page = FM4EVER_RELEASES_PAGE;
    if (shot.update == 3) update_dismissed_ = next;
    if (shot.updating != ShotSpec::kUNone && shot.updating != ShotSpec::kUDevCopy && shot.update != 4) {
      s->result.can_update = true;
      s->result.assets.version = next;
      s->result.assets.zip.size = 215000000;
    }
    update_ = std::move(s);
  }
  profile_mode_ =shot.profile_mode == 1 ? ProfileMode::k360 : shot.profile_mode == 2 ? ProfileMode::kLater : ProfileMode::kNew;
  profile_later_ = shot.profile_mode == 2;
  // The language: 5 Japanese picked while the game runs, 6 the list open; else what the files say.
  shot_language_ = shot.page == ShotSpec::Page::kProfile ? shot.variant : 0;
  shot_music_ = shot.page == ShotSpec::Page::kMusic ? shot.variant : -1;
  LoadProfile();
  ShotBackups();  // SAVE BACKUPS: a made-up list
  if (shot.page == ShotSpec::Page::kSave && shot.variant == 5) shot_running_ = true;
  if (shot_music_ > 0) {  // a chosen folder (made up; nothing is read)
    music_folder_ = shot_music_ == 3 ? "E:\\Old drive\\Music" : "D:\\Music\\Racing";
    StartMusicCount();
  }
  if (shot_music_ == 4) shot_running_ = true;
  music_error_.clear();
  if (shot_language_ == 5) {
    game_language_ = 9;
    shot_running_ = true;
  }
  language_error_.clear();
  shot_end_ = shot.end;
  ShotPacks(shot.packs);  // the packs folder's card
  shot_fm3_ = shot.page == ShotSpec::Page::kContent && shot.variant == 7;
  // FM4ever's own homespaces as on a new install, not installed yet
  shot_homespace_new_ = shot.page == ShotSpec::Page::kContent && shot.variant == 10;
  shot_fm1_ = shot.page == ShotSpec::Page::kContent && (shot.variant == 8 || shot.ports == 2);
  if (shot.ports == 1) {
    shot_fm3_ = !shot.end;      // the player's 05A: at FM3's group
    open_["g.fh2ff"] = true;    // its grey row (Update waiting) in view at the list's end
  }
  // Forza Motorsport (2023)'s group (its car packs): the list scrolled to it, the group open
  shot_fm2023_ = shot.page == ShotSpec::Page::kContent && (shot.variant == 9 || (shot.ports >= 3 && shot.ports <= 5));
  if (shot_fm2023_) open_["g.fm2023"] = true;
  std::lock_guard<std::mutex> lock(mu_);
  job_ = Job::kNone;
  arcade_behind_ = 0;
  arcade_update_requested_ = false;
  if (shot.ports) ShotPorts(shot.ports);
  if (shot.page == ShotSpec::Page::kProgress) {
    // An install part-way: the planned items, the third one copying.
    install_items_.clear();
    for (InstallItem& it : PlanInstall(state_)) {
      if (const InventorySource* s = inv_.Find(it.source_id)) it.bytes = s->size;
      install_items_.push_back(std::move(it));
    }
    install_progress_ = {};
    install_progress_.count = install_items_.size();
    install_progress_.index = std::min<size_t>(2, install_items_.size() ? install_items_.size() - 1 : 0);
    for (size_t k = 0; k < install_items_.size(); ++k) {
      install_progress_.overall_total += install_items_[k].bytes;
      if (k < install_progress_.index) install_progress_.overall_done += install_items_[k].bytes;
    }
    if (!install_items_.empty()) {
      const InstallItem& cur = install_items_[install_progress_.index];
      install_progress_.current = cur.display_name;
      install_progress_.current_total = cur.bytes;
      install_progress_.current_done = cur.bytes / 3;
      install_progress_.overall_done += cur.bytes / 3;
      install_progress_.phase = "copying and checking";
    }
    if (shot.variant == 1) {
      // The ported cars after the packs: the 12th of 163 converting.
      InstallItem cars;
      cars.display_name = "Ported cars: 163 cars";
      cars.bytes = CarsWeight(163);
      install_items_.push_back(cars);
      install_progress_.count = install_items_.size();
      install_progress_.index = install_items_.size() - 1;
      install_progress_.overall_total = 0;
      for (const InstallItem& it : install_items_) install_progress_.overall_total += it.bytes;
      install_progress_.overall_done = install_progress_.overall_total - cars.bytes + cars.bytes * 2 / 5;
      convert_cars_ = 163;
      install_progress_.current = "Converting 2012 Ferrari 458 Spider";
      install_progress_.phase = "car 12 of 163";
      install_progress_.current_total = cars.bytes;
      install_progress_.current_done = cars.bytes * 2 / 5;
    }
    if (shot.variant == 3 || shot.variant == 8) {
      // The ported tracks after the packs: the third of the four building; or (8) the last, Tokyo Circuit.
      std::vector<const InventoryTrack*> all;
      for (const InventoryTrack& t : inv_.tracks) all.push_back(&t);
      InstallItem tracks;
      tracks.display_name = "Ported tracks: " + Plural(int(all.size()), "track", "tracks");
      tracks.bytes = TracksWeight(all, false);
      install_items_.push_back(tracks);
      install_progress_.count = install_items_.size();
      install_progress_.index = install_items_.size() - 1;
      install_progress_.overall_total = 0;
      for (const InstallItem& it : install_items_) install_progress_.overall_total += it.bytes;
      install_progress_.overall_done = install_progress_.overall_total - tracks.bytes + tracks.bytes * 3 / 5;
      convert_tracks_ = all.size();
      const size_t building = shot.variant == 8 ? all.size() - 1 : 2;
      install_progress_.current = all.size() > building ? "Building " + all[building]->name : std::string("Ported tracks");
      install_progress_.phase = "track " + std::to_string(building + 1) + " of " + std::to_string(all.size());
      install_progress_.current_total = tracks.bytes;
      install_progress_.current_done = tracks.bytes * 3 / 5;
    }
    if (shot.variant == 2) {
      // The game code after Disc 1, Disc 2 and the update: compiling, two thirds through.
      install_items_.resize(std::min<size_t>(install_items_.size(), 3));
      InstallItem code;
      code.display_name = kGameCodeLine;
      code.bytes = GameCodeWeight();
      install_items_.push_back(code);
      install_progress_.count = install_items_.size();
      install_progress_.index = install_items_.size() - 1;
      install_progress_.overall_total = 0;
      for (const InstallItem& it : install_items_) install_progress_.overall_total += it.bytes;
      install_progress_.current = kGameCodeLine;
      install_progress_.phase = "compiling \xC2\xB7 64 %";
      install_progress_.current_total = code.bytes;
      install_progress_.current_done = code.bytes * 64 / 100;
      install_progress_.overall_done = install_progress_.overall_total - code.bytes + install_progress_.current_done;
      code_building_ = true;
    }
    line_state_.assign(install_items_.size(), LineState{});
    if (shot.variant == 10) {
      // Side by side: the packs in, the game code compiling while the cars convert and Tokyo Circuit builds.
      std::vector<const InventoryTrack*> all;
      for (const InventoryTrack& t : inv_.tracks) all.push_back(&t);
      install_items_.resize(std::min<size_t>(install_items_.size(), 3));
      InstallItem code, cars, tracks;
      code.display_name = kGameCodeLine;
      code.bytes = GameCodeWeight();
      cars.display_name = "Ported cars: 163 cars";
      cars.bytes = CarsWeight(163, 0, 16);
      tracks.display_name = "Ported tracks: " + Plural(int(all.size()), "track", "tracks");
      tracks.bytes = TracksWeight(all, true, 16);
      for (const InstallItem* it : {&code, &cars, &tracks}) install_items_.push_back(*it);
      line_state_.assign(install_items_.size(), LineState{});
      const size_t k = install_items_.size() - 3;
      ReportLineLocked(k, 0.4, kGameCodeLine, "compiling \xC2\xB7 40 % \xC2\xB7 1:52");
      ReportLineLocked(k + 1, 0.5, "Converting ported cars", "61 of 163 cars done");
      ReportLineLocked(k + 2, 0.6, all.empty() ? std::string("Building ported tracks") : "Building " + all.back()->name,
                       std::to_string(all.empty() ? 0 : all.size() - 1) + " of " + std::to_string(all.size()) +
                           " tracks done");
      code_building_ = true;
      convert_cars_ = 163;
      convert_tracks_ = all.size();
    }
    job_ = Job::kInstall;
  }
  if (shot.page == ShotSpec::Page::kUninstalling) {
    // Part-way through removing.
    uninstall_progress_ = {};
    uninstall_progress_.phase = "removing";
    uninstall_progress_.total = uninstall_plan_.remove_bytes;
    uninstall_progress_.done = uninstall_plan_.remove_bytes * 2 / 5;
    uninstall_progress_.current = uninstall_plan_.exe_dir / "game" / "media" / "tracks" / "nurburgring" / "ribbon_00.zip";
    job_ = Job::kUninstall;
  }
  if (shot.page == ShotSpec::Page::kUninstalled) {
    uninstall_result_ = {};
    uninstall_result_.ok = true;
    uninstall_result_.freed = uninstall_plan_.remove_bytes;
    if (shot.variant == 1) uninstall_result_.saves_copied_to = saves_copy_to_;
    if (shot.variant == 2) {
      // Files another program had open.
      const fs::path g = uninstall_plan_.exe_dir / "game" / "media";
      uninstall_result_.left = {{g / "cars" / "AUD_R8_08" / "AUD_R8_08.zip", "in use by another program"},
                                {g / "audio" / "music.xwb", "in use by another program"}};
      uninstall_result_.freed -= 412000000ull;
    }
  }
  modal_ = {};
  switch (shot.dialog) {
    case ShotSpec::Dialog::kNone: break;
    case ShotSpec::Dialog::kFound:
      modal_.kind = Modal::Kind::kFound;
      modal_.found = scan_;
      break;
    case ShotSpec::Dialog::kSpace: {
      SpaceCheck sp;
      sp.probe = layout_.paths.user;
      sp.needed = 5260000000ull;
      sp.free = 2400000000ull;
      sp.ok = false;
      ModalSpace(sp, sp.needed);
      break;
    }
    case ShotSpec::Dialog::kReadOnly: ModalReadOnly("creating a file there: access denied"); break;
    case ShotSpec::Dialog::kUpdateHelp: ShowUpdateHelp(); break;  // the Title Update's Where is it?
    case ShotSpec::Dialog::kWrongDisc:
      install_outcome_ = {};
      install_outcome_.status = InstallStatus::kFailed;
      install_outcome_.failed = "Forza Motorsport 4, Disc 1 (NTSC-U)";
      install_outcome_.failed_path = fs::path("D:\\Games\\Forza Motorsport 4 (Disc 1) (Play Disc).iso");
      install_outcome_.error =
          "this isn't the Disc 1 FM4ever is made for: its SHA-1 doesn't match the NTSC-U disc (another edition, "
          "or a damaged copy). SHA-1 expected 83713898a99b2b164d5aa8618fa9f05af93b7882, this file "
          "44a78c646db12221e35c6338c85e05c5310fe6d8";
      if (shot.variant == 5) {
        // an extracted Disc 1 with changed files, refused while it is copied
        install_outcome_.reason =
            "can't be installed from this folder: 4 files differ from the original disc, e.g. "
            "Media\\RenderScenarios\\12-Car_321_and_PostRace.xml. Use the disc image, or an unchanged copy of the disc.";
        install_outcome_.error =
            "different: Media\\RenderScenarios\\12-Car_321_and_PostRace.xml\ndifferent: "
            "Media\\RenderScenarios\\12-Car_PreRace.xml\ndifferent: Media\\RenderScenarios\\12-Car_Race.xml\n"
            "different: Media\\RenderScenarios\\12-Car_Replay.xml\n";
      }
      ModalInstallDone();
      if (shot.variant == 5) show_tech_ = true;
      break;
    case ShotSpec::Dialog::kInstalled:
      install_outcome_ = {};
      install_outcome_.installed = 20;
      ModalInstallDone();
      break;
    case ShotSpec::Dialog::kImported: {
      SaveInfo s;
      s.xuid = 0xE00000685AED4C1Aull;
      s.gamertag = "Union 360";
      s.name = "ForzaProfile";
      modal_.kind = Modal::Kind::kError;
      ModalImported(s, true);
      break;
    }
    case ShotSpec::Dialog::kDeleteSaves:
      ModalDeleteSaves();
      break;
    case ShotSpec::Dialog::kRestoreSave:
      if (backups_.size() > 2) ModalRestoreSave();  // ShotBackups picked the third
      break;
    case ShotSpec::Dialog::kRestored: {
      if (backups_.size() <= 2) break;
      RestoreOutcome r;
      r.ok = true;
      r.undo = backups_[1].folder;
      modal_ = {};
      modal_.kind = Modal::Kind::kError;
      ModalRestored(backups_[2], r);
      break;
    }
  }
  ShotUpdate(shot.updating);
}

// ---------------------------------------------------------------------------------- drawing helpers

// Text that is too wide loses its middle ("C:\Users\...\FM4ever\user"), so both ends of a path stay
// readable; the caller shows the whole text in a tooltip.
std::string SetupApp::Elide(ImFont* font, float size, const std::string& text, float max_w) const {
  if (max_w <= 0) return {};
  if (font->CalcTextSizeA(size, FLT_MAX, 0, text.c_str()).x <= max_w) return text;
  const std::string dots = "\xE2\x80\xA6";
  const float dots_w = font->CalcTextSizeA(size, FLT_MAX, 0, dots.c_str()).x;
  size_t keep_head = 0, keep_tail = 0;
  // Grow both ends in turn while they fit (UTF-8: whole characters only).
  auto next = [&](size_t i) {
    do ++i;
    while (i < text.size() && (static_cast<unsigned char>(text[i]) & 0xC0) == 0x80);
    return i;
  };
  auto prev = [&](size_t n) {  // tail length n -> n + one character
    size_t i = text.size() - n;
    do --i;
    while (i > 0 && (static_cast<unsigned char>(text[i]) & 0xC0) == 0x80);
    return text.size() - i;
  };
  for (bool head = true;; head = !head) {
    const size_t h = head ? next(keep_head) : keep_head;
    const size_t tl = head ? keep_tail : prev(keep_tail);
    if (h + tl >= text.size()) break;
    const std::string s = text.substr(0, h) + dots + text.substr(text.size() - tl);
    if (font->CalcTextSizeA(size, FLT_MAX, 0, s.c_str()).x > max_w) {
      if (!head) break;
      continue;
    }
    keep_head = h;
    keep_tail = tl;
  }
  (void)dots_w;
  return text.substr(0, keep_head) + dots + text.substr(text.size() - keep_tail);
}

float SetupApp::WrappedHeight(ImFont* font, float size, const std::string& text, float wrap_w) const {
  return font->CalcTextSizeA(size, FLT_MAX, std::max(wrap_w, 1.0f), text.c_str()).y;
}

// A path in the current font, elided in the middle to max_w, the whole path in a tooltip.
void SetupApp::PathText(const fs::path& path, float max_w, ImU32 color) {
  const std::string full = PathToUtf8(path);
  const std::string shown = Elide(ImGui::GetFont(), ImGui::GetFontSize(), full, max_w);
  ImGui::PushStyleColor(ImGuiCol_Text, color);
  ImGui::TextUnformatted(shown.c_str());
  ImGui::PopStyleColor();
  if (shown != full && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", full.c_str());
}

void SetupApp::Heading(const char* text) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  ImGui::PushFont(head_, 30.0f);
  const float h = ImGui::GetFontSize();
  dl->AddRectFilled(p, ImVec2(p.x + S(5), p.y + h), kAccent);
  ImGui::SetCursorScreenPos(ImVec2(p.x + S(17), p.y));
  ImGui::TextUnformatted(text);
  ImGui::PopFont();
}

void SetupApp::Paragraph(const std::string& text, ImU32 color) {
  ImGui::PushFont(body_, 15.0f);
  ImGui::PushStyleColor(ImGuiCol_Text, color);
  ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + std::min(ImGui::GetContentRegionAvail().x, S(900)));
  ImGui::TextUnformatted(text.c_str());
  ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
  ImGui::PopFont();
}

bool SetupApp::Button(const char* label, bool primary, bool enabled, float width) {
  ImGui::PushFont(bold_, 15.0f);
  // A disabled button is grey whatever its kind: a dimmed
  // red still looked clickable (PLAY with no profile).
  if (primary && enabled) {
    ImGui::PushStyleColor(ImGuiCol_Button, kAccent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Rgb(0xFF3A2E));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, kDeepRed);
    ImGui::PushStyleColor(ImGuiCol_Border, kAccent);
  } else {
    ImGui::PushStyleColor(ImGuiCol_Button, kButton);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Rgb(0x2E2E33));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, Rgb(0x38383E));
    ImGui::PushStyleColor(ImGuiCol_Border, kLine2);
  }
  if (!enabled) ImGui::BeginDisabled();
  const bool pressed = ImGui::Button(label, ImVec2(width, 0));
  if (!enabled) ImGui::EndDisabled();
  ImGui::PopStyleColor(4);
  ImGui::PopFont();
  return pressed && enabled;
}

ImVec2 SetupApp::LightSize(Light light, const char* word) {
  const char* w = word ? word : kLightWords[int(light)];
  const ImVec2 t = bold_->CalcTextSizeA(S(14), FLT_MAX, 0, w);
  return ImVec2(S(20) + S(8) + t.x, std::max(S(20), t.y));
}

void SetupApp::DrawLight(ImDrawList* dl, ImVec2 pos, Light light, bool with_word, const char* word) {
  const float r = S(10);
  const ImU32 col = LightColor(light);
  DrawGlyphCircle(dl, ImVec2(pos.x + r, pos.y + r), r, col, LightGlyph(light), LightFilled(light));
  if (with_word) {
    const char* w = word ? word : kLightWords[int(light)];
    const float th = S(14) * 1.33f;
    dl->AddText(bold_, S(14), ImVec2(pos.x + 2 * r + S(8), pos.y + r - th / 2), col, w);
  }
}

// ---------------------------------------------------------------------------------- the frame

void SetupApp::Frame() {
  // Results of the background work.
  if (worker_done_ && worker_.joinable()) {
    worker_.join();
    if (job_ == Job::kImport) {
      job_ = Job::kNone;
      if (import_ok_ && import_play_) {
        RequireProfile();
        profile_later_ = false;
        SaveSetupPrefs();
      }
      LoadProfile();
      StartScan({}, false);  // the lights again
    }
    if (job_ == Job::kRestore) {  // the before-restore copy is in the list now
      backup_pick_.clear();
      RefreshBackups(true);
    }
    if (job_ == Job::kInstall) {
      std::lock_guard<std::mutex> lock(mu_);
      for (size_t k = 0; k < install_outcome_.installed && k < install_items_.size(); ++k) {
        if (install_items_[k].kind == InstallItem::Kind::kDisc1) RequireProfile();
      }
      ModalInstallDone();
      arcade_due_ = true;  // the game may be in now (the arcade cars)
    }
    if (job_ == Job::kUninstall) {
      std::lock_guard<std::mutex> lock(mu_);
      if (uninstall_result_.ok) {
        uninstalled_ = true;
      } else {
        // Stopped before removing anything (the saves' copy failed): back on the page, with why.
        modal_ = {};
        modal_.kind = Modal::Kind::kError;
        modal_.title = "Nothing was removed";
        modal_.text = uninstall_result_.error;
        modal_.tech = uninstall_result_.detail;
      }
    }
    const bool first_scan = job_ == Job::kScan && !start_page_chosen_;
    if (first_scan) {
      // The first scan decides where the window opens, unless the
      // player has moved already (a first run opened on Content).
      start_page_chosen_ = true;
      if (page_ == Page::kInstall) page_ = StartPage();
    }
    const bool update_work = job_ == Job::kUpdate || job_ == Job::kUpdateCheck;
    const bool packs_moved = job_ == Job::kMovePacks;
    job_ = Job::kNone;
    if (update_work) OnUpdateWorkDone();
    if (packs_moved) {
      // The packs folder moved (or not): the layout from the settings file again, then the lights.
      ReloadLayout();
      StartScan({}, false);
      arcade_due_ = true;  // stopped for the move
    }
    // A new FM4ever that came in some other way than the in-app update (Linux: a new AppImage, which copies the program
    // in, whether or not setup can update itself; or a new FM4ever unpacked over the install by hand) leaves
    // the old game code behind: the first scan finds it stale and setup builds it at once, as an update would (its
    // work folder kept, so only what changed is compiled again). Only over game code that was built before: a first
    // install goes through the pages as ever.
    if (first_scan && (!InAppUpdateAvailable() || kProgramCopiedIn) && !update_unfinished_ && !options_.no_writes && !shots_ &&
        GameCodeNeeded() && !GameRunning() && OldGameCodeHere()) {
      SDL_Log("game code: stale after a new FM4ever: building it now");
      page_ = Page::kGame;
      StartInstall(Scope::kGame);
    }
  }
  // Started by the game's "Open setup": once the first look is in and no update or dialog has the window.
  if (!options_.game_code_for.empty() && !game_sent_done_ && start_page_chosen_ && job_ == Job::kNone && !shots_ &&
      !options_.no_writes && update_screen_ == UpdateScreen::kNone && modal_.kind == Modal::Kind::kNone && !update_unfinished_) {
    bool checked;
    {
      std::lock_guard<std::mutex> lock(mu_);
      checked = code_checked_ && have_state_;
    }
    if (checked) ActOnGameStart();
  }
  {
    std::vector<fs::path> pending, zips;
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (job_ == Job::kNone && update_screen_ == UpdateScreen::kNone) {
        pending.swap(pending_paths_);
        zips.swap(update_zip_picked_);
      }
    }
    // One zip that is, or is meant as, a release of FM4ever goes to the update; anything else is
    // scanned as ever (a zipped disc).
    if (!zips.empty()) {
      StartUpdateFileCheck(zips.back(), false);
    } else if (pending.size() == 1 && IsUpdateZip(pending[0])) {
      StartUpdateFileCheck(pending[0], false);
    } else if (!pending.empty()) {
      StartScan(std::move(pending), true);
    }
  }
  // Another setup held the lock at this start: look again now and then.
  if (update_screen_ == UpdateScreen::kAnother && job_ == Job::kNone && !shot_updating_ && SDL_GetTicks() >= update_retry_at_) {
    StartUpdateSettle(0);
  }
  // Update now's box: the signed list said this setup can't apply it.
  if (modal_.kind == Modal::Kind::kUpdateConfirm) {
    bool too_old;
    {
      std::lock_guard<std::mutex> lock(mu_);
      too_old = update_preview_.too_old;
    }
    if (too_old) ModalUpdateProblem(UpdateProblem::kSetupTooOld, "");
  }
  {
    // The DLSS line's picked file: one at a time, never while the game runs (it may have
    // the folder's file loaded).
    fs::path pick;
    bool pick_frame_gen = false;
    const bool running = GameRunning();
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (!dlss_picked_.empty() && !dlss_busy_ && !running && job_ != Job::kUpdate) {
        pick = dlss_picked_.back().first;
        pick_frame_gen = dlss_picked_.back().second;
        dlss_picked_.clear();
      }
    }
    if (!pick.empty()) StartDlssCheck(std::move(pick), pick_frame_gen);
    // Custom music's picked folder: written at once; the game reads it when it next starts.
    fs::path music_pick;
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (!music_picked_.empty()) music_pick = music_picked_.back();
      music_picked_.clear();
    }
    if (!music_pick.empty()) {
      const std::string folder = PathToUtf8(music_pick);
      std::string error;
      music_error_.clear();
      if (options_.no_writes || SetMusicFolder(user_config_, folder, &error)) {
        music_folder_ = folder;
        SDL_Log("music folder: chosen");
        StartMusicCount();
      } else {
        music_error_ = "The folder couldn't be saved.";
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "music folder: %s", error.c_str());
      }
    }
    // The packs folder's picked folder: the move is asked for in the card.
    fs::path packs_pick;
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (!packs_picked_.empty()) packs_pick = packs_picked_.back();
      packs_picked_.clear();
    }
    if (!packs_pick.empty()) AskPacksMove(PacksTargetFor(layout_, PacksChoice::kOther, packs_pick));
    // The arcade cars: when due; stopped when an FM4ever starts (this install's or another's: a shortcut,
    // the dev exe) - its builds end at once and it writes nothing to the store unless its short last phase has
    // begun; not waited for here (the window stays live); the rest once the game has closed.
    if (arcade_busy_ && (running || AnyFm4everRunning())) {
      if (!arcade_stop_) {
        arcade_stop_ = true;
        arcade_due_ = true;
      }
    } else {
      MaybeStartArcade();
    }
  }
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (show_found_ && job_ == Job::kNone) {
      show_found_ = false;
      modal_ = {};
      modal_.kind = Modal::Kind::kFound;
      modal_.found = last_added_;
    }
  }
  // Every group starts open (once, from the first state): each has a tab of its own now, where a folded group
  // would show nothing but its header.
  if (!groups_initialised_ && have_state_ && job_ == Job::kNone) {
    for (const char* g : {"g.dlc", "g.homespaces", "g.fm3", "g.fm1", "g.fh1", "g.fh2", "g.fh2ff", "g.fm2023"}) open_[g] = true;
    groups_initialised_ = true;
  }

  const ImGuiViewport* vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(vp->Pos);
  ImGui::SetNextWindowSize(vp->Size);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
  ImGui::Begin("##root", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoBringToFrontOnFocus);
  ImGui::PopStyleVar(2);
  ImGui::PushFont(body_, 15.0f);
  if (uninstalled_) {
    // Removed: one screen over the whole window, nothing else to visit.
    ScreenUninstalled(vp->Size.x, vp->Size.y);
    ImGui::PopFont();
    ModalWindow();
    ImGui::End();
    return;
  }
  if (update_screen_ != UpdateScreen::kNone) {
    // The update's done and failed screens: the whole window, until the player has answered.
    ScreenUpdate(vp->Size.x, vp->Size.y);
    ImGui::PopFont();
    ModalWindow();
    ImGui::End();
    return;
  }
  const float side_w = S(220);
  Sidebar(side_w, vp->Size.y);
  ImGui::SameLine(0, 0);
  ImGui::BeginChild("##main", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
  // The update checker's one question, over the pages until answered; not while installing
  // or uninstalling.
  if (update_pref_ == UpdatePref::kUnasked && HttpsAvailable() && job_ != Job::kInstall && job_ != Job::kUninstall &&
      job_ != Job::kUpdate && page_ != Page::kUninstall) {
    UpdateQuestion();
  } else if (UpdateCheckResult newer; update_notice_banner_ && UpdateNoticeShown(&newer) && !(page_ == Page::kOptions && UpdateOffered(newer))) {
    UpdateNoticeBanner(newer);  // App options shows the same offer in its own place
  }
  if (VersionBannerShown()) VersionBanner();
  if (GameCodeBannerShown()) GameCodeBanner();
  const float footer_h = S(66);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(34), S(24)));
  // Pages scroll when the text is large; the content list scrolls inside itself.
  ImGui::BeginChild("##page", ImVec2(0, ImGui::GetContentRegionAvail().y - footer_h),
                    ImGuiChildFlags_AlwaysUseWindowPadding,
                    0);
  ImGui::PopStyleVar();
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(10), S(8)));
  if (job_ == Job::kInstall) {
    PageProgress();
  } else if (job_ == Job::kUninstall) {
    PageUninstalling();
  } else if (job_ == Job::kUpdate) {
    PageUpdate();
  } else {
    switch (page_) {
      case Page::kInstall: PageInstall(); break;
      case Page::kGame: PageGame(); break;
      case Page::kProfile: PageProfile(); break;
      case Page::kContent: PageContent(); break;
      case Page::kSave: PageSave(); break;
      case Page::kDlss: PageDlss(); break;
      case Page::kMusic: PageMusic(); break;
      case Page::kOptions: PageOptions(); break;
      case Page::kUninstall: PageUninstall(); break;
    }
  }
  ImGui::PopStyleVar();
  if (shot_end_) ImGui::SetScrollY(ImGui::GetScrollMaxY());
  else if (options_.no_writes) ImGui::SetScrollY(0);  // --shots: each screen from its top
  ImGui::EndChild();
  Footer();
  ImGui::EndChild();
  ImGui::PopFont();
  ArcadeToast();
  ModalWindow();
  ImGui::End();
}

// The arcade cars' toast (a line and the
// step's progress, at the window's bottom right above the footer, while the arcade step builds cars; it fades
// in and out on its own. Drawn over the window (the foreground list), so it never takes input or focus.
void SetupApp::ArcadeToast() {
  bool on;
  float frac;
  if (shot_arcade_ >= 0) {
    on = true;
    frac = float(shot_arcade_) / 100.0f;
    arcade_toast_alpha_ = 1.0f;
  } else {
    ArcadeToastState s;
    {
      std::lock_guard<std::mutex> lock(mu_);
      s = arcade_toast_;
    }
    on = s.on && s.total > 0;
    // within a unit the bar creeps on (about 10 s each: the staging, a car, the names), never past 90 % of it
    const float in_unit = std::min(0.9f, float(SDL_GetTicks() - s.step_ms) / 10000.0f);
    frac = s.total > 0 ? std::min(1.0f, (float(s.done) + (s.done < s.total ? in_unit : 0.0f)) / float(s.total)) : 1.0f;
    if (on) {
      frac = std::max(frac, arcade_toast_frac_);  // never goes back
    } else {
      frac = 1.0f;  // done (or stopped): full while it fades
    }
    const float dt = std::max(0.0f, ImGui::GetIO().DeltaTime);
    arcade_toast_alpha_ = std::clamp(arcade_toast_alpha_ + (on ? dt / 0.25f : -dt / 0.6f), 0.0f, 1.0f);
  }
  arcade_toast_frac_ = on ? frac : 0.0f;
  if (arcade_toast_alpha_ <= 0.0f) return;
  const float a = arcade_toast_alpha_;
  auto fade = [a](ImU32 c) { return (c & 0x00FFFFFFu) | (ImU32(float((c >> 24) & 255) * a) << 24); };
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  const char* title = "SEGA racing fan, eh?";
  const char* line = "Setting up easter egg\xE2\x80\xA6";
  const float pad = S(14);
  const float text_w = std::max(bold_->CalcTextSizeA(S(15), FLT_MAX, 0, title).x,
                                body_->CalcTextSizeA(S(13), FLT_MAX, 0, line).x);
  // at least a comfortable bar, never wider than the pages beside the sidebar allow
  const float w = std::min(std::max(text_w + 2 * pad + S(4), S(280)), vp->Size.x - S(220) - S(40));
  const float h = pad + S(15) + S(6) + S(13) + S(12) + S(6) + pad;
  const ImVec2 p(vp->Pos.x + vp->Size.x - S(20) - w, vp->Pos.y + vp->Size.y - S(66) - S(14) - h);
  dl->AddRectFilled(ImVec2(p.x + S(2), p.y + S(3)), ImVec2(p.x + w + S(2), p.y + h + S(3)), fade(Rgb(0x000000, 120)), S(8));
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), fade(kPanel), S(8));
  dl->AddRect(p, ImVec2(p.x + w, p.y + h), fade(kLine2), S(8), 0, S(1));
  dl->AddRectFilled(ImVec2(p.x, p.y + S(8)), ImVec2(p.x + S(4), p.y + h - S(8)), fade(kAccent));
  float y = p.y + pad;
  const float inner = w - 2 * pad;
  dl->AddText(bold_, S(15), ImVec2(p.x + pad, y), fade(kText), title, nullptr, inner);
  y += S(15) + S(6);
  dl->AddText(body_, S(13), ImVec2(p.x + pad, y), fade(kMuted), line, nullptr, inner);
  y += S(13) + S(12);
  const float bar_h = S(6);
  dl->AddRectFilled(ImVec2(p.x + pad, y), ImVec2(p.x + pad + inner, y + bar_h), fade(kButton), bar_h / 2);
  if (frac > 0.0f || !on) {
    const float fw = std::max(bar_h, inner * (on ? frac : 1.0f));
    dl->AddRectFilled(ImVec2(p.x + pad, y), ImVec2(p.x + pad + fw, y + bar_h), fade(kAccent), bar_h / 2);
  }
}

// ---------------------------------------------------------------------------------- sidebar

void SetupApp::Sidebar(float w, float h) {
  ImGui::PushStyleColor(ImGuiCol_ChildBg, kSidebar);
  // Scrolls (wheel) only as a last resort, when even the compact sidebar is taller than the window.
  ImGui::BeginChild("##side", ImVec2(w, h), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 win = ImGui::GetWindowPos();
  const ImVec2 o = ImGui::GetCursorScreenPos();  // moves with the scroll
  dl->AddLine(ImVec2(win.x + w - 1, win.y), ImVec2(win.x + w - 1, win.y + h), kLine);

  ContentState st;
  bool have, code_ok;
  {
    std::lock_guard<std::mutex> lock(mu_);
    st = state_;
    have = have_state_;
    // the game code built for this PC and accepted by the game
    code_ok = code_ready_ || (!kit_.ok() && !code_checked_);
  }
  auto light_of = [&](const char* id) {
    const SourceState* s = st.Find(id);
    return s ? s->light : Light::kNotFound;
  };
  const bool game_ok = have && light_of("fm4.disc1") == Light::kInstalled &&
                       light_of("fm4.disc2") == Light::kInstalled && light_of("fm4.tu8") == Light::kInstalled &&
                       code_ok;
  // Optional content counts FM4's downloaded packs only (the game and Disc 2 are step 2's).
  int dlc_total = 0, dlc_installed = 0;
  for (const SourceState& ss : st.sources) {
    if (ss.src->game != "fm4" || ss.src->kind != "dlc") continue;
    ++dlc_total;
    dlc_installed += ss.light == Light::kInstalled;
  }
  const bool content_ok = have && dlc_installed == dlc_total;

  // The PLAY block, measured from the bottom: the button, the reason or the hint, the version line.
  const bool profile_ok = ProfileOk();
  const char* note = profile_ok ? "Close the game while setup runs." : "Make a profile or import your Xbox 360 save to play.";
  const float note_h = WrappedHeight(body_, S(11.5f), note, w - S(40));
  const float btn_h = S(15) + 2 * S(12);
  const float mode_h = S(17);  // the version line, always (the version in setup's window)
  // A newer FM4ever: a card above PLAY, near the version line.
  UpdateCheckResult newer;
  bool notice = UpdateNoticeShown(&newer) && job_ != Job::kUpdate;  // not on the update's own progress page
  float notice_h = notice ? UpdateNoticeHeight(w - S(40), newer) + S(12) : 0.0f;
  const float play_h0 = S(16) + btn_h + S(8) + note_h + (mode_h ? S(4) + mode_h : 0) + S(14);

  // Fit the rows above it:
  // full size, then compact.
  float logo = S(76), header = S(18) + S(76) + S(14), row = S(56);
  auto rows_h = [&]() { return header + 4 * row + S(20) + 4 * row; };
  if (rows_h() + play_h0 + notice_h > h) {
    logo = S(52);
    header = S(12) + S(52) + S(10);
    row = S(46);
  }
  // No room for the card without pushing PLAY down: the notice goes over the pages instead (a slim
  // banner, UpdateNoticeBanner), drawn after this in the same frame.
  update_notice_banner_ = notice && rows_h() + play_h0 + notice_h > h;
  if (update_notice_banner_) {
    notice = false;
    notice_h = 0;
  }
  const float play_h = play_h0 + notice_h;

  // The player's logo and the name: "FM4ever".
  float y = header - logo - (header == S(18) + S(76) + S(14) ? S(14) : S(10));
  if (logo_) {
    dl->AddImage(ImTextureRef(logo_), ImVec2(o.x + S(14), o.y + y), ImVec2(o.x + S(14) + logo, o.y + y + logo));
  }
  const float tx = logo_ ? S(14) + logo + S(8) : S(22);
  const float name_size = logo < S(76) ? S(22) : S(26);
  dl->AddText(head_, name_size, ImVec2(o.x + tx, o.y + y + logo * 0.18f), kText, "FM4ever");
  {
    float x = o.x + tx + S(1);
    for (const char* c = "SETUP"; *c; ++c) {
      const char s[2] = {*c, 0};
      dl->AddText(head_, S(12), ImVec2(x, o.y + y + logo * 0.18f + name_size * 1.25f), kMuted, s);
      x += head_->CalcTextSizeA(S(12), FLT_MAX, 0, s).x + S(3.5f);
    }
  }
  y = header;

  struct Item {
    Page page;
    const char* title;
    std::string sub;
    int state;  // 0 plain, 1 done, 2 needs you
    bool step = true;  // a numbered first-run step
  };
  std::string folder = PathToUtf8(layout_.exe_dir);
  bool dlss_added = false;
  bool music_songs = false;
  Item items[] = {
      {Page::kInstall, "Install type", std::string(layout_.paths.portable ? "Portable" : "Normal") + " \xC2\xB7 " + folder, 1},
      {Page::kGame, "Required game files", "FM4 Disc 1, FM4 Disc 2, Title Update", have ? (game_ok ? 1 : 2) : 0},
      {Page::kProfile, "User profile",
       // with the game's language when it isn't the default
       (profile_ok ? profile_.gamertag : profile_later_ ? std::string("Not yet: the game is locked") : std::string("Required")) +
           (game_language_ >= 0 && game_language_ != int(kDefaultGameLanguage)
                ? std::string(" \xC2\xB7 ") + kGameLanguages[game_language_].name
                : std::string()),
       profile_ok ? 1 : 2},
      // no sub-line: "16 of 16 packs" counted FM4's packs only,
      // beside the ported cars and tracks; the page has the counts
      {Page::kContent, "Optional content", std::string(), have ? (content_ok ? 1 : 2) : 0},
      {Page::kSave, "Saves", "Import an Xbox 360 or Xenia save\xE2\x80\xA6", 0, false},
      // Its own entry, not a panel on Optional
      // content; optional, never a numbered step.
      {Page::kDlss, "NVIDIA DLSS", DlssSidebarText(&dlss_added), dlss_added ? 1 : 0, false},
      // The player's own music for the game's CUSTOM MUSIC: optional, never a numbered step.
      {Page::kMusic, "Custom music", MusicSidebarText(&music_songs), music_songs ? 1 : 0, false},
      // Setup's own settings: text size, checking for new versions.
      {Page::kOptions, "App options", HttpsAvailable() ? "Text size, new versions" : "Text size", 0, false},
      // In the sidebar, not at the
      // foot of Install folder.
      {Page::kUninstall, "Uninstall", "Remove FM4ever from your PC", 0, false},
  };
  int number = 1;
  bool first_extra = true;
  // The rows' hover and selected backgrounds on a layer under everything else: a step's dots run down into
  // the next row, which would otherwise cover their lower half when hovered or selected.
  dl->ChannelsSplit(2);
  dl->ChannelsSetCurrent(1);
  for (const Item& it : items) {
    // DLSS on Windows and Linux; not elsewhere.
    if (it.page == Page::kDlss && !kDlssHere) continue;
    if (!it.step && first_extra) {
      // After the steps, unnumbered: the Saves page for later imports and restoring a backup, the uninstaller.
      dl->AddLine(ImVec2(o.x + S(20), o.y + y + S(10)), ImVec2(o.x + w - S(20), o.y + y + S(10)), kLine);
      y += S(20);
      first_extra = false;
    }
    const bool busy = job_ == Job::kInstall || job_ == Job::kUninstall || job_ == Job::kUpdate;
    const bool cur = page_ == it.page && !busy;
    const ImVec2 a(o.x, o.y + y), b(o.x + w - 1, o.y + y + row);
    ImGui::SetCursorScreenPos(a);
    ImGui::PushID(number);
    // Also while setup looks through the files (the window seemed stuck at start until the
    // scan was in); the pages' own buttons wait for it.
    if (ImGui::InvisibleButton("##nav", ImVec2(b.x - a.x, b.y - a.y)) && !busy &&
        (job_ == Job::kNone || job_ == Job::kScan)) {
      start_page_chosen_ = true;  // the first scan, still running, doesn't move the window elsewhere
      if (it.page == Page::kUninstall) OpenUninstall();  // the plan is made when the page opens
      else page_ = it.page;
    }
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    dl->ChannelsSetCurrent(0);
    if (cur) {
      dl->AddRectFilled(a, b, kSelected);
      dl->AddRectFilled(a, ImVec2(a.x + S(3), b.y), kAccent);
    } else if (hovered) {
      dl->AddRectFilled(a, b, Rgb(0x18181A));
    }
    dl->ChannelsSetCurrent(1);
    const ImVec2 c(a.x + S(35), a.y + row / 2);
    const float r = S(13);
    // The stepper: a
    // done step is green with the Installed light's check, a step to do is a hollow grey ring with
    // dimmed text; dots run to the next step, green below a done one.
    const bool done = it.state == 1;
    if (it.step && number < 4) {
      const ImU32 dots = done ? kGreen : kLine2;
      for (float yy = c.y + r + S(5); yy < c.y + row - r - S(3); yy += S(5.5f)) {
        dl->AddCircleFilled(ImVec2(c.x, yy), S(1.4f), dots, 8);
      }
    }
    if (done) {
      DrawGlyphCircle(dl, c, r, kGreen, Glyph::kCheck, true);
    } else if (it.page == Page::kUninstall) {
      DrawGlyphCircle(dl, c, r, cur ? kAccent : kMuted, Glyph::kCross, false);
    } else if (it.page == Page::kOptions) {
      // Three sliders: settings.
      const ImU32 col = cur ? kAccent : kMuted;
      dl->AddCircle(c, r - 1, cur ? kAccent : kDim, 24, S(2));
      for (int k = -1; k <= 1; ++k) {
        const float yy = c.y + k * S(4.5f), knob = c.x + (k == 0 ? S(2.5f) : -S(2.5f));
        dl->AddLine(ImVec2(c.x - S(6), yy), ImVec2(c.x + S(6), yy), col, S(1.4f));
        dl->AddCircleFilled(ImVec2(knob, yy), S(1.9f), col, 10);
      }
    } else if (it.page == Page::kDlss) {
      // An arrow up and out: upscaling (green check once a DLSS file is added, above).
      const ImU32 col = cur ? kAccent : kMuted;
      dl->AddCircle(c, r - 1, cur ? kAccent : kDim, 24, S(2));
      dl->AddLine(ImVec2(c.x - S(5), c.y + S(5)), ImVec2(c.x + S(5), c.y - S(5)), col, S(1.6f));
      dl->AddLine(ImVec2(c.x - S(0.5f), c.y - S(5)), ImVec2(c.x + S(5), c.y - S(5)), col, S(1.6f));
      dl->AddLine(ImVec2(c.x + S(5), c.y - S(5)), ImVec2(c.x + S(5), c.y + S(0.5f)), col, S(1.6f));
    } else if (it.page == Page::kMusic) {
      // A note: custom music.
      const ImU32 col = cur ? kAccent : kMuted;
      dl->AddCircle(c, r - 1, cur ? kAccent : kDim, 24, S(2));
      const ImVec2 head(c.x - S(2.5f), c.y + S(4));
      dl->AddCircleFilled(head, S(2.6f), col, 12);
      dl->AddLine(ImVec2(head.x + S(2.2f), head.y), ImVec2(head.x + S(2.2f), c.y - S(6)), col, S(1.5f));
      dl->AddLine(ImVec2(head.x + S(2.2f), c.y - S(6)), ImVec2(head.x + S(6.5f), c.y - S(3)), col, S(1.5f));
    } else if (!it.step) {
      // Two arrows: bring a save over.
      const ImU32 col = cur ? kAccent : kMuted;
      dl->AddCircle(c, r - 1, cur ? kAccent : kDim, 24, S(2));
      dl->AddLine(ImVec2(c.x - S(6), c.y - S(3)), ImVec2(c.x + S(6), c.y - S(3)), col, S(1.6f));
      dl->AddLine(ImVec2(c.x + S(3), c.y - S(6)), ImVec2(c.x + S(6), c.y - S(3)), col, S(1.6f));
      dl->AddLine(ImVec2(c.x - S(6), c.y + S(3)), ImVec2(c.x + S(6), c.y + S(3)), col, S(1.6f));
      dl->AddLine(ImVec2(c.x - S(3), c.y + S(6)), ImVec2(c.x - S(6), c.y + S(3)), col, S(1.6f));
    } else {
      dl->AddCircle(c, r - 1, cur ? kMuted : kDim, 24, S(2));
      const std::string n = std::to_string(number);
      const ImVec2 ts = head_->CalcTextSizeA(S(13), FLT_MAX, 0, n.c_str());
      dl->AddText(head_, S(13), ImVec2(c.x - ts.x / 2, c.y - ts.y / 2), cur ? kMuted : kDim, n.c_str());
    }
    // The current step keeps the red bar and a bright name; to do is greyed out. Long sub-lines lose
    // their middle (the folder's path), the whole line in a tooltip.
    const bool bright = done || cur || !it.step;
    const float tx2 = a.x + S(60), max_tw = b.x - tx2 - S(8);
    const float title_h = S(15) * 1.3f, sub_h = S(12.5f) * 1.3f;
    // a row without a sub-line has its name centred on the icon
    const float ty = c.y - (title_h + (it.sub.empty() ? 0.0f : sub_h)) / 2;
    dl->AddText(bold_, S(15), ImVec2(tx2, ty), bright ? kText : kMuted,
                Elide(bold_, S(15), it.title, max_tw).c_str());
    if (!it.sub.empty()) {
      const std::string sub = Elide(body_, S(12.5f), it.sub, max_tw);
      dl->AddText(body_, S(12.5f), ImVec2(tx2, ty + title_h), bright ? kMuted : kDim, sub.c_str());
      if (hovered && sub != it.sub) ImGui::SetTooltip("%s", it.sub.c_str());
    }
    y += row;
    ++number;
  }
  dl->ChannelsMerge();

  // Play, at the bottom; right below the rows when the window is too short for both.
  const float play_top = std::max(y, h - play_h);
  float py = play_top + S(16);
  const fs::path exe = layout_.exe_dir / kGameExeName;
  std::error_code ec;
  // and not while the arcade step
  // runs (its toast says so)
  const bool can_play = fs::exists(exe, ec) && game_ok && profile_ok && !GameRunning() && job_ != Job::kInstall &&
                        job_ != Job::kUninstall && job_ != Job::kUpdate && job_ != Job::kUpdateCheck &&
                        job_ != Job::kRestore && job_ != Job::kMovePacks && !arcade_busy_ && shot_arcade_ < 0;
  if (can_play && !play_ready_logged_) {
    play_ready_logged_ = true;
    SDL_Log("PLAY FM4EVER ready %.1f s after setup started", (SDL_GetTicks() - start_ticks_) / 1000.0);
  }
  if (notice) {
    UpdateNotice(ImVec2(o.x + S(20), o.y + py), w - S(40), newer);
    py += notice_h;
  }
  ImGui::SetCursorScreenPos(ImVec2(o.x + S(20), o.y + py));
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(S(16), S(12)));
  if (Button(GameRunning() ? "FM4EVER IS RUNNING" : "PLAY FM4EVER", true, can_play, w - S(40))) StartGame();
  ImGui::PopStyleVar();
  py += btn_h + S(8);
  // The game stays locked without a profile (lets setup finish).
  dl->AddText(body_, S(11.5f), ImVec2(o.x + S(22), o.y + py), profile_ok ? kDim : kYellow, note, nullptr, w - S(40));
  py += note_h;
  {
    // "Setup 0.4.10 · Normal install": FM4ever's one version, bottom left, always shown (it was
    // "Setup 0.1", and only with a profile); the header above already names FM4ever.
    const std::string mode = std::string("Setup " FM4EVER_VERSION_STRING " \xC2\xB7 ") +
                             (layout_.paths.portable ? "Portable install" : "Normal install") +
                             (layout_.user_override ? " (test root)" : "");
    dl->AddText(body_, S(11.5f), ImVec2(o.x + S(22), o.y + py + S(4)), kDim, Elide(body_, S(11.5f), mode, w - S(40)).c_str());
  }
  // The content's height, so a window shorter than everything scrolls the sidebar.
  ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + play_top + play_h - 1));
  ImGui::Dummy(ImVec2(1, 1));
  ImGui::EndChild();
  ImGui::PopStyleColor();
}
// ---------------------------------------------------------------------------------- pages

void SetupApp::PageInstall() {
  Heading("INSTALL TYPE");
  ImGui::Dummy(ImVec2(0, S(4)));
  Paragraph("FM4ever runs Forza Motorsport 4 on your PC using your own Xbox 360 discs and downloads. "
            "Keep the game closed while setup runs.",
            kMuted);
  ImGui::Dummy(ImVec2(0, S(8)));
  ImGui::PushFont(head_, 16.0f);
  ImGui::TextUnformatted("THIS INSTALL");
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, S(2)));

  ImDrawList* dl = ImGui::GetWindowDrawList();
  // Two cards side by side, or one above the other when they would be narrow; each as tall as its
  // text (the player's window, narrowed, pushed RECOMMENDED out of its card).
  const float avail = ImGui::GetContentRegionAvail().x;
  const bool stacked = (avail - S(16)) / 2 < S(300);
  const float w = stacked ? avail : (avail - S(16)) / 2;
  struct CardText {
    const char* title;
    const char* text;
    const char* badge;
  } cards[2] = {
      {"NORMAL INSTALL",
#ifdef _WIN32
       "Saves and optional content go in your Windows user folder, so they survive updates and reinstalls.",
#else
       "Saves and optional content go in your home folder, so they survive updates and reinstalls.",
#endif
       "RECOMMENDED"},
      {"PORTABLE INSTALL",
       "Everything stays in this folder, saves included. Good for a USB drive or a second PC.",
       nullptr},
  };
  // The badge goes after the title when both fit, else on a line of its own under it.
  auto badge_below = [&](const CardText& c) {
    if (!c.badge) return false;
    const float tw = head_->CalcTextSizeA(S(18), FLT_MAX, 0, c.title).x;
    const float bw = bold_->CalcTextSizeA(S(11), FLT_MAX, 0, c.badge).x + S(12);
    return S(48) + tw + S(12) + bw > w - S(16);
  };
  auto text_top = [&](const CardText& c) { return S(52) + (badge_below(c) ? S(26) : 0); };
  auto card_h = [&](const CardText& c) {
    return text_top(c) + WrappedHeight(body_, S(14), c.text, w - S(40)) + S(18);
  };
  float h = std::max(S(120), stacked ? 0.0f : std::max(card_h(cards[0]), card_h(cards[1])));
  const float h0 = stacked ? std::max(S(100), card_h(cards[0])) : h;
  const float h1 = stacked ? std::max(S(100), card_h(cards[1])) : h;
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const ImVec2 p2 = stacked ? ImVec2(p.x, p.y + h0 + S(12)) : ImVec2(p.x + w + S(16), p.y);
  auto card = [&](ImVec2 at, float ch, bool on, const CardText& c) {
    dl->AddRectFilled(at, ImVec2(at.x + w, at.y + ch), on ? kSelected : kPanel, S(10));
    dl->AddRect(at, ImVec2(at.x + w, at.y + ch), on ? kAccent : kLine2, S(10), 0, S(2));
    const ImVec2 rc(at.x + S(28), at.y + S(28));
    dl->AddCircle(rc, S(10), on ? kAccent : kMuted, 24, S(2));
    if (on) dl->AddCircleFilled(rc, S(5.5f), kAccent);
    dl->AddText(head_, S(18), ImVec2(at.x + S(48), at.y + S(17)), kText,
                Elide(head_, S(18), c.title, w - S(48) - S(16)).c_str());
    if (c.badge) {
      const bool below = badge_below(c);
      const float bx = below ? at.x + S(48) : at.x + S(48) + head_->CalcTextSizeA(S(18), FLT_MAX, 0, c.title).x + S(12);
      const float by = below ? at.y + S(46) : at.y + S(19);
      const ImVec2 bs = bold_->CalcTextSizeA(S(11), FLT_MAX, 0, c.badge);
      dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bs.x + S(12), by + bs.y + S(4)), kDeepRed, S(3));
      dl->AddText(bold_, S(11), ImVec2(bx + S(6), by + S(2)), kText, c.badge);
    }
    dl->AddText(body_, S(14), ImVec2(at.x + S(20), at.y + text_top(c)), kMuted, c.text, nullptr, w - S(40));
  };
  // The cards are the choice (the switch
  // was a button further down the page). A development setup's fm4.toml decides instead.
  // Locked once anything is installed: switching moves nothing, so the game would lose what is in the
  // other place (moving an install is not built yet).
  bool installed_any = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    installed_any = have_state_ && (state_.fm4_installed > 0 || state_.ports_installed > 0);
  }
  // Not while the optional content is in a folder of its own: a portable install keeps everything in its own
  // folder, so the switch waits until the player moves it back with the saves (nothing is moved without asking).
  const bool content_elsewhere = !layout_.content_setting.empty();
  const bool can_switch =
      !layout_.from_config && !installed_any && !content_elsewhere && job_ == Job::kNone && !GameRunning();
  auto clickable = [&](ImVec2 at, float ch, const char* id) {
    ImGui::SetCursorScreenPos(at);
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, ch)) && can_switch;
    if (can_switch && ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    return clicked;
  };
  const bool pick_normal = clickable(p, h0, "##normal");
  const bool pick_portable = clickable(p2, h1, "##portable");
  card(p, h0, !layout_.paths.portable, cards[0]);
  card(p2, h1, layout_.paths.portable, cards[1]);
  ImGui::SetCursorScreenPos(ImVec2(p.x, p2.y + h1 + S(8)));
  if (!layout_.from_config) {
    if (installed_any) {
      Paragraph(std::string(layout_.paths.portable ? "Portable" : "Normal") +
                    " install. The type can't change once something is installed.",
                kDim);
    } else if (content_elsewhere) {
      Paragraph("Normal install. To make it portable, first keep the optional content with your saves (below).", kDim);
    } else {
      Paragraph("Click one to choose, before installing.", kDim);
    }
  }  ImGui::Dummy(ImVec2(0, S(8)));
  if ((pick_normal && layout_.paths.portable) || (pick_portable && !layout_.paths.portable)) {
    // portable.txt next to FM4ever.exe (install_layout.h).
    std::error_code ec;
    const fs::path marker = layout_.exe_dir / kPortableMarker;
    if (layout_.paths.portable) {
      fs::remove(marker, ec);
    } else {
      std::ofstream(marker, std::ios::binary) << "This FM4ever install is portable: everything stays in this folder.\n";
    }
    ReloadLayout();
    LoadProfile();
    StartScan({}, false);
  }

  // Before the game is installed these folders don't exist yet: say where things will go and what
  // each part needs (where things are"?").
  ContentState st;
  {
    std::lock_guard<std::mutex> lock(mu_);
    st = state_;
  }
  auto missing_bytes = [&](auto pred) {
    uint64_t n = 0;
    for (const SourceState& ss : st.sources) {
      if (ss.light != Light::kInstalled && pred(*ss.src)) n += ss.src->size;
    }
    return n;
  };
  const SourceState* disc1 = st.Find("fm4.disc1");
  const bool game_in = disc1 && disc1->light == Light::kInstalled;
  ImGui::PushFont(head_, 16.0f);
  ImGui::TextUnformatted(game_in ? "WHERE THINGS ARE" : "WHERE SETUP WILL PUT THINGS");
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, S(2)));
  // Label, path, then "(needs about X · Y free)": the path loses its middle and the sizes go under it
  // when the line is short (a narrow window ran them past the edge: "1508.47 GB fr").
  auto line = [&](const char* k, const fs::path& v, uint64_t need) {
    const float label_w = S(200);
    const bool below = ImGui::GetContentRegionAvail().x < label_w + S(260);
    ImGui::PushStyleColor(ImGuiCol_Text, kDim);
    ImGui::TextUnformatted(k);
    ImGui::PopStyleColor();
    const float col = below ? ImGui::GetCursorPosX() + S(16) : ImGui::GetCursorPosX() + label_w;
    if (below) ImGui::SetCursorPosX(col);
    else ImGui::SameLine(col);
    const SpaceCheck sp = CheckSpace(v, 0);
    std::string extra;
    if (need) extra = "needs about " + SizeText(need);
    if (sp.free) extra += (extra.empty() ? "" : " \xC2\xB7 ") + SizeText(sp.free) + " free";
    if (!extra.empty()) extra = "(" + extra + ")";
    const float room = ImGui::GetContentRegionAvail().x;
    const std::string path = PathToUtf8(v);
    const float path_w = ImGui::CalcTextSize(path.c_str()).x;
    const float extra_w = ImGui::CalcTextSize(extra.c_str()).x;
    if (path_w + S(12) + extra_w <= room) {
      ImGui::TextUnformatted((path + "   " + extra).c_str());
    } else {
      PathText(v, room, kText);
      if (!extra.empty()) {
        ImGui::SetCursorPosX(col);
        ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
        ImGui::TextUnformatted(Elide(ImGui::GetFont(), ImGui::GetFontSize(), extra, room).c_str());
        ImGui::PopStyleColor();
      }
    }
  };
  line("FM4ever", layout_.exe_dir, 0);
  line("Game (Disc 1)", layout_.paths.game, missing_bytes([](const InventorySource& s) { return s.id == "fm4.disc1"; }));
  line("Title Update", layout_.paths.update, missing_bytes([](const InventorySource& s) { return s.id == "fm4.tu8"; }));
  const uint64_t packs_need = missing_bytes([](const InventorySource& s) {
    return s.game == "fm4" && (s.kind == "dlc" || s.kind == "disc2_pack");
  });
  // The packs in a folder of their own: saves and packs on lines of their own.
  if (PacksFolder(layout_).lexically_normal() == layout_.paths.user.lexically_normal()) {
    line("Saves and optional content", layout_.paths.user, packs_need);
  } else {
    line("Saves", layout_.paths.user, 0);
    line("Optional content", PacksFolder(layout_), packs_need);
  }
  ImGui::Dummy(ImVec2(0, S(10)));
  // A portable install keeps everything in its own folder: no optional content folder of its own.
  if (!layout_.paths.portable) PacksCard();
  if (layout_.from_config) {
    Paragraph("This is a development copy: its folders are set by hand, so the install type isn't changed here.",
              kDim);
  }
}

// ---------------------------------------------------------------------------------- the packs folder

void SetupApp::ReloadLayout() {
  const fs::path override = layout_.user_override ? layout_.paths.user : fs::path();
  layout_ = ResolveLayout(layout_.exe_dir, override, options_.user_config.empty() ? fs::path() : user_config_);
  packs_kind_ = PacksFolderMissing(layout_) ? DriveKind::kLocal : DriveKindOf(PacksFolder(layout_));
  packs_drives_ = RemovableDrives();
}

void SetupApp::AskPacksMove(const PacksTarget& target) {
  PacksUi ui;
  ui.target = target;
  ui.plan = PlanPacksMove(layout_, target);
  ui.kind = DriveKindOf(target.folder);
  if (!ui.plan.refused.empty()) {
    ui.state = 4;
    ui.result.error = ui.plan.refused;
    ui.result.detail = ui.plan.detail;
    SDL_Log("packs folder: %s refused: %s (%s)", PathToUtf8(target.folder).c_str(), ui.plan.refused.c_str(),
            ui.plan.detail.c_str());
  } else {
    ui.state = 1;
  }
  std::lock_guard<std::mutex> lock(mu_);
  packs_ = std::move(ui);
}

void SetupApp::StartPacksMove() {
  if (GameRunning() || job_ != Job::kNone || options_.no_writes) return;
  StopArcade();  // it writes the same store; due again after the move
  arcade_due_ = false;
  JoinWorker();
  job_ = Job::kMovePacks;
  worker_done_ = false;
  packs_cancel_ = false;
  PacksMovePlan plan;
  {
    std::lock_guard<std::mutex> lock(mu_);
    packs_.state = 2;
    packs_.progress = {};
    packs_.progress.total = packs_.plan.bytes;
    packs_.progress.phase = "copying";
    plan = packs_.plan;
  }
  const Layout layout = layout_;
  SDL_Log("packs folder: moving %s -> %s (%llu bytes, %llu files, %s)", PathToUtf8(plan.from).c_str(),
          PathToUtf8(plan.to).c_str(), (unsigned long long)plan.bytes, (unsigned long long)plan.files,
          plan.same_drive ? "same drive" : "copied");
  worker_ = std::thread([this, layout, plan] {
    const PacksMoveResult r = MovePacks(layout, user_config_, plan, packs_cancel_, [this](const PacksMoveProgress& p) {
      std::lock_guard<std::mutex> lock(mu_);
      packs_.progress = p;
    }, options_.jobs);
    SDL_Log("packs folder: %s%s%s", r.ok ? "moved" : r.cancelled ? "cancelled" : "not moved: ",
            r.ok || r.cancelled ? "" : r.error.c_str(), r.detail.empty() ? "" : (" (" + r.detail + ")").c_str());
    if (!r.warning.empty()) SDL_Log("packs folder: %s", r.warning.c_str());
    {
      std::lock_guard<std::mutex> lock(mu_);
      packs_.result = r;
      packs_.state = r.ok ? 3 : 4;
    }
    worker_done_ = true;
  });
}

// --shots: a made-up normal install with the game on D: and the saves on C:, its packs (8.12 GB) as each
// variant shows them. Nothing is read or written.
void SetupApp::ShotPacks(int variant) {
  if (!shot_base_layout_) shot_base_layout_ = layout_;
  layout_ = *shot_base_layout_;
  shot_packs_ = variant;
  packs_ = {};
  packs_kind_ = DriveKind::kLocal;
  packs_drives_.clear();
  if (variant == 0) return;
  layout_.from_config = layout_.user_override = false;
  layout_.paths.portable = false;
  layout_.exe_dir = PathFromUtf8("D:\\Games\\FM4ever");
  layout_.paths.game = layout_.exe_dir / "game";
  layout_.paths.update = layout_.exe_dir / "update";
  layout_.paths.data_root = PathFromUtf8("C:\\Users\\Player\\AppData\\Local\\FM4ever");
  layout_.paths.user = layout_.paths.data_root / "user";
  layout_.paths.content = layout_.paths.user;
  layout_.content_setting.clear();
  const uint64_t bytes = 8120000000ull;
  PacksUi& ui = packs_;
  ui.plan.from = layout_.paths.user;
  ui.plan.bytes = bytes;
  ui.plan.files = 1662;
  switch (variant) {
    case 2:  // asking: a USB stick / SD card
      ui.state = 1;
      ui.target = {PacksChoice::kOther, "F:\\FM4ever Optional Content", PathFromUtf8("F:\\FM4ever Optional Content")};
      ui.plan.to = ui.target.folder;
      ui.kind = DriveKind::kRemovable;
      break;
    case 3:  // moving next to the game files
      ui.state = 2;
      ui.target = {PacksChoice::kNextToGame, kPacksNextToGame, layout_.exe_dir / kPacksNextToGame};
      ui.plan.to = ui.target.folder;
      ui.progress = {3200000000ull, bytes, "copying"};
      break;
    case 4:  // moved there
      ui.state = 3;
      layout_.content_setting = kPacksNextToGame;
      layout_.paths.content = layout_.exe_dir / kPacksNextToGame;
      break;
    case 5:  // not enough space on the SD card / USB stick
      ui.state = 4;
      ui.result.error = "There isn't enough space on F:\\: the optional content needs 8.38 GB, and 2.10 GB is free. Nothing was "
                        "moved.";
      break;
    case 6:  // the packs' drive not connected
      layout_.content_setting = "G:\\FM4ever Optional Content";
      layout_.paths.content = PathFromUtf8("G:\\FM4ever Optional Content");
      break;
    case 8:  // a portable install: everything in its own folder, no card
      layout_.paths.portable = true;
      layout_.paths.data_root = layout_.exe_dir;
      layout_.paths.user = layout_.exe_dir / "user";
      layout_.paths.content = layout_.paths.user;
      packs_ = {};
      break;
    case 7:  // asking: a network drive
      ui.state = 1;
      ui.target = {PacksChoice::kOther, "\\\\NAS\\Games\\FM4ever Optional Content", PathFromUtf8("\\\\NAS\\Games\\FM4ever Optional Content")};
      ui.plan.to = ui.target.folder;
      ui.kind = DriveKind::kNetwork;
      break;
    default: break;
  }
}

int SetupApp::AutoMovePacks(const std::string& where, std::string* report) {
  if (!WaitForUpdateWork()) {
    *report = "an earlier update isn't settled";
    return 1;
  }
  JoinWorker();  // the first scan
  job_ = Job::kNone;
  const PacksTarget target = where == "with-saves"     ? PacksTargetFor(layout_, PacksChoice::kWithSaves)
                             : where == "next-to-game" ? PacksTargetFor(layout_, PacksChoice::kNextToGame)
                                                       : PacksTargetFor(layout_, PacksChoice::kOther, PathFromUtf8(where));
  const PacksMovePlan plan = PlanPacksMove(layout_, target);
  std::printf("packs: %s -> %s, %llu files, %s%s\n", PathToUtf8(plan.from).c_str(), PathToUtf8(plan.to).c_str(),
              (unsigned long long)plan.files, SizeText(plan.bytes).c_str(), plan.same_drive ? ", same drive" : "");
  std::fflush(stdout);
  if (!plan.refused.empty()) {
    *report = "refused: " + plan.refused + (plan.detail.empty() ? "" : " (" + plan.detail + ")");
    return plan.refused == "The optional content is already there." ? 2 : 1;
  }
  int last = -1;
  std::string last_phase;
  const auto start = std::chrono::steady_clock::now();
  // FM4SETUP_PACKS_COPY=1 (tests): copied as between two drives, though both folders are on one.
  PacksMoveTestHooks hooks;
  hooks.force_copy = SDL_getenv("FM4SETUP_PACKS_COPY") != nullptr;
  if (hooks.force_copy) std::printf("  (copied as between two drives: FM4SETUP_PACKS_COPY)\n");
  const PacksMoveResult r = MovePacks(layout_, user_config_, plan, packs_cancel_, [&](const PacksMoveProgress& p) {
    const int pct = p.total ? int(p.done * 100 / p.total) : 100;
    if (pct / 10 != last / 10 || p.phase != last_phase) {
      std::printf("  %s %d %%\n", p.phase.c_str(), pct);
      std::fflush(stdout);
      last = pct;
      last_phase = p.phase;
    }
  }, options_.jobs, &hooks);
  const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  ReloadLayout();
  char took[32];
  std::snprintf(took, sizeof(took), "%.1f s", s);
  *report = r.ok ? "moved in " + std::string(took) + "; the packs folder is now " + PathToUtf8(PacksFolder(layout_)) +
                       (r.warning.empty() ? "" : "; " + r.warning)
                 : "not moved: " + r.error + (r.detail.empty() ? "" : " (" + r.detail + ")");
  return r.ok ? 0 : 1;
}

int SetupApp::AutoUninstall(const std::string& saves, std::string* report) {
  if (saves != "keep-saves" && saves != "delete-saves") {
    *report = "--uninstall takes keep-saves or delete-saves";
    return 2;
  }
  if (!WaitForUpdateWork()) {
    *report = "an earlier update isn't settled";
    return 1;
  }
  JoinWorker();
  job_ = Job::kNone;
  const UninstallPlan plan = PlanUninstall(layout_);
  if (!plan.refused.empty()) {
    *report = "refused: " + plan.refused;
    return 1;
  }
  for (const UninstallPart& p : plan.remove) {
    std::printf("  remove %-20s %s (%s)\n", p.what.c_str(), PathToUtf8(p.path).c_str(), SizeText(p.bytes).c_str());
  }
  // A portable install's saves are never copied out here (the copy goes to Documents): kept or deleted.
  const SavesChoice choice = saves == "delete-saves" ? SavesChoice::kRemove : SavesChoice::kKeep;
  if (plan.portable && choice == SavesChoice::kKeep) {
    *report = "a portable install's saves go with its folder: use delete-saves";
    return 2;
  }
  std::fflush(stdout);
  fs::path exe;
#ifdef _WIN32
  {
    std::wstring buf(32768, L'\0');
    buf.resize(GetModuleFileNameW(nullptr, buf.data(), DWORD(buf.size())));
    exe = buf;
  }
#else
  exe = ExecutableFolder() / kSetupExeName;
#endif
  const UninstallResult r = RunUninstall(plan, choice, {}, exe, nullptr);
  std::string left;
  for (const auto& [path, why] : r.left) left += "\n  left: " + PathToUtf8(path) + " (" + why + ")";
  *report = (r.ok ? "uninstalled: freed " + SizeText(r.freed) : "not uninstalled: " + r.error) + left +
            (r.deferred.empty() ? "" : "\n  " + std::to_string(r.deferred.size()) + " of this program's files go after it exits");
  uninstall_result_ = r;
  uninstalled_ = r.ok;
  return r.ok ? 0 : 1;
}

void SetupApp::PacksCard() {
  PacksUi ui;
  {
    std::lock_guard<std::mutex> lock(mu_);
    ui = packs_;
  }
  const bool missing = shot_packs_ == 6 || (shot_packs_ == 0 && PacksFolderMissing(layout_));
  const bool dev_copy = (layout_.from_config || layout_.user_override) && shot_packs_ == 0;
  const bool running = GameRunning();
  const bool busy = job_ != Job::kNone && job_ != Job::kMovePacks;
  const PacksChoice current = CurrentPacksChoice(layout_);
  // Next to the game files: offered when the program folder is on another drive than the saves (the issue's case: a
  // games drive beside a small system drive), or when the packs are there now.
  const bool next_offered = shot_packs_ != 0 || current == PacksChoice::kNextToGame ||
                            (!layout_.paths.portable && !SameDrive(layout_.exe_dir, layout_.paths.user));
  const DriveKind kind = ui.state == 1 ? ui.kind : packs_kind_;

  // The light, the status line (the folder) and the paragraphs under it.
  ImU32 color = kGreen;
  Glyph glyph = Glyph::kCheck;
  bool filled = true;
  std::string status = DisplayPath(ui.state == 1 || ui.state == 2 ? ui.plan.from : PacksFolder(layout_));
  struct Para {
    std::string text;
    ImU32 color;
  };
  std::vector<Para> paras;
  float bar = -1;  // the move's share done, while moving
  if (missing) {
    color = kRed;
    glyph = Glyph::kCross;
    paras.push_back({"Setup can't find this folder. Connect the drive it is on. If the drive is gone for good, keep "
                     "the optional content with your saves and install it again.",
                     kRed});
  } else if (ui.state == 1) {
    color = kNotProvided;
    glyph = Glyph::kDot;
    filled = false;
    status = DisplayPath(ui.plan.to);
    paras.push_back({"Move the optional content (" + SizeText(ui.plan.bytes) + ") here? Setup copies it, checks the "
                     "copy, then removes the old one. If it stops part way, the optional content stays where it was.",
                     kText});
    if (ui.plan.same_drive) paras.back().text = "Move the optional content (" + SizeText(ui.plan.bytes) + ") here? It stays on "
                                                "the same drive, so this takes a moment.";
  } else if (ui.state == 2) {
    color = kNotProvided;
    glyph = Glyph::kDot;
    filled = false;
    status = DisplayPath(ui.plan.to);
    const PacksMoveProgress& p = ui.progress;
    bar = p.total ? float(double(p.done) / double(p.total)) : 0.0f;
    paras.push_back({"Moving the optional content\xE2\x80\xA6 " + SizeText(p.done) + " of " + SizeText(p.total) +
                         (p.phase.empty() || p.phase == "copying" ? std::string() : " \xC2\xB7 " + p.phase),
                     kText});
  } else if (ui.state == 3) {
    paras.push_back({"The optional content is in this folder now. The game uses it from its next start.", kGreen});
    if (!ui.result.warning.empty()) paras.push_back({ui.result.warning.substr(0, ui.result.warning.find('\n')), kYellow});
  } else if (ui.state == 4) {
    color = kRed;
    glyph = Glyph::kCross;
    paras.push_back({ui.result.error, kRed});
  } else {
    paras.push_back({"Optionally, you can install your FM4 DLC, Disc 2 car packs, and ported cars and tracks in another "
                     "location. Your saves and settings stay where they are.",
                     kMuted});
  }
  if (!missing && ui.state != 2) {
    if (kind == DriveKind::kNetwork) {
      paras.push_back({ui.state == 1 ? "This is a network drive. Loading can be slower, and the game can't start "
                                       "while the drive isn't connected."
                                     : "This folder is on a network drive. Loading can be slower, and the game can't "
                                       "start while the drive isn't connected.",
                       kYellow});
    } else if (kind == DriveKind::kRemovable) {
      paras.push_back({ui.state == 1 ? "This is a removable drive. If it is a slow USB stick or SD card, loading can "
                                       "be slower."
                                     : "This folder is on a removable drive. If it is a slow USB stick or SD card, "
                                       "loading can be slower.",
                       kYellow});
    }
    if ((ui.state == 0 || ui.state == 1) && kind == DriveKind::kLocal) {  // else the yellow line above says it
      paras.push_back({"An SSD or hard drive is best. Slow USB sticks, SD cards and network drives can make loading "
                       "slower.",
                       kDim});
    }
  }
  if (running && ui.state != 2) paras.push_back({"Close FM4ever to move the optional content.", kYellow});
  if (dev_copy) {
    paras = {{"This is a development copy: its folders are set by hand, so the optional content isn't moved here.", kDim}};
  }

  // The buttons, by state.
  struct Btn {
    std::string label;
    bool primary;
    bool enabled;
    int id;  // 0 with the saves, 1 next to the game, 2 another folder, 3 a removable drive, 4 move, 5 cancel, 6 forget
  };
  std::vector<Btn> buttons;
  const bool can = !running && !busy && !dev_copy;
  if (dev_copy) {
  } else if (missing) {
    buttons.push_back({"Keep optional content with my saves", false, can, 6});
  } else if (ui.state == 1) {
    buttons.push_back({"Move the optional content", true, can, 4});
    buttons.push_back({"Cancel", false, true, 5});
  } else if (ui.state == 2) {
    buttons.push_back({"Cancel", false, ui.progress.phase == "copying" && !packs_cancel_, 5});
  } else {
    // The current choice drawn selected (as TEXT SIZE's); pressing it again does nothing.
    buttons.push_back({"With my saves", current == PacksChoice::kWithSaves, can, 0});
    if (next_offered) buttons.push_back({"Next to the game files", current == PacksChoice::kNextToGame, can, 1});
    buttons.push_back({"Another folder\xE2\x80\xA6", current == PacksChoice::kOther, can, 2});
    if (!packs_drives_.empty()) buttons.push_back({"SD card or USB drive", false, can, 3});
  }

  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float full = ImGui::GetContentRegionAvail().x;
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float pad = S(14), r = S(10);
  const float text_x = pad + 2 * r + S(12);
  const float text_w = full - text_x - pad;
  const float title_h = S(16) * 1.25f, status_h = S(14) * 1.25f;
  float paras_h = 0;
  for (const Para& para : paras) paras_h += S(4) + WrappedHeight(body_, S(13), para.text, text_w);
  const float bar_h = bar >= 0 ? S(14) : 0.0f;
  // The buttons' rows: as many on a line as fit.
  ImGui::PushFont(bold_, 15.0f);
  const float pad_x = ImGui::GetStyle().FramePadding.x * 2;
  const float frame_h = ImGui::GetFrameHeight();
  std::vector<float> bw;
  for (const Btn& b : buttons) bw.push_back(ImGui::CalcTextSize(b.label.c_str()).x + pad_x);
  ImGui::PopFont();
  int rows = buttons.empty() ? 0 : 1;
  for (size_t i = 0, x = 0; i < bw.size(); ++i) {
    if (x > 0 && float(x) + S(10) + bw[i] > text_w) {
      ++rows;
      x = 0;
    }
    x = size_t(float(x) + (x > 0 ? S(10) : 0) + bw[i]);
  }
  const float buttons_h = rows ? S(10) + rows * frame_h + (rows - 1) * S(8) : 0.0f;
  const float h = pad * 2 + title_h + S(2) + status_h + paras_h + bar_h + buttons_h;
  dl->AddRectFilled(p, ImVec2(p.x + full, p.y + h), kPanel, S(8));
  dl->AddRect(p, ImVec2(p.x + full, p.y + h), kLine, S(8));
  DrawGlyphCircle(dl, ImVec2(p.x + pad + r, p.y + pad + title_h / 2), r, color, glyph, filled);
  float ty = p.y + pad;
  dl->AddText(head_, S(16), ImVec2(p.x + text_x, ty), kText, Elide(head_, S(16), "OPTIONAL CONTENT FOLDER", text_w).c_str());
  ty += title_h + S(2);
  const std::string shown = Elide(bold_, S(14), status, text_w);
  dl->AddText(bold_, S(14), ImVec2(p.x + text_x, ty), missing ? kRed : kText, shown.c_str());
  if (shown != status) {
    ImGui::SetCursorScreenPos(ImVec2(p.x + text_x, ty));
    ImGui::Dummy(ImVec2(text_w, status_h));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", status.c_str());
  }
  ty += status_h;
  for (const Para& para : paras) {
    ty += S(4);
    dl->AddText(body_, S(13), ImVec2(p.x + text_x, ty), para.color, para.text.c_str(), nullptr, text_w);
    ty += WrappedHeight(body_, S(13), para.text, text_w);
  }
  if (bar >= 0) {
    const float by = ty + S(6);
    dl->AddRectFilled(ImVec2(p.x + text_x, by), ImVec2(p.x + text_x + text_w, by + S(6)), kLine2, S(3));
    dl->AddRectFilled(ImVec2(p.x + text_x, by), ImVec2(p.x + text_x + text_w * std::clamp(bar, 0.0f, 1.0f), by + S(6)),
                      kAccent, S(3));
    ty += bar_h;
  }
  if (!buttons.empty()) {
    ty += S(10);
    ImGui::PushID("packs");
    float x = 0;
    for (size_t i = 0; i < buttons.size(); ++i) {
      if (x > 0 && x + S(10) + bw[i] > text_w) {
        x = 0;
        ty += frame_h + S(8);
      }
      ImGui::SetCursorScreenPos(ImVec2(p.x + text_x + x + (x > 0 ? S(10) : 0), ty));
      x += (x > 0 ? S(10) : 0) + bw[i];
      const Btn& b = buttons[i];
      ImGui::PushID(b.id);
      const bool pressed = Button(b.label.c_str(), b.primary, b.enabled);
      if (b.id == 1 && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", DisplayPath(layout_.exe_dir / kPacksNextToGame).c_str());
      }
      if (!b.enabled && running && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Close FM4ever first");
      }
      ImGui::PopID();
      if (!pressed || shots_) continue;
      if ((b.id == 0 && current == PacksChoice::kWithSaves) || (b.id == 1 && current == PacksChoice::kNextToGame)) continue;
      switch (b.id) {
        case 0: AskPacksMove(PacksTargetFor(layout_, PacksChoice::kWithSaves)); break;
        case 1: AskPacksMove(PacksTargetFor(layout_, PacksChoice::kNextToGame)); break;
        case 2: {
          // The dialog opens at the packs folder's drive (on a Steam Deck an SD card is under its removable media).
          const std::string start = PathToUtf8(PacksFolder(layout_).root_path());
          SDL_ShowOpenFolderDialog(PacksDialogCallback, this, window_, start.empty() ? nullptr : start.c_str(), false);
          break;
        }
        case 3: AskPacksMove(PacksTargetFor(layout_, PacksChoice::kOther, packs_drives_.front())); break;
        case 4: StartPacksMove(); break;
        case 5:
          if (ui.state == 2) {
            packs_cancel_ = true;
          } else {
            std::lock_guard<std::mutex> lock(mu_);
            packs_ = {};
          }
          break;
        case 6: {
          std::string error;
          if (ForgetPacksFolder(user_config_, &error)) {
            SDL_Log("packs folder: back to the user folder, nothing moved (the old folder isn't there)");
            {
              std::lock_guard<std::mutex> lock(mu_);
              packs_ = {};
            }
            ReloadLayout();
            if (job_ == Job::kNone) StartScan({}, false);
          } else {
            std::lock_guard<std::mutex> lock(mu_);
            packs_.state = 4;
            packs_.result.error = "Setup couldn't save the change in fm4.user.toml.";
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "packs folder: %s", error.c_str());
          }
          break;
        }
      }
    }
    ImGui::PopID();
  }
  ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + S(8)));
  ImGui::Dummy(ImVec2(full, 0));
}

// App options: setup's own settings, moved off
// Install folder (app options" on the left").
void SetupApp::PageOptions() {
  Heading("APP OPTIONS");
  ImGui::Dummy(ImVec2(0, S(4)));
  Paragraph("Options for the FM4ever Setup app. The game's own settings are found in the in-game Options menu.", kMuted);
  ImGui::Dummy(ImVec2(0, S(10)));
  ImGui::PushFont(head_, 16.0f);
  ImGui::TextUnformatted("TEXT SIZE");
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, S(2)));
  if (Button("Normal", !large_text_)) SetLargeText(false);
  ImGui::SameLine();
  if (Button("Large", large_text_)) SetLargeText(true);
#if defined(__linux__) || defined(_WIN32)
  SteamSection();
#endif
  if (HttpsAvailable()) {  // the update checker (Linux, with the system's libcurl)
    ImGui::Dummy(ImVec2(0, S(14)));
    UpdateSetting();
  }
  if (InAppUpdateAvailable()) {  // the update (Linux with libcurl's download functions)
    // A zip the player has, for no internet on this PC or a download of their own.
    ImGui::Dummy(ImVec2(0, S(8)));
    const ImVec2 a = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddLine(a, ImVec2(a.x + ImGui::GetContentRegionAvail().x, a.y), kLine);
    ImGui::Dummy(ImVec2(0, S(8)));
    ImGui::PushFont(head_, 16.0f);
    ImGui::TextUnformatted("UPDATE FROM A FILE");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, S(2)));
    if (InstallCanUpdate()) {
      Paragraph("Pick a downloaded FM4ever zip, or drop it on this window. Setup verifies it before changing anything.",
                kMuted);
      ImGui::Dummy(ImVec2(0, S(4)));
      if (Button("Choose a zip file\xE2\x80\xA6", false, UpdateIdle())) {
        static const SDL_DialogFileFilter kFilters[] = {{"FM4ever release (.zip)", "zip"}, {"All files", "*"}};
        SDL_ShowOpenFileDialog(UpdateZipDialogCallback, this, window_, kFilters, 2, nullptr, false);
      }
    } else {
      Paragraph(layout_.from_config || layout_.user_override || shot_updating_ == ShotSpec::kUDevCopy
                    ? "This is a development copy: its folders are set by hand, so it isn't updated this way."
#ifdef _WIN32
                    : "Setup can't update FM4ever in this folder: Windows doesn't let it write there.",
#else
                    : "Setup can't update FM4ever in this folder: it can't write there.",
#endif
                kDim);
    }
  }
}

// Where steam_shortcuts.h looks for Steam: Linux, the home ($HOME; none: Steam isn't looked for); Windows, an empty
// path, Steam's own folder from the registry.
static bool SteamHome(fs::path* home) {
#ifdef _WIN32
  *home = fs::path();
  return true;
#else
  const char* h = std::getenv("HOME");
  *home = h ? PathFromUtf8(h) : fs::path();
  return h != nullptr;
#endif
}

// App options' STEAM section (Linux; Windows):
// FM4ever as a non-Steam shortcut, so it starts from Steam and Game Mode (fm4setup/steam_shortcuts.h). Steam must be
// closed while its file is written: setup asks, closes it, writes, and starts it again.
void SetupApp::SteamSection() {
  if (layout_.from_config || layout_.user_override || options_.no_writes) return;  // a development copy
  ImGui::Dummy(ImVec2(0, S(14)));
  const ImVec2 a = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddLine(a, ImVec2(a.x + ImGui::GetContentRegionAvail().x, a.y), kLine);
  ImGui::Dummy(ImVec2(0, S(8)));
  ImGui::PushFont(head_, 16.0f);
  ImGui::TextUnformatted("STEAM");
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, S(2)));
#ifdef _WIN32
  Paragraph("Add FM4ever to your Steam library, so you can start it from Steam.", kMuted);
#else
  Paragraph("Add FM4ever to your Steam library, so it starts from Game Mode.", kMuted);
#endif
  ImGui::Dummy(ImVec2(0, S(4)));
  if (SteamGameMode()) {
    Paragraph("Switch to desktop mode to add FM4ever to Steam.", kDim);
    return;
  }
  SteamUi s;
  {
    std::lock_guard<std::mutex> lock(mu_);
    s = steam_;
  }
  if (s.state == 2) {
    Paragraph("Steam closes for a moment while FM4ever is added, then starts again.", kText);
    ImGui::Dummy(ImVec2(0, S(4)));
    if (Button("Continue", true)) StartSteamAdd(true);
    ImGui::SameLine();
    if (Button("Cancel", false)) {
      std::lock_guard<std::mutex> lock(mu_);
      steam_ = {};
    }
    return;
  }
  if (Button("ADD TO STEAM", false, s.state != 1 && !GameRunning())) StartSteamAdd(false);
  if (s.state == 1 && !s.phase.empty()) Paragraph(s.phase, kMuted);
  if (s.state == 3) Paragraph(s.message, s.error ? kYellow : kGreen);
}

void SetupApp::StartSteamAdd(bool close_steam) {
  if (steam_worker_.joinable()) steam_worker_.join();
  {
    std::lock_guard<std::mutex> lock(mu_);
    steam_ = {};
    steam_.state = 1;
  }
  const ShortcutSpec spec = FM4everShortcut(layout_.exe_dir);
  const fs::path art = SteamArtFolder(layout_.exe_dir);
  fs::path home;
  SteamHome(&home);
  steam_worker_ = std::thread([this, spec, art, home, close_steam] {
    const SteamResult r = AddToSteam(spec, art, home, close_steam, [this](const std::string& phase) {
      std::lock_guard<std::mutex> lock(mu_);
      steam_.phase = phase;
    });
    SDL_Log("Steam: %d %s", int(r.kind), r.detail.c_str());
    std::lock_guard<std::mutex> lock(mu_);
    steam_.state = 3;
    steam_.error = true;
    switch (r.kind) {
      case SteamResult::Kind::kAdded: steam_.message = "FM4ever is in your Steam library."; steam_.error = false; break;
      case SteamResult::Kind::kAlready: steam_.message = "FM4ever is already in your Steam library."; steam_.error = false; break;
      case SteamResult::Kind::kNeedsClose: steam_.state = 2; break;
      case SteamResult::Kind::kGameMode: steam_.message = "Switch to desktop mode to add FM4ever to Steam."; break;
#ifdef _WIN32
      case SteamResult::Kind::kFromSteam: steam_.message = "Start setup outside Steam to add FM4ever to Steam."; break;
#else
      case SteamResult::Kind::kFromSteam: steam_.message = "Start setup from the app menu to add FM4ever to Steam."; break;
#endif
      case SteamResult::Kind::kNoUser: steam_.message = "Sign in to Steam once, then try again."; break;
      case SteamResult::Kind::kNotClosed: steam_.message = "Steam didn't close. Close it and try again."; break;
      case SteamResult::Kind::kFailed: steam_.message = "FM4ever couldn't be added to Steam."; break;
      default: steam_.message = "Steam wasn't found."; break;
    }
  });
}

// ---------------------------------------------------------------------------------- uninstall

void SetupApp::OpenUninstall() {
  uninstall_plan_ = PlanUninstall(layout_);
#if defined(__linux__) || defined(_WIN32)
  {
    fs::path home;
    const bool known = SteamHome(&home);
    steam_in_uninstall_ = !uninstall_plan_.refused.empty() || !known ? false : SteamHasShortcut(layout_.exe_dir, home);
  }
#endif
  delete_saves_ = false;
  saves_copy_to_ = DefaultSavesCopyFolder();
  page_ = Page::kUninstall;
}

// --shots: a made-up install with the sizes of a real one (nothing is read or written).
void SetupApp::ShotUninstallPlan(bool portable) {
  UninstallPlan p;
  p.portable = portable;
  p.exe_dir = portable ? fs::path(L"D:\\Games\\FM4ever") : fs::path(L"C:\\Games\\FM4ever");
  p.data_root = portable ? p.exe_dir : fs::path(L"C:\\Users\\Player\\AppData\\Local\\FM4ever");
  const fs::path user = p.data_root / "user";
  auto add = [](std::vector<UninstallPart>& v, uint64_t& total, const char* what, fs::path path, uint64_t bytes,
                uint64_t files) {
    v.push_back({what, std::move(path), bytes, files});
    total += bytes;
  };
  add(p.remove, p.remove_bytes, "Game (Disc 1)", p.exe_dir / "game", 7380000000ull, 3105);
  add(p.remove, p.remove_bytes, "Title Update", p.exe_dir / "update", 98000000ull, 41);
  add(p.remove, p.remove_bytes, "FM4ever's programs", p.exe_dir / kGameExeName, 214000000ull, 16);
  add(p.remove, p.remove_bytes, "Installed optional content", user / "0000000000000000", 5260000000ull, 9214);
  add(p.remove, p.remove_bytes, "Game cache", user / "guest_cache", 412000000ull, 3);
  add(p.remove, p.remove_bytes, "Other game data", user / "fm4_setup.txt", 1000, 2);
  add(p.remove, p.remove_bytes, "Shader cache", p.data_root / "cache", 186000000ull, 1);
  add(p.remove, p.remove_bytes, "Logs", p.data_root / "logs", 2400000ull, 6);
  add(p.saves, p.saves_bytes, "Profile Speedy Driver", user / "E000BAEEC9510067", 21400000ull, 38);
  add(p.saves, p.saves_bytes, "Screenshots", p.exe_dir / "screenshots", 96000000ull, 14);
  if (!portable) p.others.push_back(p.exe_dir / "my setup");
  uninstall_plan_ = std::move(p);
  saves_copy_to_ = fs::path(L"C:\\Users\\Player\\Documents\\FM4ever saves\\ 18-40");
}

void SetupApp::StartUninstall() {
  if (GameRunning() || job_ == Job::kMovePacks) return;  // Not while the packs move
  StopArcade();
  arcade_due_ = false;
  JoinWorker();
  job_ = Job::kUninstall;
  worker_done_ = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    uninstall_progress_ = {};
    uninstall_result_ = {};
  }
  const SavesChoice saves = delete_saves_ ? SavesChoice::kRemove
                            : uninstall_plan_.portable ? SavesChoice::kCopyOut
                                                       : SavesChoice::kKeep;
  // This program: FM4ever-Setup.exe in the folder being removed goes once it has exited.
  fs::path exe;
#ifdef _WIN32
  {
    std::wstring buf(32768, L'\0');
    buf.resize(GetModuleFileNameW(nullptr, buf.data(), DWORD(buf.size())));
    exe = buf;
  }
#else
  exe = ExecutableFolder() / kSetupExeName;
#endif
  const bool steam = steam_in_uninstall_;
  worker_ = std::thread([this, saves, exe, steam] {
    UninstallResult r = RunUninstall(uninstall_plan_, saves, saves_copy_to_, exe, [this](const UninstallProgress& p) {
      std::lock_guard<std::mutex> lock(mu_);
      uninstall_progress_ = p;
    });
#if defined(__linux__) || defined(_WIN32)
    // FM4ever's shortcut in Steam: Steam closed for a moment and started again.
    if (r.ok && steam) {
      fs::path home;
      SteamHome(&home);
      const SteamResult s = RemoveFromSteam(uninstall_plan_.exe_dir, home, true, nullptr);
      SDL_Log("Steam: %d %s", int(s.kind), s.detail.c_str());
    }
#else
    (void)steam;
#endif
    {
      std::lock_guard<std::mutex> lock(mu_);
      uninstall_result_ = std::move(r);
    }
    worker_done_ = true;
  });
}

void SetupApp::HandOff() {
  if (!uninstalled_ || options_.no_writes) return;
  UninstallResult r;
  {
    std::lock_guard<std::mutex> lock(mu_);
    r = uninstall_result_;
  }
  // Something could not be removed: this program stays, so Uninstall can run again.
  if (!r.left.empty()) return;
  HandOffDelete(r.deferred, r.empty_folders);
}

void SetupApp::PageUninstall() {
  const UninstallPlan& p = uninstall_plan_;
  Heading("UNINSTALL FM4EVER");
  ImGui::Dummy(ImVec2(0, S(4)));
  Paragraph("Removes FM4ever from your PC. Your discs, images and downloads aren't touched.",
            kMuted);
  ImGui::Dummy(ImVec2(0, S(8)));
  if (!p.refused.empty()) {
    Paragraph(p.refused, kRed);
    return;
  }
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float avail = ImGui::GetContentRegionAvail().x;
  const bool narrow = avail < S(620);

  // What goes, per folder: a card per folder with a line per part and what it frees.
  ImGui::PushFont(head_, 16.0f);
  ImGui::TextUnformatted("WHAT GOES");
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, S(2)));
  struct Line {
    std::string what;
    fs::path path;
    uint64_t bytes = 0;
  };
  struct Folder {
    fs::path root;
    std::vector<Line> lines;
    uint64_t bytes = 0;
  };
  std::vector<Folder> folders;
  folders.push_back({p.exe_dir, {}, 0});
  if (!p.portable) folders.push_back({p.data_root, {}, 0});
  auto under = [](const fs::path& path, const fs::path& root) {
    const std::string a = PathToUtf8(path.lexically_normal()), b = PathToUtf8(root.lexically_normal());
#ifdef _WIN32
    return a.size() >= b.size() && _strnicmp(a.c_str(), b.c_str(), b.size()) == 0;
#else
    return a.size() >= b.size() && a.compare(0, b.size(), b) == 0;  // case-sensitive file names
#endif
  };
  // (a program folder inside the data folder, the Linux AppImage's normal install, keeps its own card)
  auto data_card = [&](const fs::path& path) { return !p.portable && under(path, p.data_root) && !under(path, p.exe_dir); };
  for (const UninstallPart& part : p.remove) {
    Folder& f = data_card(part.path) ? folders[1] : folders[0];
    auto it = std::find_if(f.lines.begin(), f.lines.end(), [&](const Line& l) { return l.what == part.what; });
    if (it == f.lines.end()) {
      // A part's own folder relative to its root (the program files: the folder itself).
      fs::path rel = part.path.lexically_relative(f.root);
      f.lines.push_back({part.what, rel, part.bytes});
    } else {
      it->bytes += part.bytes;
    }
    f.bytes += part.bytes;
  }
  if (delete_saves_) {
    for (const UninstallPart& part : p.saves) {
      Folder& f = data_card(part.path) ? folders[1] : folders[0];
      f.lines.push_back({part.what + " (your save)", part.path.lexically_relative(f.root), part.bytes});
      f.bytes += part.bytes;
    }
  }
  const float row_h = S(15) * 1.3f + S(6);
  for (const Folder& f : folders) {
    if (f.lines.empty()) continue;
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const float head_h = S(14) * 1.3f + S(14);
    const float h = head_h + row_h * float(f.lines.size()) + S(12);
    dl->AddRectFilled(o, ImVec2(o.x + avail, o.y + h), kPanel, S(10));
    dl->AddRect(o, ImVec2(o.x + avail, o.y + h), kLine, S(10));
    const std::string freed = "frees " + SizeText(f.bytes);
    const float freed_w = bold_->CalcTextSizeA(S(14), FLT_MAX, 0, freed.c_str()).x;
    const std::string root = PathToUtf8(f.root);
    dl->AddText(bold_, S(14), ImVec2(o.x + S(18), o.y + S(10)), kText,
                Elide(bold_, S(14), root, avail - S(54) - freed_w).c_str());
    dl->AddText(bold_, S(14), ImVec2(o.x + avail - S(18) - freed_w, o.y + S(10)), kText, freed.c_str());
    float y = o.y + head_h;
    dl->AddLine(ImVec2(o.x + S(18), y - S(5)), ImVec2(o.x + avail - S(18), y - S(5)), kLine);
    for (const Line& l : f.lines) {
      const std::string size = l.bytes < 1000000 ? std::string("under 1 MB") : SizeText(l.bytes);
      const float size_w = body_->CalcTextSizeA(S(14), FLT_MAX, 0, size.c_str()).x;
      // What it is and its size (the folders inside are FM4ever's business, not the player's).
      const float what_w = avail - S(54) - size_w;
      const bool saves = l.what.find("(your save)") != std::string::npos;
      dl->AddText(body_, S(14), ImVec2(o.x + S(18), y), saves ? kRed : kText, Elide(body_, S(14), l.what, what_w).c_str());
      dl->AddText(body_, S(14), ImVec2(o.x + avail - S(18) - size_w, y), kMuted, size.c_str());
      y += row_h;
    }
    ImGui::Dummy(ImVec2(avail, h + S(10)));
  }
  if (!p.others.empty()) {
    std::string names;
    for (size_t i = 0; i < p.others.size() && i < 4; ++i) names += (i ? ", " : "") + PathToUtf8(p.others[i].filename());
    if (p.others.size() > 4) names += ", \xE2\x80\xA6";
    Paragraph("Not FM4ever's, so left in place: " + names + ".", kDim);
  }
#if defined(__linux__) || defined(_WIN32)
  if (steam_in_uninstall_) {
    // FM4ever's shortcut in Steam goes too, which needs Steam closed for a moment.
    ImGui::Dummy(ImVec2(0, S(4)));
    ImGui::PushFont(bold_, 15.0f);
    ImGui::TextUnformatted("FM4ever in Steam");
    ImGui::PopFont();
    Paragraph(SteamGameMode()    ? "FM4ever stays in Steam: remove it in desktop mode."
              : StartedBySteam() ? "FM4ever stays in Steam: remove it there."
                                 : "Steam closes for a moment to remove it.",
              kMuted);
  }
#endif

  // The saves: kept (normal) or copied out first (portable), unless the player picks delete.
  ImGui::Dummy(ImVec2(0, S(10)));
  ImGui::PushFont(head_, 16.0f);
  ImGui::TextUnformatted("YOUR SAVES");
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, S(2)));
  std::string list;
  for (const UninstallPart& s : p.saves) {
    list += (list.empty() ? "" : " \xC2\xB7 ") + s.what + " (" + SizeText(s.bytes) + ")";
  }
  if (p.saves.empty()) {
    Paragraph("No saves or screenshots in this install.", kDim);
  } else {
    Paragraph(list, kMuted);
    ImGui::Dummy(ImVec2(0, S(4)));
    const fs::path user = p.data_root / "user";
    struct Choice {
      const char* title;
      std::string text;
      const char* badge;
      bool del;
    } choices[2] = {
        {p.portable ? "COPY MY SAVES OUT FIRST" : "KEEP MY SAVES",
         p.portable ? "They are copied to " + PathToUtf8(saves_copy_to_) +
                          " first. To play on with them, copy them into a new install."
                    : "They stay in " + PathToUtf8(user) +
                          ". Install FM4ever again and User profile finds them.",
         "RECOMMENDED", false},
        {"DELETE MY SAVES TOO", "Your careers, cars and screenshots are deleted for good. Setup asks once more.", nullptr,
         true},
    };
    const bool stacked = (avail - S(16)) / 2 < S(300);
    const float w = stacked ? avail : (avail - S(16)) / 2;
    auto card_h = [&](const Choice& c) {
      const float bw = c.badge ? bold_->CalcTextSizeA(S(11), FLT_MAX, 0, c.badge).x + S(12) : 0;
      const bool below = c.badge && S(48) + head_->CalcTextSizeA(S(17), FLT_MAX, 0, c.title).x + S(12) + bw > w - S(16);
      return S(48) + (below ? S(24) : 0) + WrappedHeight(body_, S(14), c.text, w - S(40)) + S(16);
    };
    const float h = stacked ? 0 : std::max(card_h(choices[0]), card_h(choices[1]));
    const ImVec2 o = ImGui::GetCursorScreenPos();
    float bottom = o.y;
    for (int k = 0; k < 2; ++k) {
      const Choice& c = choices[k];
      const float ch = stacked ? card_h(c) : h;
      const ImVec2 at = stacked ? ImVec2(o.x, bottom + (k ? S(12) : 0)) : ImVec2(o.x + k * (w + S(16)), o.y);
      const bool on = delete_saves_ == c.del;
      ImGui::SetCursorScreenPos(at);
      ImGui::PushID(k);
      if (ImGui::InvisibleButton("##saves", ImVec2(w, ch))) delete_saves_ = c.del;
      if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      ImGui::PopID();
      const ImU32 edge = on ? (c.del ? kRed : kAccent) : kLine2;
      dl->AddRectFilled(at, ImVec2(at.x + w, at.y + ch), on ? kSelected : kPanel, S(10));
      dl->AddRect(at, ImVec2(at.x + w, at.y + ch), edge, S(10), 0, S(2));
      const ImVec2 rc(at.x + S(28), at.y + S(26));
      dl->AddCircle(rc, S(10), on ? edge : kMuted, 24, S(2));
      if (on) dl->AddCircleFilled(rc, S(5.5f), edge);
      dl->AddText(head_, S(17), ImVec2(at.x + S(48), at.y + S(15)), kText, Elide(head_, S(17), c.title, w - S(64)).c_str());
      float ty = at.y + S(48);
      if (c.badge) {
        const float tw = head_->CalcTextSizeA(S(17), FLT_MAX, 0, c.title).x;
        const ImVec2 bs = bold_->CalcTextSizeA(S(11), FLT_MAX, 0, c.badge);
        const bool below = S(48) + tw + S(12) + bs.x + S(12) > w - S(16);
        const float bx = below ? at.x + S(48) : at.x + S(48) + tw + S(12);
        const float by = below ? at.y + S(44) : at.y + S(17);
        dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bs.x + S(12), by + bs.y + S(4)), kDeepRed, S(3));
        dl->AddText(bold_, S(11), ImVec2(bx + S(6), by + S(2)), kText, c.badge);
        if (below) ty += S(24);
      }
      dl->AddText(body_, S(14), ImVec2(at.x + S(20), ty), kMuted, c.text.c_str(), nullptr, w - S(40));
      bottom = at.y + ch;
    }
    ImGui::SetCursorScreenPos(ImVec2(o.x, std::max(bottom, o.y + h)));
    ImGui::Dummy(ImVec2(avail, S(10)));
  }
}

void SetupApp::PageUninstalling() {
  UninstallProgress pr;
  {
    std::lock_guard<std::mutex> lock(mu_);
    pr = uninstall_progress_;
  }
  Heading("UNINSTALLING");
  ImGui::Dummy(ImVec2(0, S(2)));
  Paragraph(pr.phase == "copying your saves" ? "Copying your saves out first; nothing is removed until they are copied."
                                             : "Removing FM4ever's files.",
            kMuted);
  ImGui::Dummy(ImVec2(0, S(6)));
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 o = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float line = S(16) * 1.3f;
  const float h = S(16) + line + S(6) + S(14) + S(18);
  dl->AddRectFilled(o, ImVec2(o.x + w, o.y + h), kPanel, S(10));
  dl->AddRect(o, ImVec2(o.x + w, o.y + h), kLine, S(10));
  std::string phase = pr.phase.empty() ? std::string("starting") : pr.phase;
  for (char& c : phase) c = char(std::toupper(static_cast<unsigned char>(c)));
  dl->AddText(head_, S(16), ImVec2(o.x + S(20), o.y + S(16)), kText, phase.c_str());
  const std::string nums = SizeText(pr.done) + " of " + SizeText(pr.total);
  const float nw = body_->CalcTextSizeA(S(13.5f), FLT_MAX, 0, nums.c_str()).x;
  dl->AddText(body_, S(13.5f), ImVec2(o.x + w - S(20) - nw, o.y + S(17)), kMuted, nums.c_str());
  const ImVec2 a(o.x + S(20), o.y + S(16) + line + S(6)), b(o.x + w - S(20), a.y + S(14));
  dl->AddRectFilled(a, b, Rgb(0x060606), S(7));
  const float frac = pr.total ? std::min(1.0f, float(double(pr.done) / double(pr.total))) : 0.0f;
  if (frac > 0) dl->AddRectFilled(a, ImVec2(a.x + (b.x - a.x) * frac, b.y), kAccent, S(7));
  ImGui::Dummy(ImVec2(w, h));
}

void SetupApp::ScreenUninstalled(float w, float h) {
  UninstallResult r;
  {
    std::lock_guard<std::mutex> lock(mu_);
    r = uninstall_result_;
  }
  const UninstallPlan& p = uninstall_plan_;
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(34), S(28)));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(10), S(8)));
  const float footer_h = S(66);
  ImGui::BeginChild("##done", ImVec2(w, h - footer_h), ImGuiChildFlags_AlwaysUseWindowPadding);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  // The logo and the name, as the sidebar shows them.
  {
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const float logo = S(52);
    if (logo_) dl->AddImage(ImTextureRef(logo_), o, ImVec2(o.x + logo, o.y + logo));
    dl->AddText(head_, S(22), ImVec2(o.x + (logo_ ? logo + S(10) : 0), o.y + S(12)), kText, "FM4ever");
    ImGui::Dummy(ImVec2(logo, logo + S(14)));
  }
  const bool clean = r.left.empty();
  {
    const ImVec2 o = ImGui::GetCursorScreenPos();
    DrawGlyphCircle(dl, ImVec2(o.x + S(17), o.y + S(17)), S(17), clean ? kGreen : kYellow, clean ? Glyph::kCheck : Glyph::kBang, true);
    ImGui::SetCursorScreenPos(ImVec2(o.x + S(46), o.y));
    ImGui::PushFont(head_, 30.0f);
    ImGui::TextUnformatted(clean ? "FM4EVER IS REMOVED" : "FM4EVER IS MOSTLY REMOVED");
    ImGui::PopFont();
    ImGui::SetCursorScreenPos(ImVec2(o.x, ImGui::GetCursorScreenPos().y));
  }
  ImGui::Dummy(ImVec2(0, S(4)));
  Paragraph(clean ? "You can close this window. Setup removes itself when you close it."
                  : "Some files are still in use (below). Close the program using them and run Uninstall again, "
                    "or delete them yourself.",
            kMuted);
  ImGui::Dummy(ImVec2(0, S(8)));
  std::vector<std::pair<std::string, std::string>> rows;
  rows.push_back({"Freed", r.freed < 1000000 ? std::string("under 1 MB") : SizeText(r.freed)});
  if (!r.saves_copied_to.empty()) {
    rows.push_back({"Saves copied to", PathToUtf8(r.saves_copied_to)});
  } else if (delete_saves_) {
    rows.push_back({"Saves", "deleted"});
  } else {
    for (const UninstallPart& s : p.saves) {
      if (s.what == "Screenshots") rows.push_back({"Screenshots kept in", PathToUtf8(s.path)});
    }
    if (std::any_of(p.saves.begin(), p.saves.end(), [](const UninstallPart& s) { return s.what != "Screenshots"; })) {
      rows.insert(rows.begin() + 1, {"Saves kept in", PathToUtf8(p.data_root / "user")});
    }
  }
  for (const fs::path& o : p.others) rows.push_back({"Not FM4ever's, left", PathToUtf8(o)});
  const float key_col = ImGui::GetContentRegionAvail().x < S(560) ? 0 : S(190);
  auto row = [&](const std::string& k, const std::string& v, ImU32 col) {
    ImGui::PushStyleColor(ImGuiCol_Text, kDim);
    ImGui::TextUnformatted(k.c_str());
    ImGui::PopStyleColor();
    if (key_col) ImGui::SameLine(S(34) + key_col);
    else ImGui::SetCursorPosX(S(34) + S(16));
    if (v.find(":\\") != std::string::npos) {
      PathText(PathFromUtf8(v), ImGui::GetContentRegionAvail().x, col);
    } else {
      ImGui::PushStyleColor(ImGuiCol_Text, col);
      ImGui::TextUnformatted(v.c_str());
      ImGui::PopStyleColor();
    }
  };
  for (const auto& [k, v] : rows) row(k, v, kText);
  if (!clean) {
    ImGui::Dummy(ImVec2(0, S(8)));
    ImGui::PushFont(head_, 16.0f);
    ImGui::TextUnformatted("NOT REMOVED");
    ImGui::PopFont();
    size_t shown = 0;
    for (const auto& [path, why] : r.left) {
      if (++shown > 12) break;
      PathText(path, ImGui::GetContentRegionAvail().x, kText);
      ImGui::SetCursorPosX(S(34) + S(16));
      ImGui::PushStyleColor(ImGuiCol_Text, kYellow);
      ImGui::TextUnformatted(why.c_str());
      ImGui::PopStyleColor();
    }
    if (r.left.size() > 12) Paragraph("and " + std::to_string(r.left.size() - 12) + " more", kDim);
  }
  ImGui::EndChild();
  ImGui::PopStyleVar(2);

  // The footer: open what is left, close.
  ImGui::PushStyleColor(ImGuiCol_ChildBg, kFooter);
  ImGui::BeginChild("##donefooter", ImVec2(w, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
  const ImVec2 o = ImGui::GetWindowPos();
  const ImVec2 sz = ImGui::GetWindowSize();
  ImGui::GetWindowDrawList()->AddLine(o, ImVec2(o.x + sz.x, o.y), kLine);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(12), 0));
  const fs::path open = !r.saves_copied_to.empty() ? r.saves_copied_to
                        : !clean || !p.others.empty() ? p.exe_dir
                        : (!delete_saves_ && !p.saves.empty()) ? p.data_root / "user"
                                                               : fs::path();
  const char* open_label = !r.saves_copied_to.empty() ? "Open the saves' copy" : "Open the folder";
  ImGui::PushFont(bold_, 15.0f);
  const float open_w = open.empty() ? 0 : ImGui::CalcTextSize(open_label).x + ImGui::GetStyle().FramePadding.x * 2 + S(4);
  ImGui::PopFont();
  const float close_w = S(140);
  ImGui::SetCursorScreenPos(ImVec2(o.x + sz.x - S(34) - close_w - (open_w ? open_w + S(12) : 0),
                                   o.y + sz.y / 2 - ImGui::GetFrameHeight() / 2));
  if (!open.empty()) {
    if (Button(open_label, false, true, open_w)) {
#ifdef _WIN32
      ShellExecuteW(nullptr, L"open", open.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
      OpenFolder(fs::path(open));
#endif
    }
    ImGui::SameLine();
  }
  if (Button("Close", true, true, close_w)) quit_ = true;
  ImGui::PopStyleVar();
  ImGui::EndChild();
  ImGui::PopStyleColor();
}

void SetupApp::PageGame() {
  Heading("REQUIRED GAME FILES");
  ImGui::Dummy(ImVec2(0, S(4)));
  Paragraph("Add your Forza Motorsport 4 discs and Title Update: disc images (.iso or .zip), extracted folders, "
            "or the update file. Supported: US, European, Australian and Japanese discs, Rev 1 (Game of the Year) "
            "and the Essentials Edition.",
            kMuted);
  ImGui::Dummy(ImVec2(0, S(8)));
  ContentState st;
  ScanResult scan;
  {
    std::lock_guard<std::mutex> lock(mu_);
    st = state_;
    scan = scan_;
  }
  // A new version unzipped into a new folder: the install that has the game files, until Disc 1 is in here.
  if (const SourceState* d1 = st.Find("fm4.disc1"); !earlier_install_.empty() && (!d1 || d1->light != Light::kInstalled)) {
#ifdef _WIN32
    const char* how = ". To update it, use Update now in that folder's setup, or unzip the new version over that folder. ";
#else
    const char* how = ". To update it, start the new AppImage, or unpack the new version over that folder. ";  // no Update now
#endif
    Paragraph("FM4ever is already installed with your game files in " + DisplayPath(earlier_install_) + how +
                  "Here, Disc 1 and the Title Update would be installed again.",
              kYellow);
    ImGui::Dummy(ImVec2(0, S(8)));
  }
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const bool busy = job_ != Job::kNone;
  struct Row {
    const char* id;
    const char* title;
    fs::path where;
    const char* hint;
  } rows[] = {
      {"fm4.disc1", "FORZA MOTORSPORT 4, DISC 1", layout_.paths.game, "the disc image, or a folder with its files"},
      {"fm4.disc2", "FORZA MOTORSPORT 4, DISC 2", ContentStore(layout_) / "00000002",
       "the disc image, or a folder with its 4 car packs (as package files or unpacked folders)"},
      // FM4's own update, named as FM4's (a Discord player took the optional Forza Horizon Title Update row on
      // Optional content for it). Where players have it: Where is it?
      {"fm4.tu8", "FORZA MOTORSPORT 4, TITLE UPDATE 0.0.4.8", layout_.paths.update,
       "the file tu00000008_00000000 (about 8.2 MB), or the folder that holds it"},
  };
  for (const Row& r : rows) {
    const SourceState* s = st.Find(r.id);
    const Light light = s ? s->light : Light::kNotFound;
    std::string status;
    ImU32 col = kMuted;
    const bool disc2 = std::string(r.id) == "fm4.disc2";
    const bool disc1 = std::string(r.id) == "fm4.disc1";
    const bool update = std::string(r.id) == "fm4.tu8";
    // The print of Disc 1: named on its row, and it decides whether the update and Disc 2 are needed.
    const InventorySource* edition = st.disc1_edition;
    const bool other_print = edition && !edition->edition_of.empty();
    if (s && s->not_needed) {
      status = update ? "Not needed: the " + edition->short_name + " disc has Title Update 0.0.4.8 built in."
                      : "Not needed: the Essentials Edition has no Disc 2. Its 4 car packs install too if you have "
                        "another edition's Disc 2.";
    } else if (light == Light::kInstalled) {
      status = disc2   ? std::string("Its 4 car packs are installed.")
               : disc1 && other_print ? "Installed: the " + edition->short_name + " disc."
               : update && s->edition ? "Installed: the " + s->edition->short_name + " disc's final update."
                                      : std::string("Installed.");
    } else if (light == Light::kFound) {
      status = "Found: " + FoundText(s->found, s->found_member);
      if (disc1 && s->found_edition && !s->found_edition->edition_of.empty()) {
        status += " (the " + s->found_edition->short_name + " disc)";
      }
      // the European disc's final update: the same game as 0.0.4.8
      if (update && s->found_edition && !s->found_edition->edition_of.empty()) {
        status += " (the " + s->found_edition->short_name + " disc's final update, which works too)";
      }
      col = kText;
    } else {
      // Once one of the three is in: the first missing one, in the page's order, is what to add next.
      const char* next_id = AnyGameFileIn(st) ? NextGameFile(st) : nullptr;
      const bool next = next_id && std::string(next_id) == r.id;
      status = next    ? "Add this next: " + std::string(r.hint) + "."
               : disc2 ? "Not all of its 4 car packs are here. Pick " + std::string(r.hint) + "."
                       : "Pick " + std::string(r.hint) + ".";
      // The European and Japanese discs take the same update as the US one. The European disc's own final update gives
      // the same game too; its older ones and the Japanese disc's own don't.
      if (update) {
        const InventorySource* own = other_print ? inv_.UpdateEdition("fm4.tu8", edition->media_id) : nullptr;
        if (own) {
          status += " Your " + edition->short_name + " disc takes this US update too, or its own final update, " +
                    UpdateFileText(*own) + ".";
        } else {
          if (other_print) status += " Your " + edition->short_name + " disc takes this US update too.";
          for (const InventorySource& e : inv_.editions) {
            if (e.edition_of == "fm4.tu8") status += " The " + e.short_name + " disc's final update, " + UpdateFileText(e) + ", works too.";
          }
        }
      }
      col = next ? kYellow : kText;
      // An update setup can't use was found: an older one for the US disc or the European one, or another
      // edition's own
      if (update && s && s->older_edition_update) {
        status = "Found " + OlderEditionUpdateText(*s->older_edition_update) + ". Pick " + std::string(r.hint) + ".";
        col = next ? kYellow : kRed;
      } else if (update && s && s->older_update) {
        status = "Found an older update: FM4ever needs Title Update 0.0.4.8. Pick " + std::string(r.hint) + ".";
        col = next ? kYellow : kRed;
      } else if (update && s && s->other_edition_update) {
        const InventorySource* ed = inv_.Disc1Edition(s->other_edition_update);
        status = "Found " + (ed ? "the " + ed->short_name + " disc's own update" : std::string("an update for another edition of FM4")) +
                 ": FM4ever takes the US Title Update 0.0.4.8" + FinalUpdatesText(inv_) + ". Pick " + std::string(r.hint) + ".";
        col = next ? kYellow : kRed;
      }
    }
    for (const FoundFile& f : scan.files) {
      if (!f.note.empty() && disc1) {
        status = "Can't use " + PathToUtf8(f.path.filename()) + ": " + f.note + ".";
        // a print setup doesn't know: its media ID and regions are in the note; the prints it takes follow
        if (f.unknown_print) status += " " + SupportedPrintsText(inv_);
        col = kRed;
      }
      // FM4 that isn't the disc: a Games on Demand package or a hard drive install, while no Disc 1 is in
      if (disc1 && f.digital != FoundFile::Digital::kNone && light == Light::kNotFound) {
        status = "Can't use " + PathToUtf8(f.path.filename()) + ". " + DigitalCopyText(f.digital);
        col = kRed;
      }
    }
    // Disc 1 installed and another print's Disc 1 added: never mixed with it.
    if (disc1 && s && s->other_edition && light == Light::kInstalled) {
      status = "Installed: the " + (edition ? edition->short_name : std::string("US")) + " disc. " +
               PathToUtf8(s->found.filename()) + " is from another edition and won't be used.";
      col = kRed;
    }
    // An extracted Disc 1 or update with changed or missing files: refused.
    const bool refused = s && light == Light::kNotFound && !s->problem.empty() && !disc2;
    if (refused) {
      std::error_code dec;
      if (fs::is_directory(s->problem_path, dec)) {
        status = "Can't use this folder: " + s->problem + ". Use the " +
                 (std::string(r.id) == "fm4.disc1" ? "disc image, or an unchanged copy of the disc."
                                                   : "update file, or an unchanged copy of it.");
      } else {
        status = s->problem + ". Pick another file.";  // a file an install refused by its SHA-1
      }
      col = kRed;
    }
    for (const FoundFile& f : scan.files) {
      // Disc 2's car packs as unpacked folders, with files missing or different
      const InventorySource* fs_src = f.problem.empty() ? nullptr : inv_.Find(f.source_id);
      if (disc2 && light != Light::kInstalled && fs_src && fs_src->provided_by == "fm4.disc2" &&
          !scan.ForSource(f.source_id)) {
        status = "Can't use the folder of " + fs_src->display_name + ": " + f.problem +
                 ". Copy it again from where you got it.";
        col = kRed;
      }
    }
    // The light beside the title when there is room, above it when not; the REQUIRED badge after the
    // title or under it; the status over the card's width; the buttons on their own row. The card is
    // as tall as all that.
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const bool wide = w >= S(620);
    const float x0 = wide ? S(180) : S(18);
    const float text_w = w - x0 - S(18);
    const float title_y = wide ? S(13) : S(46);
    const float tw = head_->CalcTextSizeA(S(17), FLT_MAX, 0, r.title).x;
    const float badge_w = bold_->CalcTextSizeA(S(10.5f), FLT_MAX, 0, "REQUIRED").x + S(16);
    const bool badge_below = tw + S(10) + badge_w > text_w;
    const float status_y = title_y + S(31) + (badge_below ? S(24) : 0);
    // Paths have no spaces to wrap at: the status wraps at its words, and a path line that is still
    // too long breaks anywhere (ImGui's word wrap does that for one long word).
    const float status_h = WrappedHeight(body_, S(13), status, text_w);
    const float bw = S(96);
    const float buttons_y = status_y + status_h + S(12);
    const float h = buttons_y + ImGui::GetFrameHeight() + S(14);
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kPanel, S(10));
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), kLine, S(10));
    DrawLight(dl, ImVec2(p.x + S(18), p.y + S(16)), light, true);
    dl->AddText(head_, S(17), ImVec2(p.x + x0, p.y + title_y), kText, Elide(head_, S(17), r.title, text_w).c_str());
    const float bx = badge_below ? p.x + x0 : p.x + x0 + tw + S(10);
    const float by = badge_below ? p.y + title_y + S(27) : p.y + title_y + S(2);
    dl->AddRect(ImVec2(bx, by), ImVec2(bx + badge_w, by + S(18)), Rgb(0x8A6D1E), S(3));
    dl->AddText(bold_, S(10.5f), ImVec2(bx + S(8), by + S(2)), Rgb(0xE8C766), "REQUIRED");
    dl->AddText(body_, S(13), ImVec2(p.x + x0, p.y + status_y), col, status.c_str(), nullptr, text_w);
    const bool details = refused && !s->problem_details.empty();
    // The update's own help: which file, and where players usually have it, until it is in.
    const bool help = update && light != Light::kInstalled && light != Light::kFound && !(s && s->not_needed);
    const int buttons = 2 + (details ? 1 : 0);
    const float help_w = S(124);
    const float row_w = buttons * bw + (buttons - 1) * S(10) + (help ? help_w + S(10) : 0.0f);
    ImGui::SetCursorScreenPos(ImVec2(p.x + w - row_w - S(18), p.y + buttons_y));
    ImGui::PushID(r.id);
    if (help) {
      if (Button("Where is it?", false, true, help_w)) ShowUpdateHelp();
      ImGui::SameLine(0, S(10));
    }
    if (details) {
      // the files that differ, one per line
      if (Button("Details", false, true, bw)) {
        modal_ = {};
        modal_.kind = Modal::Kind::kError;
        modal_.title = "Can't use this folder";
        modal_.text = status;
        modal_.tech = DisplayPath(s->problem_path) + "\n" + s->problem_details;
      }
      ImGui::SameLine(0, S(10));
    }
    if (Button("File\xE2\x80\xA6", false, !busy, bw)) {
      // SDL takes "*" only as a whole pattern. All files
      // first: the update and the packs have no extension.
      static const SDL_DialogFileFilter kFilters[] = {
          {"All files", "*"}, {"Disc images (.iso, .zip)", "iso;xiso;zip"}};
      SDL_ShowOpenFileDialog(FileDialogCallback, this, window_, kFilters, 2, nullptr, true);
    }
    ImGui::SameLine(0, S(10));
    if (Button("Folder\xE2\x80\xA6", false, !busy, bw)) {
      SDL_ShowOpenFolderDialog(FileDialogCallback, this, window_, nullptr, true);
    }
    ImGui::PopID();
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + S(10)));
    ImGui::Dummy(ImVec2(w, 0));
  }
  // The game code: made for this PC from Disc 1 and the update, by setup itself. No buttons:
  // the install builds it.
  if (kit_.ok()) {
    bool code_ready;
    {
      std::lock_guard<std::mutex> lock(mu_);
      code_ready = code_ready_;
    }
    bool game_in = true;
    for (const char* id : {"fm4.disc1", "fm4.tu8"}) {
      const SourceState* s = st.Find(id);
      game_in = game_in && s && s->light == Light::kInstalled;
    }
    const Light light = code_ready ? Light::kInstalled : game_in ? Light::kFound : Light::kNotProvided;
    const char* word = code_ready ? "Recompiled" : game_in ? "To recompile" : "Waiting";
    // A disc with the update built in: made from Disc 1 alone.
    const bool with_update = st.NeedsUpdate();
    const std::string status =
        code_ready ? std::string("Recompiled and verified.")
        : game_in  ? std::string("Recompiled when you install (a few minutes).")
                   : std::string(with_update ? "Recompiled once Disc 1 and the Title Update are installed."
                                             : "Recompiled once Disc 1 is installed.");
    const char* title = "GAME CODE FOR THIS PC";
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const bool wide = w >= S(620);
    const float x0 = wide ? S(180) : S(18);
    const float text_w = w - x0 - S(18);
    const float title_y = wide ? S(13) : S(46);
    const float tw = head_->CalcTextSizeA(S(17), FLT_MAX, 0, title).x;
    const float badge_w = bold_->CalcTextSizeA(S(10.5f), FLT_MAX, 0, "REQUIRED").x + S(16);
    const bool badge_below = tw + S(10) + badge_w > text_w;
    const float status_y = title_y + S(31) + (badge_below ? S(24) : 0);
    const float status_h = WrappedHeight(body_, S(13), status, text_w);
    const float h = status_y + status_h + S(16);
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kPanel, S(10));
    dl->AddRect(p, ImVec2(p.x + w, p.y + h), kLine, S(10));
    DrawLight(dl, ImVec2(p.x + S(18), p.y + S(16)), light, true, word);
    dl->AddText(head_, S(17), ImVec2(p.x + x0, p.y + title_y), kText, Elide(head_, S(17), title, text_w).c_str());
    const float bx = badge_below ? p.x + x0 : p.x + x0 + tw + S(10);
    const float by = badge_below ? p.y + title_y + S(27) : p.y + title_y + S(2);
    dl->AddRect(ImVec2(bx, by), ImVec2(bx + badge_w, by + S(18)), Rgb(0x8A6D1E), S(3));
    dl->AddText(bold_, S(10.5f), ImVec2(bx + S(8), by + S(2)), Rgb(0xE8C766), "REQUIRED");
    dl->AddText(body_, S(13), ImVec2(p.x + x0, p.y + status_y), code_ready ? kMuted : kText, status.c_str(), nullptr,
                text_w);
    ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + S(10)));
    ImGui::Dummy(ImVec2(w, 0));
  }
  ImGui::Dummy(ImVec2(0, S(4)));
  Paragraph("You can also drop files, folders or a whole drive on this window. DLC goes on Optional content.",
            kDim);
}
// The Title Update row's help (a Discord thread): the file,
// its size and version, and where Xenia and a console keep it. A scan of either folder, at any depth, finds it: the
// package file by its header, Xenia's unpacked copy by its default.xexp beside media.zip.
void SetupApp::ShowUpdateHelp() {
  modal_ = {};
  modal_.kind = Modal::Kind::kError;
  modal_.info = true;
  modal_.title = "Where is the Title Update?";
  // (the European disc's final update gives the same game, measured on an owner's file)
  modal_.text = "FM4ever needs Forza Motorsport 4's Title Update 0.0.4.8: the file tu00000008_00000000, about 8.2 MB "
                "(8,245,248 bytes). It is the US disc's update, and every disc takes it. The European / Australian "
                "disc's own final update works too: the file tu00000009_00000000, also about 8.2 MB. Older European "
                "updates and the Japanese disc's own update don't.";
  modal_.details = {
      {"Xenia", "its content folder (beside xenia_canary.exe, or Documents\\Xenia\\content), under "
                "0000000000000000\\4D530910\\000B0000\\. Xenia may keep it as a folder of that name."},
      {"360 drive", "Content\\0000000000000000\\4D530910\\000B0000\\ on a USB drive or the console's hard drive"},
  };
  modal_.text2 = "Pick the folder it is in, or any folder above it, with the Folder button. Setup looks through it and finds "
                 "the update. Usually it is in one of these places:";
}

void SetupApp::LoadProfile() {
  // fm4.toml next to the game, then the player's fm4.user.toml (it wins), as FM4ever.exe loads them.
  const fs::path base = layout_.exe_dir / "fm4.toml";
  profile_ = {};
  profile_.xuid = ReadPlayProfile(user_config_);
  if (!profile_.xuid) profile_.xuid = ReadPlayProfile(base);
  profile_.gamertag = ReadPlayGamertag(user_config_);
  if (profile_.gamertag.empty()) profile_.gamertag = ReadPlayGamertag(base);
  char def[17];
  std::snprintf(def, sizeof(def), "%016llX", static_cast<unsigned long long>(kDefaultXuid));
  std::error_code ec;
  profile_.default_has_saves = fs::exists(layout_.paths.user / def / "4D530910" / "00000001", ec);
  std::memset(name_buf_, 0, sizeof(name_buf_));
  if (profile_.gamertag != "User") {
    std::strncpy(name_buf_, profile_.gamertag.c_str(), sizeof(name_buf_) - 1);
  }
  // The game's language, read back the same way.
  game_language_ = ReadGameLanguage(base, user_config_);
  // The player's music folder, and its songs counted.
  music_folder_ = ReadMusicFolder(base, user_config_);
  StartMusicCount();
}

// Setup never leaves the game on the SDK's default "User".
bool SetupApp::ProfileOk() const {
  return profile_.xuid != 0 && ValidGamertag(profile_.gamertag, nullptr);
}

bool SetupApp::CommitProfile(std::string* error) {
  const std::string name = name_buf_;
  if (!ValidGamertag(name, error)) return false;
  // The id is made once and never replaced, so the saves stay with the profile: an existing one is
  // kept; a career already under the default id keeps that id; otherwise a new one.
  uint64_t xuid = profile_.xuid;
  if (!xuid) xuid = profile_.default_has_saves ? kDefaultXuid : NewXuid();
  if (xuid == profile_.xuid && name == profile_.gamertag) return true;
  if (!SetPlayProfile(user_config_, xuid, name, error)) return false;
  RequireProfile();
  profile_later_ = false;
  SaveSetupPrefs();
  LoadProfile();
  return true;
}

void SetupApp::SaveSetupPrefs() {
  if (options_.no_writes) return;
  SetupNotes notes;
  notes.large_text = large_text_;
  notes.profile_later = profile_later_;
  notes.update_check = update_pref_;
  notes.update_dismissed = update_dismissed_;
  notes.homespace_off = homespace_off_;
  if (!SaveSetupNotes(layout_.paths.user, notes)) SDL_Log("%s couldn't be written", kSetupNotesFile);
}

// ---------------------------------------------------------------------------------- update checker

// Its result is read at drawing
// time and logged once.
void SetupApp::StartUpdateCheck() {
  if (update_ || options_.no_writes || options_.no_update_check || !HttpsAvailable()) return;
  auto shared = std::make_shared<UpdateShared>();
  update_ = shared;
  bool use_fake = false, made_up = false;
  std::string fake;
#if FM4EVER_DEV_TOOLS
  // Development build only: FM4SETUP_FAKE_RELEASE holds a made-up /releases/latest reply (JSON text, or
  // the path of a file with it), used instead of the request, to see the notice without a release.
  if (const char* f = SDL_getenv("FM4SETUP_FAKE_RELEASE"); f && *f) {
    use_fake = made_up = true;
    if (*f == '{') {
      fake = f;
    } else {
      std::ifstream in(PathFromUtf8(f), std::ios::binary);
      fake.assign(std::istreambuf_iterator<char>(in), {});
    }
    SDL_Log("update check: a made-up reply (FM4SETUP_FAKE_RELEASE), no request");
  }
#endif
#if defined(FM4EVER_UPDATE_TEST) && FM4EVER_UPDATE_TEST
  // The test build never asks anyone: its folder has the reply.
  if (!UpdateTestLatestReply(fake)) fake = "{}";
  use_fake = true;
#endif
  if (!use_fake) SDL_Log("update check: asking %s", FM4EVER_RELEASES_API);
  // Newer than the game in the folder: a setup copied in alone is newer than the game it updates.
  std::thread([shared, use_fake, made_up, fake = std::move(fake), user = layout_.paths.user, cache = game_cache_, dir = layout_.exe_dir, said = options_.game_code_for] {
    const std::string installed = GameInFolderOnce(*cache, dir, said).version;
    UpdateCheckResult r =
        use_fake ? EvaluateLatestRelease(fake, installed, FM4EVER_RELEASES_PAGE)
                 : CheckForUpdate(FM4EVER_RELEASES_API, FM4EVER_RELEASES_PAGE, installed, kUpdateTimeoutMs);
    // Kept for the game's notice (fm4setup/update_record.h); a made-up reply is not.
    if (r.kind != UpdateCheckResult::Kind::kNoAnswer && !made_up) SaveUpdateRecord(user, {r.latest, SecondsNow()});
    std::lock_guard<std::mutex> lock(shared->mu);
    shared->result = std::move(r);
    shared->done = true;
  }).detach();
}

void SetupApp::SetUpdateCheck(bool on) {
  update_pref_ = on ? UpdatePref::kOn : UpdatePref::kOff;
  SaveSetupPrefs();
  if (on) StartUpdateCheck();
}

UpdateCheckResult SetupApp::UpdateResult() {
  if (!update_ || (update_pref_ != UpdatePref::kOn && !update_manual_)) return {};
  std::lock_guard<std::mutex> lock(update_->mu);
  if (!update_->done) return {};
  const UpdateCheckResult r = update_->result;
  if (!update_logged_ && !options_.no_writes) {
    // Silent for the player whatever happened; one line in the log.
    update_logged_ = true;
    if (r.kind == UpdateCheckResult::Kind::kNoAnswer) {
      SDL_Log("update check: no answer (%s)", r.why.c_str());
    } else {
      SDL_Log("update check: the newest release is %s, this is %s%s", r.latest.c_str(), InstalledVersion().c_str(),
              r.kind == UpdateCheckResult::Kind::kNewer ? " (newer: the notice shows)" : " (up to date)");
    }
  }
  return r;
}

void SetupApp::OpenReleasePage(const std::string& url) {
  if (url.rfind("https://", 0) != 0) return;
  if (!SDL_OpenURL(url.c_str())) SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "opening %s: %s", url.c_str(), SDL_GetError());
}

bool SetupApp::UpdateNoticeShown(UpdateCheckResult* result) {
  const UpdateCheckResult r = UpdateResult();
  if (r.kind != UpdateCheckResult::Kind::kNewer || r.latest == update_dismissed_) return false;
  if (result) *result = r;
  return true;
}

// The card's two lines (the word wrap breaks at a full stop, which split "v0.4.10" in the narrow card), and on Linux
// how to update (no Update now there).
std::string SetupApp::UpdateNoticeSub(const UpdateCheckResult& r) {
  std::string sub = "FM4ever v" + r.latest + " is out.\nYou have v" + InstalledVersion() + ".";
  if (*kUpdateHowText && !UpdateOffered(r)) sub += std::string("\n") + kUpdateHowText;
  return sub;
}

// The sidebar's card, above PLAY: "Update Available!", "FM4ever v0.4.11 is out. You have v0.4.10.", the release
// page's button, and a cross that hides it until a newer version (the player's everything-quiet stance).
float SetupApp::UpdateNoticeHeight(float w, const UpdateCheckResult& r) {
  const float inner = w - 2 * S(12);
  const std::string title = "Update Available!";
  // two lines: the word wrap breaks at a full stop, which split "v0.4.10" in the narrow card
  const std::string sub = UpdateNoticeSub(r);
  // the second button when setup can update by itself
  const float both = UpdateOffered(r) ? (S(15) + 2 * S(5)) + S(6) : 0.0f;
  return S(10) + WrappedHeight(bold_, S(14), title, inner - S(22)) + S(2) + WrappedHeight(body_, S(12), sub, inner) +
         S(8) + (S(15) + 2 * S(5)) + both + S(12);
}

void SetupApp::UpdateNotice(ImVec2 at, float w, const UpdateCheckResult& r) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float h = UpdateNoticeHeight(w, r);
  const float inner = w - 2 * S(12);
  dl->AddRectFilled(at, ImVec2(at.x + w, at.y + h), kSelected, S(8));
  dl->AddRect(at, ImVec2(at.x + w, at.y + h), kGreen, S(8), 0, S(1.5f));
  const std::string title = "Update Available!";
  // two lines: the word wrap breaks at a full stop, which split "v0.4.10" in the narrow card
  const std::string sub = UpdateNoticeSub(r);
  float y = at.y + S(10);
  dl->AddText(bold_, S(14), ImVec2(at.x + S(12), y), kText, title.c_str(), nullptr, inner - S(22));
  y += WrappedHeight(bold_, S(14), title, inner - S(22)) + S(2);
  dl->AddText(body_, S(12), ImVec2(at.x + S(12), y), kMuted, sub.c_str(), nullptr, inner);
  y += WrappedHeight(body_, S(12), sub, inner) + S(8);
  ImGui::SetCursorScreenPos(ImVec2(at.x + S(12), y));
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(S(10), S(5)));
  if (UpdateOffered(r)) {
    // Update now first, the page as the second choice (the player's 01A).
    if (Button("Update now##update_card", true, UpdateIdle(), inner)) RequestUpdate(r);
    ImGui::SetCursorScreenPos(ImVec2(at.x + S(12), y + S(15) + 2 * S(5) + S(6)));
  }
  if (Button("Download page##update", false, true, inner)) OpenReleasePage(r.page);
  ImGui::PopStyleVar();
  // The cross: hides this version's notice for good (kept in fm4_setup.txt).
  const ImVec2 c(at.x + w - S(16), at.y + S(16));
  ImGui::SetCursorScreenPos(ImVec2(c.x - S(10), c.y - S(10)));
  const bool hide = ImGui::InvisibleButton("##hide_update", ImVec2(S(20), S(20)));
  const bool hovered = ImGui::IsItemHovered();
  const ImU32 col = hovered ? kText : kMuted;
  dl->AddLine(ImVec2(c.x - S(4.5f), c.y - S(4.5f)), ImVec2(c.x + S(4.5f), c.y + S(4.5f)), col, S(1.6f));
  dl->AddLine(ImVec2(c.x + S(4.5f), c.y - S(4.5f)), ImVec2(c.x - S(4.5f), c.y + S(4.5f)), col, S(1.6f));
  if (hovered) ImGui::SetTooltip("Hide until the next version");
  if (hide) HideUpdateNotice(r.latest);
}

void SetupApp::HideUpdateNotice(const std::string& version) {
  update_dismissed_ = version;
  SaveSetupPrefs();
}

// The same notice in a window too short for the sidebar's card: one line over the pages, the button
// and the cross at its right (under the text when narrow).
void SetupApp::UpdateNoticeBanner(const UpdateCheckResult& r) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float pad_x = S(34), pad_y = S(10);
  const bool offer = UpdateOffered(r);  // Update now as well (the player's 01A)
  std::string text = offer ? "FM4ever " + r.latest + " is out. You have " + InstalledVersion() + "."
                           : "Update Available! FM4ever v" + r.latest + " is out. You have v" + InstalledVersion() + ".";
  if (*kUpdateHowText && !offer) text += std::string(" ") + kUpdateHowText;  // Linux
  const char* label = "Download page##update_banner";
  const ImVec2 pad(S(12), S(5));
  const float page_w = bold_->CalcTextSizeA(S(15), FLT_MAX, 0, "Download page").x + 2 * pad.x + S(4);
  const float now_w = offer ? bold_->CalcTextSizeA(S(15), FLT_MAX, 0, "Update now").x + 2 * pad.x + S(4) : 0.0f;
  const float btn_w = page_w + (offer ? now_w + S(8) : 0.0f);
  const float btn_h = S(15) + 2 * pad.y;
  const float cross_w = S(24);
  const float inner = w - 2 * pad_x;
  const bool beside = inner - btn_w - S(8) - cross_w - S(20) >= S(260);
  const float text_w = beside ? inner - btn_w - S(8) - cross_w - S(20) : inner - cross_w - S(8);
  const float text_h = WrappedHeight(bold_, S(14), text, text_w);
  const float h = 2 * pad_y + (beside ? std::max(text_h, btn_h) : text_h + S(8) + btn_h);
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kPanel);
  dl->AddRectFilled(p, ImVec2(p.x + S(4), p.y + h), kGreen);
  dl->AddLine(ImVec2(p.x, p.y + h - 1), ImVec2(p.x + w, p.y + h - 1), kLine);
  const float ty = p.y + pad_y + (beside ? std::max(0.0f, (btn_h - text_h) / 2) : 0.0f);
  dl->AddText(bold_, S(14), ImVec2(p.x + pad_x, ty), kText, text.c_str(), nullptr, text_w);
  const ImVec2 bp = beside ? ImVec2(p.x + w - pad_x - cross_w - S(8) - btn_w, p.y + (h - btn_h) / 2)
                           : ImVec2(p.x + pad_x, p.y + pad_y + text_h + S(8));
  ImGui::SetCursorScreenPos(bp);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, pad);
  if (offer) {
    if (Button("Update now##update_banner", true, UpdateIdle(), now_w)) RequestUpdate(r);
    ImGui::SetCursorScreenPos(ImVec2(bp.x + now_w + S(8), bp.y));
  }
  if (Button(label, false, true, page_w)) OpenReleasePage(r.page);
  ImGui::PopStyleVar();
  const ImVec2 c(p.x + w - pad_x - cross_w / 2, beside ? p.y + h / 2 : p.y + pad_y + S(9));
  ImGui::SetCursorScreenPos(ImVec2(c.x - cross_w / 2, c.y - cross_w / 2));
  const bool hide = ImGui::InvisibleButton("##hide_update_banner", ImVec2(cross_w, cross_w));
  const bool hovered = ImGui::IsItemHovered();
  const ImU32 col = hovered ? kText : kMuted;
  dl->AddLine(ImVec2(c.x - S(4.5f), c.y - S(4.5f)), ImVec2(c.x + S(4.5f), c.y + S(4.5f)), col, S(1.6f));
  dl->AddLine(ImVec2(c.x + S(4.5f), c.y - S(4.5f)), ImVec2(c.x - S(4.5f), c.y + S(4.5f)), col, S(1.6f));
  if (hovered) ImGui::SetTooltip("Hide until the next version");
  ImGui::SetCursorScreenPos(p);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
  ImGui::Dummy(ImVec2(w, h));
  ImGui::PopStyleVar();
  if (hide) HideUpdateNotice(r.latest);
}

// The game code still to be built (a new FM4ever over an old install, or a
// build that was stopped or failed): the game won't start until it is, so a
// banner over every other page leads to Required game files, whose Install
// button builds it. Not while setup is busy, nor on that page itself.
bool SetupApp::GameCodeBannerShown() {
  if (job_ != Job::kNone || uninstalled_ || page_ == Page::kGame || page_ == Page::kUninstall) return false;
  if (shots_) return shot_code_needed_;
  return GameCodeNeeded();
}

// Text left, the button right (under the text when narrow), as the update notice's banner.
void SetupApp::GameCodeBanner() {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float pad_x = S(34), pad_y = S(10);
  const char* text = "FM4's game code needs recompiling for this PC before you can play.";
  const char* label = "Go to Required game files";
  const ImVec2 pad(S(12), S(5));
  const float btn_w = bold_->CalcTextSizeA(S(15), FLT_MAX, 0, label).x + 2 * pad.x + S(4);
  const float btn_h = S(15) + 2 * pad.y;
  const float inner = w - 2 * pad_x;
  const bool beside = inner - btn_w - S(20) >= S(260);
  const float text_w = beside ? inner - btn_w - S(20) : inner;
  const float text_h = WrappedHeight(bold_, S(14), text, text_w);
  const float h = 2 * pad_y + (beside ? std::max(text_h, btn_h) : text_h + S(8) + btn_h);
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kPanel);
  dl->AddRectFilled(p, ImVec2(p.x + S(4), p.y + h), kYellow);
  dl->AddLine(ImVec2(p.x, p.y + h - 1), ImVec2(p.x + w, p.y + h - 1), kLine);
  const float ty = p.y + pad_y + (beside ? std::max(0.0f, (btn_h - text_h) / 2) : 0.0f);
  dl->AddText(bold_, S(14), ImVec2(p.x + pad_x, ty), kText, text, nullptr, text_w);
  const ImVec2 bp = beside ? ImVec2(p.x + w - pad_x - btn_w, p.y + (h - btn_h) / 2)
                           : ImVec2(p.x + pad_x, p.y + pad_y + text_h + S(8));
  ImGui::SetCursorScreenPos(bp);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, pad);
  const bool go = Button("Go to Required game files##code_banner", true, true, btn_w);
  ImGui::PopStyleVar();
  ImGui::SetCursorScreenPos(p);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
  ImGui::Dummy(ImVec2(w, h));
  ImGui::PopStyleVar();
  if (go) page_ = Page::kGame;
}

// FM4ever's own files of mixed versions (the game sent them to setup, and setup said
// nothing needed doing).
bool SetupApp::VersionMixText(std::string* title, std::string* text, bool* release_page) {
  VersionMix mix;
  GameCodeFacts f;
  std::string game, kit;
  bool checked;
  {
    std::lock_guard<std::mutex> lock(mu_);
    mix = version_mix_;
    f = code_facts_;
    game = game_.version;
    kit = kit_version_;
    checked = code_checked_;
  }
  if (!checked) return false;
#ifdef _WIN32
  const char* unzip = "Unzip";
#else
  const char* unzip = "Unpack";
#endif
  const std::string setup = FM4EVER_VERSION_STRING;
  *release_page = true;
  switch (mix) {
    case VersionMix::kGameOlder:
      *title = "Update FM4ever";
      // In-app updates where setup can download (Windows): Check for updates; elsewhere the download page.
      *release_page = !InAppUpdateAvailable();
      *text = "The game here is FM4ever " + game + " and this setup is " + setup + ". " +
              (*release_page ? std::string(unzip) + " the FM4ever " + setup + " download into this folder."
                             : "Update FM4ever to " + setup + ", or unzip the " + setup + " download into this folder.");
      return true;
    case VersionMix::kGameNewer:
      *title = "Setup is older than the game";
      *text = "The game here is FM4ever " + game + " and this setup is " + setup + ". " + unzip + " the FM4ever " + game +
              " download into this folder again.";
      return true;
    case VersionMix::kKitOther:
      *title = "FM4ever's files are from two versions";
      *text = "Some of FM4ever's files here are from version " + kit + " and the game is " + game + ". " + unzip +
              " the FM4ever " + game + " download into this folder again.";
      return true;
    case VersionMix::kNone: break;
  }
  if (!f.game_accepts && !f.kit_ok) {
    *title = "FM4ever's files are incomplete";
    *text = std::string("Some of FM4ever's files are missing. ") + unzip + " the FM4ever download into this folder again.";
    return true;
  }
  return false;
}

bool SetupApp::VersionBannerShown() {
  if (shots_ || job_ != Job::kNone || uninstalled_ || page_ == Page::kUninstall || update_screen_ != UpdateScreen::kNone) return false;
  std::string title, text;
  bool page = false;
  return VersionMixText(&title, &text, &page);
}

// Text left, the button right (under the text when narrow), as the game code's banner.
void SetupApp::VersionBanner() {
  std::string title, text;
  bool release_page = false;
  if (!VersionMixText(&title, &text, &release_page)) return;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float pad_x = S(34), pad_y = S(10);
  const char* label = release_page ? "Download page" : "Check for updates";
  const ImVec2 pad(S(12), S(5));
  const float btn_w = bold_->CalcTextSizeA(S(15), FLT_MAX, 0, label).x + 2 * pad.x + S(4);
  const float btn_h = S(15) + 2 * pad.y;
  const float inner = w - 2 * pad_x;
  const bool beside = inner - btn_w - S(20) >= S(260);
  const float text_w = beside ? inner - btn_w - S(20) : inner;
  const float text_h = WrappedHeight(bold_, S(14), text, text_w);
  const float h = 2 * pad_y + (beside ? std::max(text_h, btn_h) : text_h + S(8) + btn_h);
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kPanel);
  dl->AddRectFilled(p, ImVec2(p.x + S(4), p.y + h), kYellow);
  dl->AddLine(ImVec2(p.x, p.y + h - 1), ImVec2(p.x + w, p.y + h - 1), kLine);
  const float ty = p.y + pad_y + (beside ? std::max(0.0f, (btn_h - text_h) / 2) : 0.0f);
  dl->AddText(bold_, S(14), ImVec2(p.x + pad_x, ty), kText, text.c_str(), nullptr, text_w);
  const ImVec2 bp = beside ? ImVec2(p.x + w - pad_x - btn_w, p.y + (h - btn_h) / 2)
                           : ImVec2(p.x + pad_x, p.y + pad_y + text_h + S(8));
  ImGui::SetCursorScreenPos(bp);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, pad);
  const bool go = Button((std::string(label) + "##version_banner").c_str(), true, release_page || UpdateIdle(), btn_w);
  ImGui::PopStyleVar();
  ImGui::SetCursorScreenPos(p);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
  ImGui::Dummy(ImVec2(w, h));
  ImGui::PopStyleVar();
  if (go && release_page) {
    OpenReleasePage(FM4EVER_RELEASES_PAGE);
  } else if (go) {
    // App options shows the check's answer, with Update now when there is a newer FM4ever than the game.
    page_ = Page::kOptions;
    update_.reset();
    update_logged_ = false;
    update_manual_ = true;
    StartUpdateCheck();
  }
}

// FM4ever's "Open setup": the game refused its game code and the player pressed the button, so setup does what
// lets the game start, by the game's own rule (fm4setup/game_version.h, NextForGameCode), or says why it can't. Never
// a page with nothing to do.
void SetupApp::ActOnGameStart() {
  game_sent_done_ = true;
  GameCodeFacts f;
  {
    std::lock_guard<std::mutex> lock(mu_);
    f = code_facts_;
    f.made_since = code_made_;  // the game's load report is about the files this run's build replaced
    f.game_files_in = true;
    for (const char* id : {"fm4.disc1", "fm4.tu8"}) {
      if (std::string_view(id) == "fm4.tu8" && !state_.NeedsUpdate()) continue;
      const SourceState* s = state_.Find(id);
      f.game_files_in = f.game_files_in && s && s->light == Light::kInstalled;
    }
  }
  f.load_failed = options_.game_code_load;
  const GameCodeNext next = NextForGameCode(f);
  static const char* const kNames[] = {"nothing to do: the game starts", "the game code to make", "the game files first",
                                       "FM4ever's own files", "the stamp couldn't be saved"};
  SDL_Log("game code: started by the game (version %s%s%s): %s", options_.game_code_for.c_str(),
          options_.game_code_load ? ", its game code wouldn't load" : "",
          options_.game_code_load && f.made_since ? ", made again since" : "", kNames[int(next)]);
  std::string title, text;
  bool release_page = false;
  switch (next) {
    case GameCodeNext::kMake:
      page_ = Page::kGame;
      if (!GameRunning()) StartInstall(Scope::kGame);  // the game's button was the go-ahead
      break;
    case GameCodeNext::kGameFiles:
      page_ = Page::kGame;  // the page says what to add; Install then makes the game code too
      break;
    case GameCodeNext::kProgramFiles:
      modal_ = {};
      modal_.kind = Modal::Kind::kUpdateRefused;
      if (!VersionMixText(&title, &text, &release_page)) {
        title = "FM4ever's files don't fit together";
#ifdef _WIN32
        text = "Some of FM4ever's files here are from another build. Unzip the FM4ever download into this folder again.";
#else
        text = "Some of FM4ever's files here are from another build. Unpack the FM4ever download into this folder again.";
#endif
        release_page = true;
      }
      modal_.title = title;
      modal_.text = text;
      modal_.release_page = release_page;
      break;
    case GameCodeNext::kStampFailed:
      modal_ = {};
      modal_.kind = Modal::Kind::kError;
      modal_.title = "The game code couldn't be finished";
      modal_.text = "Setup couldn't save a file in FM4ever's folder. Check that the folder can be written to, then open setup again.";
      break;
    case GameCodeNext::kNothing:
      modal_ = {};
      modal_.kind = Modal::Kind::kError;
      modal_.good = true;
      modal_.title = "Ready to play";
      modal_.text = "The game code is right for this version now. Start FM4ever again.";
      break;
  }
}

// The first-run question: a slim banner over every page until answered, never a dialog in the way.
// Text left, the two answers right (below it when the window is narrow).
void SetupApp::UpdateQuestion() {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float pad_x = S(34), pad_y = S(14);
  const char* yes = "Yes, check";
  const char* no = "No, thanks";
  auto btn_w = [&](const char* label) {
    return bold_->CalcTextSizeA(S(15), FLT_MAX, 0, label).x + ImGui::GetStyle().FramePadding.x * 2 + S(4);
  };
  const float yes_w = btn_w(yes), no_w = btn_w(no), gap = S(10);
  const float btns_w = yes_w + gap + no_w;
  const float btn_h = S(15) + ImGui::GetStyle().FramePadding.y * 2;
  const float inner = w - 2 * pad_x;
  const bool beside = inner - btns_w - S(28) >= S(420);
  const float text_w = beside ? inner - btns_w - S(28) : inner;
  const float title_h = WrappedHeight(bold_, S(15), kUpdateAskTitle, text_w);
  const float body_h = WrappedHeight(body_, S(13.5f), UpdateAskText(), text_w);
  const float text_h = title_h + S(4) + body_h;
  const float h = 2 * pad_y + (beside ? std::max(text_h, btn_h) : text_h + S(12) + btn_h);
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kPanel);
  dl->AddRectFilled(p, ImVec2(p.x + S(4), p.y + h), kAccent);
  dl->AddLine(ImVec2(p.x, p.y + h - 1), ImVec2(p.x + w, p.y + h - 1), kLine);
  const float ty = p.y + pad_y + (beside ? std::max(0.0f, (btn_h - text_h) / 2) : 0.0f);
  dl->AddText(bold_, S(15), ImVec2(p.x + pad_x, ty), kText, kUpdateAskTitle, nullptr, text_w);
  dl->AddText(body_, S(13.5f), ImVec2(p.x + pad_x, ty + title_h + S(4)), kMuted, UpdateAskText(), nullptr, text_w);
  const ImVec2 bp = beside ? ImVec2(p.x + w - pad_x - btns_w, p.y + (h - btn_h) / 2)
                           : ImVec2(p.x + pad_x, p.y + pad_y + text_h + S(12));
  int answer = -1;
  ImGui::SetCursorScreenPos(bp);
  if (Button(yes, false, true, yes_w)) answer = 1;
  ImGui::SetCursorScreenPos(ImVec2(bp.x + yes_w + gap, bp.y));
  if (Button(no, false, true, no_w)) answer = 0;
  ImGui::SetCursorScreenPos(p);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
  ImGui::Dummy(ImVec2(w, h));
  ImGui::PopStyleVar();
  if (answer >= 0) SetUpdateCheck(answer == 1);
}

// App options' NEW VERSIONS section: the same choice any time, and what this start's check found.
void SetupApp::UpdateSetting() {
  ImGui::PushFont(head_, 16.0f);
  ImGui::TextUnformatted("CHECK FOR NEW VERSIONS");
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, S(2)));
  Paragraph(UpdateSettingText(), kMuted);
  ImGui::Dummy(ImVec2(0, S(4)));
  const bool on = update_pref_ == UpdatePref::kOn;
  const char* off_label = "Don't check";
  const char* on_label = "Check when Setup or the game starts";
  if (Button(off_label, !on)) SetUpdateCheck(false);
  // Side by side when both fit, else one under the other.
  ImGui::PushFont(bold_, 15.0f);
  const float on_w = ImGui::CalcTextSize(on_label).x + ImGui::GetStyle().FramePadding.x * 2;
  ImGui::PopFont();
  if (ImGui::GetContentRegionAvail().x - ImGui::GetItemRectSize().x - ImGui::GetStyle().ItemSpacing.x >= on_w) {
    ImGui::SameLine();
  }
  if (Button(on_label, on)) SetUpdateCheck(true);
  // Asks once now, whatever the setting. Nothing before the click.
  bool checking = false, answered = false;
  if (update_) {
    std::lock_guard<std::mutex> lock(update_->mu);
    checking = !update_->done;
    answered = update_->done;
  }
  ImGui::PushFont(bold_, 15.0f);
  const float now_w = ImGui::CalcTextSize("Check now").x + ImGui::GetStyle().FramePadding.x * 2;
  ImGui::PopFont();
  // After a button the cursor is on the next line: the room to the right of that button.
  if (ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x - ImGui::GetItemRectMax().x >= now_w + S(20)) ImGui::SameLine(0, S(20));
  if (Button("Check now", false, !checking && UpdateIdle())) {
    update_.reset();
    update_logged_ = false;
    update_manual_ = true;
    StartUpdateCheck();
  }
  const UpdateCheckResult r = UpdateResult();
  if (r.kind == UpdateCheckResult::Kind::kNewer) {
    ImGui::Dummy(ImVec2(0, S(4)));
    if (UpdateOffered(r)) {
      Paragraph("FM4ever " + r.latest + " is out. You have " + InstalledVersion() + ".", kText);
      if (Button("Update now##options", true, UpdateIdle())) RequestUpdate(r);
      ImGui::SameLine();
    } else {
      Paragraph("Update Available! FM4ever v" + r.latest + " is out. You have v" + InstalledVersion() + ".", kText);
      if (*kUpdateHowText) Paragraph(kUpdateHowText, kMuted);  // Linux
    }
    if (Button("Download page", false)) OpenReleasePage(r.page);
  } else if (r.kind == UpdateCheckResult::Kind::kUpToDate) {
    ImGui::Dummy(ImVec2(0, S(4)));
    Paragraph("You have the newest version.", kDim);
  } else if (checking && update_manual_) {
    ImGui::Dummy(ImVec2(0, S(4)));
    Paragraph("Checking GitHub\xE2\x80\xA6", kDim);
  } else if (answered && update_manual_) {
    ImGui::Dummy(ImVec2(0, S(4)));
    Paragraph("Setup got no answer: this PC may be offline, or GitHub didn't reply.", kDim);
  }
}

void SetupApp::RequireProfile() {
  if (options_.no_writes) return;
  std::string error;
  SetUserSetting(user_config_, kRequireProfileKey, "true", &error);
}

// The profiles with a career in this install, and the one in fm4.user.toml (8E).
std::vector<std::pair<uint64_t, std::string>> SetupApp::KnownProfiles() const {
  std::vector<std::pair<uint64_t, std::string>> out = SavedProfiles(layout_);
  const uint64_t current = profile_.xuid ? profile_.xuid : (profile_.default_has_saves ? kDefaultXuid : 0);
  for (auto& [x, tag] : out) {
    if (x == current && !profile_.gamertag.empty()) tag = profile_.gamertag;
  }
  if (current && std::none_of(out.begin(), out.end(), [&](const auto& p) { return p.first == current; })) {
    out.emplace_back(current, profile_.gamertag);
  }
  return out;
}

void SetupApp::PageProfile() {
  Heading("USER PROFILE");
  ImGui::Dummy(ImVec2(0, S(4)));
  const auto profiles = KnownProfiles();
  ImDrawList* dl = ImGui::GetWindowDrawList();

  // The name field (a new profile, or the playing one's rename), with its check.
  auto name_field = [&]() {
    ImGui::PushFont(head_, 16.0f);
    ImGui::TextUnformatted(profiles.empty() ? "PROFILE NAME" : "NAME OF THE PROFILE THAT PLAYS");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, S(2)));
    std::string why;
    const std::string name = name_buf_;
    const bool valid = ValidGamertag(name, &why);
    ImGui::PushFont(body_, 17.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, name.empty() ? kLine2 : valid ? kGreen : kRed);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(S(12), S(9)));
    ImGui::SetNextItemWidth(std::min(S(440), ImGui::GetContentRegionAvail().x));
    // At most 15 characters: the buffer holds 15 and its terminator.
    ImGui::InputTextWithHint("##gamertag", "your gamertag", name_buf_, sizeof(name_buf_));
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, S(2)));
    if (name.empty()) {
      Paragraph("Enter a profile name.", kMuted);
    } else {
      // The icon is drawn (the text fonts have no check / cross marks).
      const ImVec2 at = ImGui::GetCursorScreenPos();
      DrawGlyphCircle(dl, ImVec2(at.x + S(9), at.y + S(11)), S(9), valid ? kGreen : kRed,
                      valid ? Glyph::kCheck : Glyph::kCross, true);
      ImGui::SetCursorScreenPos(ImVec2(at.x + S(26), at.y));
      Paragraph(valid ? std::string("A valid name.") + (profiles.empty() ? "" : " Renaming keeps your saves.")
                      : why,
                valid ? kGreen : kRed);
    }
    Paragraph("Up to 15 letters, numbers and spaces, starting with a letter.", kMuted);
  };

  if (!profiles.empty()) {
    // 8C / 8E: the profiles here, who plays, and the playing one's name.
    Paragraph(profiles.size() > 1 ? "Pick who plays. Other profiles are kept."
                                  : "Your saves are kept under this profile.",
              kMuted);
    ImGui::Dummy(ImVec2(0, S(6)));
    const uint64_t current = profile_.xuid ? profile_.xuid : (profile_.default_has_saves ? kDefaultXuid : 0);
    const float w = ImGui::GetContentRegionAvail().x;
    int i = 0;
    for (const auto& [x, tag] : profiles) {
      const ImVec2 p = ImGui::GetCursorScreenPos();
      const float h = S(46);
      const bool plays = x == current;
      dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), plays ? kSelected : (i % 2 ? kRowAlt : kRow));
      if (plays) dl->AddRectFilled(p, ImVec2(p.x + S(3), p.y + h), kAccent);
      const ImVec2 c(p.x + S(24), p.y + h / 2);
      dl->AddCircle(c, S(10), plays ? kAccent : kMuted, 24, S(2));
      if (plays) dl->AddCircleFilled(c, S(5.5f), kAccent);
      char id[17];
      std::snprintf(id, sizeof(id), "%016llX", static_cast<unsigned long long>(x));
      std::error_code ec;
      const bool saves = fs::exists(layout_.paths.user / id / "4D530910" / "00000001", ec);
      // The profile id only tells two profiles of the same name apart.
      const bool same_name = std::count_if(profiles.begin(), profiles.end(), [&](const auto& q) { return q.second == tag; }) > 1;
      const float btn_w = plays ? 0 : S(150) + S(20);
      const float text_w = w - btn_w - S(12) - S(48);
      std::string sub = plays ? (saves ? "plays \xC2\xB7 a career" : "plays \xC2\xB7 no saves yet") : (saves ? "a career" : "no saves yet");
      if (same_name) sub += std::string(" \xC2\xB7 profile id ") + id;
      dl->AddText(bold_, S(14.5f), ImVec2(p.x + S(48), p.y + S(6)), kText,
                  Elide(bold_, S(14.5f), tag.empty() ? "(no name yet)" : tag, text_w).c_str());
      dl->AddText(body_, S(12), ImVec2(p.x + S(48), p.y + S(25)), kMuted, Elide(body_, S(12), sub, text_w).c_str());
      if (!plays) {
        ImGui::SetCursorScreenPos(ImVec2(p.x + w - S(170), p.y + S(6)));
        ImGui::PushID(i);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(S(10), S(5)));
        if (Button("Play as this", false, ValidGamertag(tag, nullptr) && !GameRunning(), S(150))) {
          std::string error;
          if (SetPlayProfile(user_config_, x, tag, &error)) {
            RequireProfile();
            LoadProfile();
          }
        }
        ImGui::PopStyleVar();
        ImGui::PopID();
      }
      ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h));
      ImGui::Dummy(ImVec2(w, 0));
      ++i;
    }
    ImGui::Dummy(ImVec2(0, S(12)));
    name_field();
    ImGui::Dummy(ImVec2(0, S(6)));
    Paragraph("Renaming keeps a profile's saves. To bring in another Xbox 360 career, use Saves in the "
              "sidebar.",
              kDim);
    LanguageSection();
    return;
  }

  // 8D: no profile yet. Who plays: a new profile, a 360 career, or "later" (the game stays locked).
  Paragraph("Who plays: a new profile, or your Xbox 360 career. Required to play.", kMuted);
  ImGui::Dummy(ImVec2(0, S(6)));
  {
    // Three cards in a row, each as tall as its wrapped title and text; one under the other when a
    // card would be too narrow.
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float avail = ImGui::GetContentRegionAvail().x;
    const bool stacked = (avail - S(20)) / 3 < S(190);
    const float w = stacked ? avail : (avail - S(20)) / 3;
    struct Card {
      ProfileMode mode;
      const char* title;
      const char* text;
    } cards[] = {
        {ProfileMode::kNew, "START A NEW PROFILE", "Type your Xbox profile name (gamertag)."},
        {ProfileMode::k360, "CONTINUE MY 360 CAREER", "Use the profile and career of your Xbox 360 or Xenia save."},
        {ProfileMode::kLater, "IMPORT MY 360 SAVE LATER", "Finish setup now; the game stays locked until then."},
    };
    auto title_h = [&](const Card& c) { return WrappedHeight(head_, S(14), c.title, w - S(36) - S(10)); };
    auto card_h = [&](const Card& c) {
      return S(11) + title_h(c) + S(6) + WrappedHeight(body_, S(12), c.text, w - S(28)) + S(12);
    };
    float row_h = 0;
    for (const Card& c : cards) row_h = std::max(row_h, card_h(c));
    float y = p.y;
    for (int k = 0; k < 3; ++k) {
      const float h = stacked ? card_h(cards[k]) : row_h;
      const ImVec2 a = stacked ? ImVec2(p.x, y) : ImVec2(p.x + k * (w + S(10)), p.y);
      const bool on = profile_mode_ == cards[k].mode;
      ImGui::SetCursorScreenPos(a);
      ImGui::PushID(k);
      if (ImGui::InvisibleButton("##mode", ImVec2(w, h))) profile_mode_ = cards[k].mode;
      ImGui::PopID();
      dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), on ? kSelected : kPanel, S(8));
      dl->AddRect(a, ImVec2(a.x + w, a.y + h), on ? kAccent : kLine2, S(8), 0, S(2));
      const ImVec2 rc(a.x + S(20), a.y + S(20));
      dl->AddCircle(rc, S(8), on ? kAccent : kMuted, 24, S(2));
      if (on) dl->AddCircleFilled(rc, S(4.5f), kAccent);
      dl->AddText(head_, S(14), ImVec2(a.x + S(36), a.y + S(11)), kText, cards[k].title, nullptr, w - S(36) - S(10));
      dl->AddText(body_, S(12), ImVec2(a.x + S(14), a.y + S(11) + title_h(cards[k]) + S(6)), kMuted, cards[k].text,
                  nullptr, w - S(28));
      if (stacked) y += h + S(8);
    }
    ImGui::SetCursorScreenPos(ImVec2(p.x, (stacked ? y - S(8) : p.y + row_h) + S(14)));
    ImGui::Dummy(ImVec2(0, 0));
  }
  if (profile_mode_ == ProfileMode::kNew) {
    name_field();
  } else if (profile_mode_ == ProfileMode::kLater) {
    Paragraph("You can finish setup now. The game stays locked until you create a profile or import an Xbox 360 save.",
              kMuted);
  } else {
    // Continue a 360 career: pick the save here.
    const bool busy = job_ != Job::kNone;
    if (Button("Pick the save file\xE2\x80\xA6", false, !busy)) {
      SDL_ShowOpenFileDialog(FileDialogCallback, this, window_, nullptr, 0, nullptr, true);
    }
    ImGui::SameLine();
    if (Button("Pick a folder\xE2\x80\xA6", false, !busy)) SDL_ShowOpenFolderDialog(FileDialogCallback, this, window_, nullptr, true);
    {
      // The hint after the buttons, or under them when it doesn't fit.
      const char* hint = "on a 360 drive: Content\\<profile>\\4D530910\\00000001\\ForzaProfile; Xenia: its content folder";
      const float hint_w = ImGui::CalcTextSize(hint).x;
      ImGui::SameLine(0, S(14));
      if (ImGui::GetContentRegionAvail().x < hint_w) ImGui::NewLine();
      ImGui::AlignTextToFramePadding();
      ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
      ImGui::TextUnformatted(Elide(ImGui::GetFont(), ImGui::GetFontSize(), hint, ImGui::GetContentRegionAvail().x).c_str());
      ImGui::PopStyleColor();
    }
    ImGui::Dummy(ImVec2(0, S(8)));
    std::vector<FoundFile> saves;
    {
      std::lock_guard<std::mutex> lock(mu_);
      for (const FoundFile& f : scan_.files) {
        if (f.kind == FoundKind::kSave) saves.push_back(f);
      }
    }
    if (saves.empty()) {
      Paragraph("No save picked yet.", kDim);
    } else {
      if (save_pick_ >= int(saves.size())) save_pick_ = 0;
      const FoundFile& s = saves[size_t(save_pick_)];
      char id[17];
      std::snprintf(id, sizeof(id), "%016llX", static_cast<unsigned long long>(s.info.profile_id));
      std::error_code ec;
      std::vector<std::pair<std::string, std::string>> rows;
      if (!s.info.display_name.empty()) rows.push_back({"Gamertag", s.info.display_name.substr(0, 15)});
      rows.push_back({s.unpacked ? "Folder" : "File", FoundText(s.path, s.member)});
      for (const auto& [k, v] : rows) {
        ImGui::PushStyleColor(ImGuiCol_Text, kDim);
        ImGui::TextUnformatted(k.c_str());
        ImGui::PopStyleColor();
        ImGui::SameLine(S(130));
        // Values on one line; the file's path loses its middle when it is long (tooltip: all of it).
        PathText(PathFromUtf8(v), ImGui::GetContentRegionAvail().x, kText);
      }
      ImGui::Dummy(ImVec2(0, S(6)));
      Paragraph("Your career comes over as it is. You can rename the profile later.",
                kMuted);
      ImGui::Dummy(ImVec2(0, S(6)));
      const std::string tag = SaveNameField(s.info.display_name.substr(0, 15));
      if (saves.size() > 1) {
        if (Button("Another save found: next \xE2\x86\x92", false, true)) save_pick_ = (save_pick_ + 1) % int(saves.size());
        ImGui::SameLine();
      }
      if (Button("Use this profile", true, !busy && !GameRunning() && !tag.empty(), S(200))) {
        StartImport(s.path, s.member, true, tag);
      }
      if (GameRunning()) {
        ImGui::SameLine(0, S(14));
        ImGui::TextColored(V(kYellow), "Close FM4ever first.");
      }
    }
  }
  LanguageSection();
}

// ---------------------------------------------------------------------------------- save backups

namespace {

// "7.4 MB", "820 KB": a save's size.
std::string BackupSizeText(uint64_t bytes) {
  char buf[32];
  if (bytes >= 1000000000ull) std::snprintf(buf, sizeof(buf), "%.1f GB", double(bytes) / 1e9);
  else if (bytes >= 10000000ull) std::snprintf(buf, sizeof(buf), "%.0f MB", double(bytes) / 1e6);
  else if (bytes >= 1000000ull) std::snprintf(buf, sizeof(buf), "%.1f MB", double(bytes) / 1e6);
  else std::snprintf(buf, sizeof(buf), "%.0f KB", std::max(1.0, double(bytes) / 1e3));
  return buf;
}

// The time in a sentence: "today 14:05", "yesterday 09:12", "Tue 8 Dec 21:40".
std::string BackupWhenInText(const SaveBackup& b) {
  std::string when = SaveBackupTimeText(b, std::time(nullptr));
  if (when.rfind("Today", 0) == 0 || when.rfind("Yesterday", 0) == 0) when[0] = char(std::tolower(when[0]));
  return when;
}

}  // namespace

void SetupApp::RefreshBackups(bool now) {
  if (shots_) return;  // --shots: ShotBackups' made-up list
  const uint64_t t = SDL_GetTicks();
  if (!now && backups_listed_ && t - backups_listed_ < 3000) return;
  backups_listed_ = std::max<uint64_t>(t, 1);
  std::vector<SaveBackup> fresh = ListSaveBackups(layout_.paths.user);
  for (SaveBackup& b : fresh) {
    const auto old = std::find_if(backups_.begin(), backups_.end(), [&](const SaveBackup& o) { return o.name == b.name; });
    b.bytes = old != backups_.end() && old->bytes ? old->bytes : SaveBackupBytes(b.folder);
  }
  backups_ = std::move(fresh);
  if (std::none_of(backups_.begin(), backups_.end(), [&](const SaveBackup& b) { return b.name == backup_pick_; })) {
    backup_pick_.clear();
  }
}

// The Saves page's SAVE BACKUPS
// part: the button opens the picker.
void SetupApp::RestoreSection() {
  if (job_ != Job::kRestore) RefreshBackups(false);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImGui::Dummy(ImVec2(0, S(14)));
  const ImVec2 a = ImGui::GetCursorScreenPos();
  dl->AddLine(a, ImVec2(a.x + ImGui::GetContentRegionAvail().x, a.y), kLine);
  ImGui::Dummy(ImVec2(0, S(8)));
  ImGui::PushFont(head_, 16.0f);
  ImGui::TextUnformatted("SAVE BACKUPS");
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, S(2)));
  Paragraph(backups_.empty() ? "FM4ever backs up your save each time it starts. No backups yet."
                             : "FM4ever backs up your save each time it starts. You can go back to one of the last few.",
            kMuted);
  ImGui::Dummy(ImVec2(0, S(12)));
  const bool running = GameRunning();
  if (Button(job_ == Job::kRestore ? "Restoring\xE2\x80\xA6" : "Restore a save\xE2\x80\xA6", false,
             !backups_.empty() && job_ == Job::kNone && !running, S(220))) {
    ModalRestoreSave();
  }
  if (running && !backups_.empty()) {
    ImGui::SameLine(0, S(14));
    ImGui::TextColored(V(kYellow), "Close FM4ever to restore.");
  }
}

// The picker's list, as SAVES FOUND draws its saves: when, then whose and how big. Returns the picked one.
const SaveBackup* SetupApp::BackupRows(float w) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const auto profiles = KnownProfiles();
  const std::time_t now = std::time(nullptr);
  const SaveBackup* picked = nullptr;
  int i = 0;
  for (const SaveBackup& b : backups_) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = S(50);
    ImGui::PushID(b.name.c_str());
    if (ImGui::InvisibleButton("##backup", ImVec2(w, h)) && job_ == Job::kNone) backup_pick_ = b.name;
    ImGui::PopID();
    const bool cur = b.name == backup_pick_;
    if (cur) picked = &b;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), cur ? kSelected : (i % 2 ? kRowAlt : kRow));
    if (cur) dl->AddRectFilled(p, ImVec2(p.x + S(3), p.y + h), kAccent);
    DrawGlyphCircle(dl, ImVec2(p.x + S(24), p.y + h / 2), S(10), cur ? kAccent : kDim, Glyph::kCheck, cur, kText);
    // Whose save, by the profiles' names here, and its size.
    std::string sub = b.before_restore ? "your save before a restore" : "automatic backup";
    for (uint64_t x : b.profiles) {
      const auto named = std::find_if(profiles.begin(), profiles.end(), [&](const auto& q) { return q.first == x; });
      if (named != profiles.end() && !named->second.empty()) sub += " \xC2\xB7 " + named->second;
    }
    if (b.bytes) sub += " \xC2\xB7 " + BackupSizeText(b.bytes);
    const float text_w = w - S(48) - S(12);
    dl->AddText(bold_, S(14), ImVec2(p.x + S(48), p.y + S(6)), kText,
                Elide(bold_, S(14), SaveBackupTimeText(b, now), text_w).c_str());
    dl->AddText(body_, S(12), ImVec2(p.x + S(48), p.y + S(27)), kMuted, Elide(body_, S(12), sub, text_w).c_str());
    ++i;
  }
  return picked;
}

void SetupApp::ModalRestoreSave() {
  modal_ = {};
  modal_.kind = Modal::Kind::kRestoreSave;
  modal_.title = "Restore a save";
  modal_.text = "Pick a backup. Your current save is backed up first, so you can go back to it.";
  if (!shots_) backup_pick_.clear();
}

void SetupApp::ModalRestored(const SaveBackup& b, const RestoreOutcome& r) {
  if (r.ok) {
    modal_.title = "Restored";
    modal_.good = true;
    modal_.text = "Your save is back to the backup from " + BackupWhenInText(b) + "." +
                  (r.undo.empty() ? std::string()
                                  : " Your save from before is kept as a backup, so you can go back to it.");
    return;
  }
  modal_.title = r.changed ? "Not fully restored" : "Not restored";
  modal_.text = r.changed ? "The backup could not be fully restored, and your save could not be put back as it was. "
                            "Your save from before is kept as a backup: restore it to go back."
                          : "The backup could not be restored. Your save was not changed.";
  modal_.tech = r.error;
}

void SetupApp::StartRestore(const SaveBackup& b) {
  // Never while the game runs: it holds the save and writes it again.
  if (options_.no_writes || job_ != Job::kNone) return;
  if (GameRunning()) {
    modal_ = {};
    modal_.kind = Modal::Kind::kError;
    modal_.title = "Not restored";
    modal_.text = "FM4ever is running. Close it first, then restore. Your save was not changed.";
    return;
  }
  JoinWorker();
  job_ = Job::kRestore;
  worker_done_ = false;
  const fs::path user = layout_.paths.user;
  worker_ = std::thread([this, user, b] {
    const RestoreOutcome r = RestoreSaveBackup(user, b.folder, std::time(nullptr));
    if (r.ok) {
      SDL_Log("save restore: %s restored over %s (%llu files); the save before it in %s", PathToUtf8(b.folder).c_str(),
              PathToUtf8(user).c_str(), static_cast<unsigned long long>(r.files),
              r.undo.empty() ? "(none: no save was there)" : PathToUtf8(r.undo).c_str());
    } else {
      SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "save restore: %s not restored (%s): %s", PathToUtf8(b.folder).c_str(),
                   r.changed ? "the save left changed" : "the save as it was", r.error.c_str());
    }
    std::lock_guard<std::mutex> lock(mu_);
    modal_ = {};
    modal_.kind = Modal::Kind::kError;  // a plain message
    ModalRestored(b, r);
    worker_done_ = true;
  });
}

// --shots: four made-up backups (nothing read): the newest two today, a before-restore copy between them, one
// yesterday, one three days ago; the one of yesterday picked.
void SetupApp::ShotBackups() {
  const std::time_t now = std::time(nullptr);
  struct Made {
    std::time_t ago;
    bool before;
    uint64_t bytes;
  } made[] = {{2 * 3600, false, 7412000}, {2 * 3600 + 180, true, 7398000}, {27 * 3600, false, 7398000},
              {3 * 86400 + 3600, false, 7105000}};
  backups_.clear();
  for (const Made& m : made) {
    const std::time_t t = now - m.ago;
    std::tm local = {};
#if defined(_WIN32)
    localtime_s(&local, &t);
#else
    localtime_r(&t, &local);
#endif
    char name[48];
    std::strftime(name, sizeof(name), m.before ? "before-restore-%Y%m%d-%H%M%S" : "auto-%Y%m%d-%H%M%S", &local);
    SaveBackup b;
    ParseSaveBackupName(name, &b);
    b.folder = layout_.paths.user.parent_path() / "backups" / name;
    b.bytes = m.bytes;
    b.profiles = {profile_.xuid ? profile_.xuid : 0xE000123456789ABCull};
    backups_.push_back(b);
  }
  backup_pick_ = backups_[2].name;
  if (KnownProfiles().empty()) backups_.clear();  // the new-profile pages as a new install has them
}

void SetupApp::LanguageSection() {
  ImGui::Dummy(ImVec2(0, S(14)));
  const ImVec2 a = ImGui::GetCursorScreenPos();
  ImGui::GetWindowDrawList()->AddLine(a, ImVec2(a.x + ImGui::GetContentRegionAvail().x, a.y), kLine);
  ImGui::Dummy(ImVec2(0, S(8)));
  ImGui::PushFont(head_, 16.0f);
  ImGui::TextUnformatted("LANGUAGE");
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, S(2)));
  Paragraph("The language of the game's menus and text.", kMuted);
  ImGui::Dummy(ImVec2(0, S(4)));
  // A pair put in the files by hand is none of the list's: shown as such until one is picked.
  const char* shown = game_language_ >= 0 ? kGameLanguages[game_language_].name : "Other";
  ImGui::PushFont(body_, 17.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(S(12), S(9)));
  ImGui::PushStyleColor(ImGuiCol_Header, kSelected);
  ImGui::PushStyleColor(ImGuiCol_HeaderHovered, Rgb(0x2E2E33));
  ImGui::PushStyleColor(ImGuiCol_HeaderActive, Rgb(0x38383E));
  ImGui::SetNextItemWidth(std::min(S(440), ImGui::GetContentRegionAvail().x));
  if (shots_) {
    // --shots: the list as a click opens it (imgui_widgets.cpp BeginCombo's popup id), closed again for other shots.
    const ImGuiID popup = ImHashStr("##ComboPopup", 0, ImGui::GetID("##language"));
    const bool open = ImGui::IsPopupOpen(popup, ImGuiPopupFlags_None);
    if (shot_language_ == 6 && !open) ImGui::OpenPopupEx(popup, ImGuiPopupFlags_None);
    if (shot_language_ != 6 && open) {
      const ImGuiContext& g = *ImGui::GetCurrentContext();
      for (int n = 0; n < g.OpenPopupStack.Size; ++n) {
        if (g.OpenPopupStack[n].PopupId == popup) {
          ImGui::ClosePopupToLevel(n, false);
          break;
        }
      }
    }
  }
  if (ImGui::BeginCombo("##language", shown, ImGuiComboFlags_HeightLargest)) {
    for (size_t i = 0; i < kGameLanguageCount; ++i) {
      const bool current = int(i) == game_language_;
      if (ImGui::Selectable(kGameLanguages[i].name, current) && !current) {
        language_error_.clear();
        std::string error;
        if (options_.no_writes || SetGameLanguage(user_config_, i, &error)) {
          game_language_ = int(i);
          SDL_Log("language: %s (user_language %u, user_country %u)", kGameLanguages[i].name,
                  kGameLanguages[i].language, kGameLanguages[i].country);
        } else {
          language_error_ = "The language couldn't be saved.";
          SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "language: %s", error.c_str());
        }
      }
      if (current) ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
  ImGui::PopStyleColor(3);
  ImGui::PopStyleVar();
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, S(2)));
  if (!language_error_.empty()) {
    Paragraph(language_error_, kRed);
  } else if (GameRunning()) {
    Paragraph("FM4ever is running: a change shows the next time it starts.", kYellow);
  }
}
// A save without a profile name (older Xenia's saves say "User"): the player names its career here, the
// field filled with the current profile's name. Returns the name the import gives it, the save's own when it
// has one; empty while the typed one isn't valid.
std::string SetupApp::SaveNameField(const std::string& save_gamertag) {
  if (!save_gamertag.empty()) return save_gamertag;
  if (!save_name_buf_[0] && ValidGamertag(name_buf_, nullptr)) {
    std::strncpy(save_name_buf_, name_buf_, sizeof(save_name_buf_) - 1);
  }
  ImGui::PushFont(head_, 16.0f);
  ImGui::TextUnformatted("PROFILE NAME");
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, S(2)));
  ImGui::PushFont(body_, 17.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(S(12), S(9)));
  ImGui::SetNextItemWidth(std::min(S(440), ImGui::GetContentRegionAvail().x));
  ImGui::InputTextWithHint("##savename", "your gamertag", save_name_buf_, sizeof(save_name_buf_));
  ImGui::PopStyleVar();
  ImGui::PopFont();
  std::string why;
  const std::string name = save_name_buf_;
  const bool valid = ValidGamertag(name, &why);
  Paragraph("This save has no profile name. Up to 15 letters, numbers and spaces, starting with a letter.", kMuted);
  if (!valid) Paragraph(why, kYellow);
  ImGui::Dummy(ImVec2(0, S(6)));
  return valid ? name : std::string();
}

void SetupApp::StartImport(const fs::path& package, const std::string& member, bool play, const std::string& name) {
  JoinWorker();
  job_ = Job::kImport;
  worker_done_ = false;
  import_play_ = play;
  worker_ = std::thread([this, package, member, play, name] {
    SaveInfo s;
    std::string error;
    // A save inside a zip: unzipped (CRC checked) to setup's staging folder under its own name first.
    fs::path file = package;
    bool ok = true;
    if (!member.empty()) {
      file = layout_.paths.user / "fm4_setup_staging" / "save" / PathFromUtf8(member).filename();
      std::vector<ZipEntry> entries;
      ok = ReadZipDirectory(package, entries, &error);
      const auto e = std::find_if(entries.begin(), entries.end(), [&](const ZipEntry& z) { return z.name == member; });
      ok = ok && e != entries.end() && UnzipEntryTo(package, *e, file, nullptr, {}, &error);
      if (ok && e == entries.end()) error = member + " is no longer in the zip";
    }
    ok = ok && InspectSave(file, s, &error);
    if (ok && s.gamertag.empty()) s.gamertag = name;  // a save with no name of its own (SaveNameField)
    if (ok && s.gamertag.empty()) {
      ok = false;
      error = "the save has no profile name";
    }
    ok = ok && (SaveExists(layout_, s) || ImportSave(s, layout_, &error));
    if (!member.empty()) {
      std::error_code ec;
      fs::remove_all(layout_.paths.user / "fm4_setup_staging" / "save", ec);
      fs::remove(layout_.paths.user / "fm4_setup_staging", ec);  // when empty
    }
    if (ok && play) ok = SetPlayProfile(user_config_, s.xuid, s.gamertag, &error);
    std::lock_guard<std::mutex> lock(mu_);
    modal_ = {};
    modal_.kind = Modal::Kind::kError;  // a plain message
    if (ok) {
      ModalImported(s, play);
    } else {
      modal_.title = "Not imported";
      modal_.text = "This save could not be imported. Nothing was changed.";
      modal_.tech = error;
    }
    import_ok_ = ok;
    worker_done_ = true;
  });
}

void SetupApp::PageSave() {
  Heading("SAVES");
  ImGui::Dummy(ImVec2(0, S(4)));
  Paragraph("Import your Xbox 360 or Xenia career: garage, liveries, credits and progress. Pick the ForzaProfile save "
            "file or a folder containing it (on a 360 drive: Content\\<profile>\\4D530910\\00000001\\; for Xenia: "
            "its content folder). Your save isn't modified.",
            kMuted);
  ImGui::Dummy(ImVec2(0, S(6)));
  const bool busy = job_ != Job::kNone;
  if (Button("Pick the save file\xE2\x80\xA6", false, !busy)) {
    SDL_ShowOpenFileDialog(FileDialogCallback, this, window_, nullptr, 0, nullptr, true);
  }
  ImGui::SameLine();
  if (Button("Pick a folder\xE2\x80\xA6", false, !busy)) {
    SDL_ShowOpenFolderDialog(FileDialogCallback, this, window_, nullptr, true);
  }
  ImGui::Dummy(ImVec2(0, S(10)));
  ImGui::PushFont(head_, 16.0f);
  ImGui::TextUnformatted("SAVES FOUND");
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0, S(2)));

  // The saves the scans found (any folder or file added on any page, or dropped).
  std::vector<SaveInfo> saves;
  std::vector<std::string> members;  // inside a zip: the entry
  {
    std::lock_guard<std::mutex> lock(mu_);
    for (const FoundFile& f : scan_.files) {
      if (f.kind != FoundKind::kSave) continue;
      SaveInfo s;
      s.package = f.path;
      // (a Xenia save folder is the content ForzaProfile, whatever the folder is called)
      s.name = f.unpacked ? std::string("ForzaProfile")
                          : PathToUtf8(f.member.empty() ? f.path.filename() : PathFromUtf8(f.member).filename());
      s.unpacked = f.unpacked;
      members.push_back(f.member);
      s.xuid = f.info.profile_id;
      s.gamertag = f.info.display_name.substr(0, 15);
      saves.push_back(s);
    }
  }
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float w = ImGui::GetContentRegionAvail().x;
  if (saves.empty()) {
    Paragraph("None yet: pick the save file or a folder above, or drop it on this window.", kDim);
  }
  if (save_pick_ >= int(saves.size())) save_pick_ = 0;
  for (size_t i = 0; i < saves.size(); ++i) {
    const SaveInfo& s = saves[i];
    const bool there = SaveExists(layout_, s);
    // Two lines: the gamertag and its profile id; what happens to it and where it is (the path loses
    // its middle; the tooltip has all of it).
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float h = S(50);
    ImGui::PushID(int(i));
    if (ImGui::InvisibleButton("##save", ImVec2(w, h)) && !there) save_pick_ = int(i);
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    const bool cur = int(i) == save_pick_ && !there;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), cur ? kSelected : (i % 2 ? kRowAlt : kRow));
    if (cur) dl->AddRectFilled(p, ImVec2(p.x + S(3), p.y + h), kAccent);
    DrawGlyphCircle(dl, ImVec2(p.x + S(24), p.y + h / 2), S(10), there ? kNotProvided : (cur ? kAccent : kDim),
                    there ? Glyph::kDash : Glyph::kCheck, !there && cur, kText);
    char xuid[17];
    std::snprintf(xuid, sizeof(xuid), "%016llX", static_cast<unsigned long long>(s.xuid));
    const float text_w = w - S(48) - S(12);
    // The profile id only tells two saves of the same name apart.
    const bool same_name = std::count_if(saves.begin(), saves.end(), [&](const SaveInfo& q) { return q.gamertag == s.gamertag; }) > 1;
    const std::string line1 = (s.gamertag.empty() ? std::string(s.unpacked ? "Xenia save" : "Xbox 360 save") : s.gamertag) +
                              (same_name ? std::string("   profile id ") + xuid : std::string());
    dl->AddText(bold_, S(14), ImVec2(p.x + S(48), p.y + S(6)), there ? kMuted : kText,
                Elide(bold_, S(14), line1, text_w).c_str());
    // A Xenia save of no profile has the default profile's id: a career there may be another one.
    const std::string state = there ? (s.unpacked ? "its profile already has a career here" : "already imported")
                                    : "ready to import";
    const std::string line2 = state + " \xC2\xB7 " + FoundText(s.package, members[i]);
    const std::string shown = Elide(body_, S(12), line2, text_w);
    dl->AddText(body_, S(12), ImVec2(p.x + S(48), p.y + S(27)), kMuted, shown.c_str());
    if (hovered && shown != line2) ImGui::SetTooltip("%s", FoundText(s.package, members[i]).c_str());
  }
  ImGui::Dummy(ImVec2(0, S(10)));
  const bool can = !saves.empty() && !SaveExists(layout_, saves[size_t(save_pick_)]);
  std::string import_name;  // the name the import gives the career (a save without one: typed here)
  if (can) {
    import_name = SaveNameField(saves[size_t(save_pick_)].gamertag);
    ImGui::PushFont(head_, 16.0f);
    ImGui::TextUnformatted("PLAY AS, AFTER THE IMPORT");
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, S(2)));
    const std::string tag = (import_name.empty() ? std::string("This save") : import_name) +
                            (saves[size_t(save_pick_)].unpacked ? " \xC2\xB7 the Xenia career" : " \xC2\xB7 the 360 career");
    if (ImGui::RadioButton(tag.c_str(), save_play_as_)) save_play_as_ = true;
    // The second choice beside the first, or under it on a narrow page.
    const float second_w = ImGui::GetFrameHeight() + ImGui::CalcTextSize("Keep the current profile").x + S(12);
    ImGui::SameLine(0, S(30));
    if (ImGui::GetContentRegionAvail().x < second_w) ImGui::NewLine();
    if (ImGui::RadioButton("Keep the current profile", !save_play_as_)) save_play_as_ = false;
    ImGui::Dummy(ImVec2(0, S(10)));
  }
  Paragraph("Importing never overwrites a save that is already here. Achievements stay on your Xbox 360.",
            kDim);
  ImGui::Dummy(ImVec2(0, S(12)));
  if (Button("Import this save", true, can && !import_name.empty() && !busy && !GameRunning(), S(220))) {
    StartImport(saves[size_t(save_pick_)].package, members[size_t(save_pick_)], save_play_as_, import_name);
  }
  if (GameRunning()) {
    ImGui::SameLine(0, S(14));
    ImGui::TextColored(V(kYellow), "Close FM4ever to import.");
  }
  RestoreSection();
}
// One group's header: caret, title, tag, count and a small green / yellow / red strip.
void SetupApp::GroupHeader(const std::string& key, const std::string& title, const char* tag, bool required,
                           const std::string& count, int green, int yellow, int red, int total,
                           const std::vector<std::string>& tick_ids) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float h = S(38);
  // A group with found rows ticks / unticks them all from its own box (left); the rest of the
  // header folds the group.
  const float tick_w = S(40);
  ImGui::PushID(key.c_str());
  int ticked = 0;
  for (const std::string& id : tick_ids) ticked += unticked_.count(id) == 0;
  if (!tick_ids.empty()) {
    if (ImGui::InvisibleButton("##tick", ImVec2(tick_w, h)) && job_ == Job::kNone) {
      const bool all = ticked == int(tick_ids.size());
      for (const std::string& id : tick_ids) {
        if (all) unticked_.insert(id);
        else unticked_.erase(id);
      }
      ticked = all ? 0 : int(tick_ids.size());
    }
    ImGui::SameLine(0, 0);
  } else {
    ImGui::Dummy(ImVec2(tick_w, h));
    ImGui::SameLine(0, 0);
  }
  if (ImGui::InvisibleButton("##grp", ImVec2(w - tick_w, h))) open_[key] = !open_[key];
  ImGui::PopID();
  const bool open = open_[key];
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kGroup);
  dl->AddLine(ImVec2(p.x, p.y + h - 1), ImVec2(p.x + w, p.y + h - 1), kLine);
  if (!tick_ids.empty()) {
    DrawTick(dl, ImVec2(p.x + S(22), p.y + h / 2), ticked == 0 ? 0 : ticked == int(tick_ids.size()) ? 1 : 2);
  }
  const ImVec2 c(p.x + S(50), p.y + h / 2);
  if (open) dl->AddTriangleFilled(ImVec2(c.x - S(4), c.y - S(2)), ImVec2(c.x + S(4), c.y - S(2)), ImVec2(c.x, c.y + S(3)), kMuted);
  else dl->AddTriangleFilled(ImVec2(c.x - S(2), c.y - S(4)), ImVec2(c.x - S(2), c.y + S(4)), ImVec2(c.x + S(3), c.y), kMuted);
  // Right: the count and the lights' bar; left: the letter-spaced title and its tag. When they don't
  // all fit, the bar goes first, then the tag, then the title loses its end.
  float bar_w = S(90);
  const ImVec2 cs = bold_->CalcTextSizeA(S(13), FLT_MAX, 0, count.c_str());
  std::string upper = title;
  for (char& ch : upper) ch = char(std::toupper(static_cast<unsigned char>(ch)));
  auto spaced_w = [&](const std::string& s) {
    float wsum = 0;
    for (char ch : s) {
      const char one[2] = {ch, 0};
      wsum += head_->CalcTextSizeA(S(14.5f), FLT_MAX, 0, one).x + S(0.8f);
    }
    return wsum;
  };
  const float x0 = p.x + S(66);
  const float tag_w = tag ? bold_->CalcTextSizeA(S(10.5f), FLT_MAX, 0, tag).x + S(12) + S(10) : 0;
  auto left_room = [&]() { return p.x + w - S(14) - (bar_w ? bar_w + S(12) : 0) - cs.x - S(12) - x0; };
  const float title_w = spaced_w(upper);
  if (title_w + tag_w > left_room()) bar_w = 0;
  const bool show_tag = tag && title_w + tag_w <= left_room();
  float x = x0;
  const float title_room = left_room() - (show_tag ? tag_w : 0);
  const float dots_w = head_->CalcTextSizeA(S(14.5f), FLT_MAX, 0, "\xE2\x80\xA6").x;
  bool cut = false;
  for (char ch : upper) {
    const char s[2] = {ch, 0};
    const float cw = head_->CalcTextSizeA(S(14.5f), FLT_MAX, 0, s).x + S(0.8f);
    if (title_w > title_room && x + cw > x0 + title_room - dots_w) {
      cut = true;
      break;
    }
    dl->AddText(head_, S(14.5f), ImVec2(x, p.y + S(10)), kText, s);
    x += cw;
  }
  if (cut) dl->AddText(head_, S(14.5f), ImVec2(x, p.y + S(10)), kText, "\xE2\x80\xA6");
  if (show_tag) {
    x += S(10);
    const ImVec2 ts = bold_->CalcTextSizeA(S(10.5f), FLT_MAX, 0, tag);
    const ImU32 col = required ? Rgb(0xE8C766) : kMuted;
    dl->AddRect(ImVec2(x, p.y + S(11)), ImVec2(x + ts.x + S(12), p.y + S(27)), required ? Rgb(0x8A6D1E) : kLine2, S(3));
    dl->AddText(bold_, S(10.5f), ImVec2(x + S(6), p.y + S(12)), col, tag);
  }
  const float bx = p.x + w - S(14) - bar_w;
  dl->AddText(bold_, S(13), ImVec2(bx - (bar_w ? S(12) : 0) - cs.x, p.y + (h - cs.y) / 2), kMuted, count.c_str());
  if (bar_w) {
    dl->AddRectFilled(ImVec2(bx, p.y + h / 2 - S(3)), ImVec2(bx + bar_w, p.y + h / 2 + S(3)), Rgb(0x060606), S(3));
    if (total > 0) {
      float bx2 = bx;
      for (auto [n, col] : {std::pair{green, kGreen}, std::pair{yellow, kYellow}, std::pair{red, kRed}}) {
        const float seg = bar_w * float(n) / float(total);
        if (seg > 0) dl->AddRectFilled(ImVec2(bx2, p.y + h / 2 - S(3)), ImVec2(bx2 + seg, p.y + h / 2 + S(3)), col);
        bx2 += seg;
      }
    }
  }
}
void SetupApp::DrawTick(ImDrawList* dl, ImVec2 c, int state) {
  const float r = S(9);
  const ImVec2 a(c.x - r, c.y - r), b(c.x + r, c.y + r);
  if (state == 0) {
    dl->AddRect(a, b, kMuted, S(3), 0, S(1.5f));
    return;
  }
  dl->AddRectFilled(a, b, kAccent, S(3));
  if (state == 1) {
    const ImVec2 pts[] = {ImVec2(c.x - S(4.5f), c.y), ImVec2(c.x - S(1.2f), c.y + S(3.5f)), ImVec2(c.x + S(4.8f), c.y - S(3.8f))};
    dl->AddPolyline(pts, 3, kText, 0, S(2));
  } else {
    dl->AddLine(ImVec2(c.x - S(4.5f), c.y), ImVec2(c.x + S(4.5f), c.y), kText, S(2));
  }
}

void SetupApp::SourceRow(const SourceState& ss, bool port_row, int index) {
  const InventorySource& s = *ss.src;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;

  // The texts.
  // (a row with other rows holding its cars: "October Car Pack or LCE: Day1 DLC Pack")
  std::string name = inv_.RowName(s);
  if (s.id == "fm4.disc1" && ss.edition) name = ss.edition->display_name;  // the print found or installed
  // another game's disc found as another edition of it: that edition's name (FM3's Ultimate Collection Disc 1)
  else if (ss.found_edition && ss.found_edition->same_as == s.id) name = ss.found_edition->display_name;
  if (s.free) name += " (free)";
  if (s.provided_by == "fm3.disc2") name += " (FM3 Disc 2)";
  std::string sub;
  ImU32 sub_col = kMuted;
  std::string tracks_line;  // a row with ported cars and tracks: the tracks on a third line
  ImU32 tracks_col = kMuted;
  std::string adds, need_text;
  bool hard = false;
  std::string made_from_line;  // a car pack's line on what holds it back (its tooltip: it can be long)
  std::string update_piece;  // a Found row's ports with a newer version, after its own text
  ImU32 update_col = kYellow;
  uint64_t update_bytes = 0;  // and that update's size, in the size column
  if (!port_row) {
    if (s.id == "fm4.disc1") adds = "the game";
    else if (s.id == "fm4.disc2") adds = "4 car packs";
    else if (s.kind == "title_update") adds = "0.0.4.8";
    else if (s.cars) adds = Plural(s.cars, "car", "cars");
    else if (s.tracks) adds = Plural(s.tracks, "track", "tracks");
    if (auto it = needs_.find(s.id); it != needs_.end()) {
      need_text = NeededByText(it->second);
      hard = it->second.hard > 0;
    }
    if (ss.light == Light::kFound) {
      sub = "waiting to install";  // where: the row's tooltip
    } else if (ss.light == Light::kNotFound) {
      sub_col = kRed;
      if (!ss.problem.empty() && s.game == "fm4") {
        // an unpacked folder with files missing or different, or a package file an
        // install refused (GitHub issue 3: a refused file's row said "Folder incomplete")
        sub = ss.problem_unpacked ? "Folder incomplete: " + ss.problem + ". Copy it again."
                                  : "Can't use this copy: " + ss.problem + ". Use another copy.";
      } else if (s.required) {
        sub = s.kind == "disc2_pack" ? "Required: add Disc 2 or this package" : "Required";
      } else if (hard) {
        sub = "Without it, " + Plural(needs_[s.id].hard, "ported car is", "ported cars are") + " not installed";
      }
    }
    if (ss.not_needed) sub = "not needed with your Disc 1";  // the update or Disc 2 a print does without
  } else {
    // What FM4ever installs from this row: its ported cars and the ported tracks
    // it offers (never the game's own car or track counts). A scenery pack
    // (Montserrat's FM3 scenery) comes after the counts, never counted as a track:
    // "51 cars, 2 tracks and scenery" in this narrow column (the full name would
    // be cut there), named in full on the row's tracks line and in "need it".
    const bool any_tracks = !s.track_names.empty() || !s.scenery_names.empty();
    {
      std::vector<std::string> parts;
      if (ss.ports_default + ss.ports_off) parts.push_back(Plural(ss.ports_default + ss.ports_off, "car", "cars"));
      if (!s.track_names.empty()) parts.push_back(Plural(int(s.track_names.size()), "track", "tracks"));
      if (!s.scenery_names.empty()) parts.push_back("scenery");
      adds = ListText(parts);
    }
    if (ss.ports_default) {
      sub = std::to_string(ss.ports_installed) + " of " + std::to_string(ss.ports_default) +
            (any_tracks ? " cars installed" : " installed");
    }
    if (ss.ports_waiting) {
      sub += " \xC2\xB7 " + std::to_string(ss.ports_waiting) + " wait for the " + ss.waiting_for;
      sub_col = kRed;
    }
    if (ss.ports_off) sub += " \xC2\xB7 " + std::to_string(ss.ports_off) + " off by default";
    // A track another row offers as well (Sidewinder Proving Grounds from the Motorsport Legends
    // pack or the Forza Ultimate Track Pack): that row's name, and whether it was found.
    std::string other_row;
    bool other_found = false;
    for (const InventoryTrack& t : inv_.tracks) {
      if (!t.IsRow(s.id)) continue;
      for (const std::string& id : t.Rows()) {
        const InventorySource* o = id == s.id ? nullptr : inv_.Find(id);
        if (!o || !other_row.empty()) continue;
        other_row = o->display_name;
        const SourceState* os = state_.Find(id);
        other_found = os && !os->found.empty();
      }
    }
    // the tracks by name (and what they wait for): the second line of a track-only row, else a third
    if (any_tracks) {
      std::vector<std::string> all = s.track_names;
      all.insert(all.end(), s.scenery_names.begin(), s.scenery_names.end());
      std::string names = ListText(all);
      if (ss.tracks_installed == int(all.size())) names += " installed";
      else if (!other_row.empty()) names += " (this pack or the " + other_row + ")";
      // what a long build takes, up front (FM1's Tokyo Circuit)
      for (const InventoryTrack& t : inv_.tracks) {
        if (t.IsRow(s.id) && !t.note.empty() && !state_.installed_tracks.count(t.key) && ss.light == Light::kFound) {
          names += " \xC2\xB7 " + t.note;
        }
      }
      ImU32 col = kMuted;
      if (ss.tracks_waiting && ss.tracks_waiting_needs) {
        names += (ss.tracks_waiting == 1 && all.size() == 1 ? " needs " : " need ") + ss.tracks_waiting_for;
        col = kRed;
      } else if (ss.tracks_waiting) {
        names += (ss.tracks_waiting == 1 && all.size() == 1 ? " waits for the " : " wait for the ") +
                 ss.tracks_waiting_for;
        col = kRed;
      }
      if (sub.empty()) {
        sub = names;
        sub_col = col;
      } else {
        tracks_line = names;
        tracks_col = col;
      }
    }
    // What applies today, nothing about later ports or the inventory's notes (the wording pass). Another
    // game's title update says the same once Installed; one found after the cars were converted without it says
    // when it applies.
    if (sub.empty() && (ss.light == Light::kFound || (ss.light == Light::kInstalled && s.kind == "title_update"))) {
      sub = "used for the ported cars";
      for (const InventoryTrack& t : inv_.tracks) {
        if (std::find(t.optional.begin(), t.optional.end(), s.id) != t.optional.end()) sub = "used for " + t.name;
      }
      if (ss.applies_later) sub = "used when the ported cars are next converted";
    }
    // Not found, but an older update for its disc was (XboxUnity offers every update; FM3's and Horizon's rows
    // name the newest, which FM4ever needs and nothing newer exists)
    if (ss.light == Light::kNotProvided && s.kind == "title_update" && ss.older_update) {
      sub = "Found an older update \xC2\xB7 FM4ever needs " + NeededUpdateName(s);
      sub_col = kMuted;
    }
    if (ss.light == Light::kNotProvided && (ss.ports_default || ss.tracks_total)) {
      tracks_line.clear();
      // cars and tracks counted, a scenery pack named: "51 cars, 2 tracks and Montserrat's FM3 scenery need it"
      const int real_tracks = ss.tracks_total - ss.scenery_total;
      std::vector<std::string> parts;
      if (ss.ports_default) parts.push_back(Plural(ss.ports_default, "car", "cars"));
      if (real_tracks) parts.push_back(Plural(real_tracks, "track", "tracks"));
      parts.insert(parts.end(), s.scenery_names.begin(), s.scenery_names.end());
      const bool one = parts.size() == 1 && (ss.ports_default == 1 || real_tracks == 1 || ss.scenery_total == 1);
      sub = !ss.ports_default && ss.tracks_total == 1 && real_tracks == 1 && !other_row.empty()
                ? (other_found ? "Not needed: " + s.track_names.front() + " comes from the " + other_row
                               : s.track_names.front() + " needs it or the " + other_row)
            : !ss.ports_default && ss.tracks_total == 1 && real_tracks == 1 ? s.track_names.front() + " needs it"
                                                                             : ListText(parts) + (one ? " needs it" : " need it");
      sub_col = kMuted;
    }
    // Another game's title update, not provided: optional, and not FM4's own (a Discord player took the Forza
    // Horizon Title Update's "Not provided" for the FM4 update Required game files asks for)
    if (ss.light == Light::kNotProvided && s.kind == "title_update" && s.game != "fm4" && !ss.older_update) {
      sub = sub.empty() ? std::string("Optional \xC2\xB7 not the FM4 Title Update")
                        : sub + " \xC2\xB7 optional, not the FM4 Title Update";
      sub_col = kMuted;
    }
    // Installed ports with a newer version: on an Update or Update waiting row this is the second line; on
    // a Found row (new ports too) it follows that row's own text.
    if (ss.ports_update + ss.tracks_update + ss.ports_update_waiting + ss.tracks_update_waiting > 0) {
      std::vector<std::string> now_names, wait_names;
      int behind_tracks = 0;
      for (const InventoryTrack& t : inv_.tracks) {
        if (!t.IsRow(s.id) || !state_.behind_tracks.count(t.key)) continue;
        ++behind_tracks;
        if (!state_.update_tracks.count(t.key)) wait_names.push_back(t.name);
        else if (!ss.found.empty()) now_names.push_back(t.name);
      }
      // "12 ported cars have a newer version", "Rally di Positano has a newer version", "3 ported cars and Tokyo
      // Circuit have a newer version"
      auto newer = [](int cars, const std::vector<std::string>& names) {
        std::vector<std::string> parts;
        if (cars) parts.push_back(Plural(cars, "ported car", "ported cars"));
        if (names.size() == 1) parts.push_back(names.front());
        else if (!names.empty()) parts.push_back(Plural(int(names.size()), "ported track", "ported tracks"));
        const bool one = parts.size() == 1 && (cars == 1 || (!cars && names.size() == 1));
        return ListText(parts) + (one ? " has a newer version" : " have a newer version");
      };
      std::string upd;
      ImU32 upd_col = kYellow;
      if (ss.ports_update || !now_names.empty()) {
        upd = newer(ss.ports_update, now_names);
        const int behind = ss.ports_update + ss.ports_update_waiting + behind_tracks;
        if (ss.ports_installed + ss.tracks_installed > behind) upd += " \xC2\xB7 the others are up to date";
      } else {
        // what its conversion needs again: the row's own disc or pack, else the game's disc, else an FM4 pack
        std::string again;
        if (ss.found.empty()) {
          again = s.kind == "disc" ? "it needs your copy of this game again" : "it needs your copy of this pack again";
        } else if (const char* disc = GameDiscSource(s.game); disc && disc != s.id && !state_.Found(disc)) {
          const InventorySource* d = inv_.Find(disc);
          again = "it needs your copy of " + (d ? d->display_name : std::string(GameName(s.game))) + " again";
        } else {
          for (const InventoryTrack& t : inv_.tracks) {
            if (!again.empty() || !t.IsRow(s.id) || !state_.behind_tracks.count(t.key)) continue;
            for (const std::string& need : t.needs) {
              const InventorySource* d = inv_.Find(need);
              if (again.empty() && d && !t.IsRow(need) && !state_.Found(need)) again = "it needs your copy of " + d->display_name + " again";
            }
          }
          if (again.empty()) again = "it needs FM4 packs that aren't installed";
        }
        upd = newer(ss.ports_update_waiting, wait_names) + "; " + again;
        upd_col = kNotProvided;
      }
      if (ss.light == Light::kUpdate || ss.light == Light::kUpdateWaiting) {
        sub = upd;
        sub_col = upd_col;
        // the tracks' own line still names them; "installed" there is still true
      } else if (ss.ports_update || !now_names.empty()) {
        update_piece = upd;
        update_col = upd_col;
      }
      // the update's size, as a track's row shows its size: the cars' packs and the tracks' (to update now)
      if (ss.light == Light::kUpdate || ss.light == Light::kFound) {
        update_bytes = uint64_t(ss.ports_update) * kConvertedCarBytes;
        for (const InventoryTrack& t : inv_.tracks) {
          if (t.IsRow(s.id) && state_.update_tracks.count(t.key) && !ss.found.empty()) update_bytes += t.size;
        }
      }
    }
    // A disc refused when it was found (an original-Xbox disc, partial or another print: the scan's check of its files)
    if (!ss.problem.empty() && s.kind == "disc") {
      sub = "Can't use it: " + ss.problem + ". Use the disc image, or an unchanged copy of the disc.";
      sub_col = kRed;
    }
    // A car pack made from a game's folder (Forza Motorsport (2023)'s): it installs
    // whole or not at all, so the line says everything that holds it back.
    if (!s.made_from.empty() && ss.ports_installed < ss.ports_default) {
      const InventorySource* from = inv_.Find(s.made_from);
      const std::string game = from ? from->display_name : std::string(GameName(s.game));
      if (!ss.problem.empty()) {
        sub = game + "'s folder is missing some of these cars' files";
        sub_col = kRed;
      } else if (ss.found.empty()) {
        sub = Plural(ss.ports_default, "car", "cars") + (ss.ports_default == 1 ? " needs " : " need ") + game +
              ": add its game folder";
        sub_col = kMuted;
      } else if (ss.ports_waiting) {
        std::vector<std::string> packs;
        for (const InventoryPort& p : inv_.ports) {
          if (p.source != s.id) continue;
          for (const BankNeed& n : p.bank_needs) {
            // a pack installed, or found and ticked (this install puts it in before the cars), isn't missing
            const bool met = std::any_of(n.any_of.begin(), n.any_of.end(), [&](const std::string& id) {
              const SourceState* fs4 = state_.Find(id);
              return fs4 && (fs4->light == Light::kInstalled || (fs4->light == Light::kFound && !unticked_.count(id)));
            });
            const InventorySource* pack = met || n.any_of.empty() ? nullptr : inv_.Find(n.any_of.front());
            if (pack && std::find(packs.begin(), packs.end(), "the " + pack->display_name) == packs.end()) {
              packs.push_back("the " + pack->display_name);
            }
          }
        }
        // (with nothing missing, what it waits for is in this install: the cars follow it)
        sub = std::to_string(ss.ports_installed) + " of " + std::to_string(ss.ports_default) + " installed";
        sub_col = kMuted;
        if (!packs.empty()) {
          // on a line of its own, elided at the column's edge (the tooltip says it whole)
          tracks_line = "needs " + ListText(packs);
          tracks_col = kRed;
        }
      }
      made_from_line = tracks_line.empty() ? sub : tracks_line;
    }
  }
  // "Needed by ..." joins the second line (larger text: no column of its own).
  if (!need_text.empty() && ss.light != Light::kNotFound) {
    if (!sub.empty()) sub += " \xC2\xB7 ";
  } else {
    need_text.clear();
  }
  // A narrow list keeps only the light's icon in the status column; its word (the player's colour-blind
  // rule: icon and word) starts the second line, with what the row adds.
  const bool narrow = w < S(600);
  const float h = !tracks_line.empty()                                                           ? S(64)
                  : (narrow || !sub.empty() || !need_text.empty() || !update_piece.empty()) ? S(46)
                                                                                            : S(34);
  // A found row has a tick box: the whole row toggles it.
  const bool tickable = Installable(ss);
  ImGui::PushID(s.id.c_str());
  if (ImGui::InvisibleButton("##row", ImVec2(w, h)) && tickable && job_ == Job::kNone) {
    if (!unticked_.erase(s.id)) unticked_.insert(s.id);
  }
  const bool hovered = ImGui::IsItemHovered();
  ImGui::PopID();
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), hovered ? kSelected : (index % 2 ? kRowAlt : kRow));
  dl->AddLine(ImVec2(p.x, p.y + h - 1), ImVec2(p.x + w, p.y + h - 1), Rgb(0x1E1E22));
  if (tickable) DrawTick(dl, ImVec2(p.x + S(22), p.y + h / 2), unticked_.count(s.id) ? 0 : 1);

  // Columns: tick | status | name (and its second line) | adds | size.
  // a car pack (Forza Motorsport (2023)'s) shows its size as FM4's packs do, until it is in
  const std::string size = !port_row && s.size && s.kind != "disc"                         ? SizeText(s.size)
                           : update_bytes                                                  ? SizeText(update_bytes)
                           : s.kind == "car_pack" && s.size && ss.ports_installed < ss.ports_default ? SizeText(s.size)
                                                                                           : "";
  const float size_w = body_->CalcTextSizeA(S(13.5f), FLT_MAX, 0, size.c_str()).x;
  const float x_status = p.x + S(44);
  const float x_name = narrow ? p.x + S(44) + S(30) : p.x + S(190);
  const float x_size_r = p.x + w - S(14);
  // a ported row with an update's size: what it adds just left of the size, as long as it is
  const float adds_w = body_->CalcTextSizeA(S(14), FLT_MAX, 0, adds.c_str()).x;
  const float x_adds = !port_row     ? x_size_r - S(76) - S(90)
                       : size.empty() ? x_size_r - S(130)
                                      : x_size_r - size_w - S(18) - std::max(adds_w, S(100));
  const float name_right = narrow ? x_size_r - (size.empty() ? 0 : size_w + S(14)) : x_adds - S(14);
  DrawLight(dl, ImVec2(x_status, p.y + h / 2 - S(10)), ss.light, !narrow);
  float nx = x_name;
  const float line1 = h == S(34) ? p.y + (h - S(19)) / 2 : p.y + S(5);
  dl->PushClipRect(ImVec2(x_name, p.y), ImVec2(name_right, p.y + h), true);
  dl->AddText(body_, S(15), ImVec2(nx, line1), kText, Elide(body_, S(15), name, name_right - nx).c_str());
  // The second line, piece by piece in its colours (clipped at the column's edge).
  float sx = x_name;
  auto piece = [&](const std::string& text, ImU32 col) {
    if (text.empty()) return;
    dl->AddText(body_, S(12.5f), ImVec2(sx, p.y + S(25)), col, text.c_str());
    sx += body_->CalcTextSizeA(S(12.5f), FLT_MAX, 0, text.c_str()).x;
  };
  if (narrow) {
    piece(kLightWords[int(ss.light)], LightColor(ss.light));
    if (!adds.empty()) piece(" \xC2\xB7 " + adds, kMuted);
    if (!sub.empty() || !need_text.empty()) piece(" \xC2\xB7 ", kMuted);
  }
  piece(sub, sub_col);
  if (!update_piece.empty()) {
    piece(sub.empty() ? std::string() : " \xC2\xB7 ", kMuted);
    piece(update_piece, update_col);
  }
  piece(need_text, hard ? kAmber : kMuted);
  // the ported tracks of a row that has cars too: their own line, elided at the column's edge
  if (!tracks_line.empty()) {
    dl->AddText(body_, S(12.5f), ImVec2(x_name, p.y + S(43)), tracks_col,
                Elide(body_, S(12.5f), tracks_line, name_right - x_name).c_str());
  }
  dl->PopClipRect();
  if (!narrow) dl->AddText(body_, S(14), ImVec2(x_adds, p.y + (h - S(18)) / 2), kMuted, adds.c_str());
  if (!size.empty()) dl->AddText(body_, S(13.5f), ImVec2(x_size_r - size_w, p.y + (h - S(18)) / 2), kMuted, size.c_str());
  if (hovered && !made_from_line.empty() && (sub_col == kRed || tracks_col == kRed)) ImGui::SetTooltip("%s", made_from_line.c_str());
  else if (hovered && !ss.found.empty()) ImGui::SetTooltip("%s", FoundText(ss.found, ss.found_member).c_str());
  else if (hovered && port_row && !ss.problem.empty() && s.kind == "disc") ImGui::SetTooltip("%s", sub.c_str());  // cut short in a narrow list
}
int SetupApp::ArcadeUpdateCars() {
  std::lock_guard<std::mutex> lock(mu_);
  return arcade_update_requested_ || arcade_busy_ ? 0 : arcade_behind_;
}

bool SetupApp::StringsUpdate(const std::vector<InstallItem>* queued) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (!have_state_ || !(state_.strings_behind || state_.strings_missing)) return false;
    // the converter reads FM4's own files: the game and its update must be in (or go in with this install)
    for (const char* id : {"fm4.disc1", "fm4.tu8"}) {
      if (std::string_view(id) == "fm4.tu8" && !state_.NeedsUpdate()) continue;
      const SourceState* s = state_.Find(id);
      const bool in_queue = queued && std::any_of(queued->begin(), queued->end(),
                                                  [&](const InstallItem& it) { return it.source_id == id; });
      if (!in_queue && (!s || s->light != Light::kInstalled)) return false;
    }
  }
  return FindConverter(ExecutableFolder()).ok() && !ConvertPathTooLong(layout_);
}

// The shared strings pack missing or behind (a new FM4ever's STRINGS_REV): made again with no question asked, one
// progress line (the names step, RunNamesRefresh: hzbatch.py strings --if-changed --install, which also brings the
// career opponents up to date with the installed cars). Never fails what called it: a failure is logged, FM4's own
// logos and fields stay, and the names cache keeps the old revision, so the next update or install tries again.
bool SetupApp::QuietStringsStep(const char* why) {
  if (options_.no_writes || !StringsUpdate()) return true;
  if (PacksFolderMissing(layout_)) {
    SDL_Log("manufacturer logos and career opponents (%s): the packs folder isn't there, left for next time", why);
    return true;
  }
  if (GameRunning() || AnyFm4everRunning()) {
    SDL_Log("manufacturer logos and career opponents (%s): a game runs, left for next time", why);
    return true;
  }
  InstallItem line;
  line.display_name = kLogosLine;
  line.bytes = NamesWeight();
  {
    std::lock_guard<std::mutex> lock(mu_);
    names_line_ = kLogosLine;
    install_items_ = {line};
    line_state_.assign(1, LineState{});
    install_progress_ = {};
    install_progress_.count = 1;
    install_progress_.current = kLogosLine;
    update_view_.strings = true;
  }
  SDL_Log("manufacturer logos and career opponents (%s): the installed strings pack is missing or behind: making it",
          why);
  const auto t0 = std::chrono::steady_clock::now();
  std::string err, details;
  const bool ok = RunNamesRefresh(0, line.bytes, &err, &details);
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  if (ok) {
    SDL_Log("manufacturer logos and career opponents (%s): made in %.1f s", why, seconds);
  } else {
    SDL_Log("manufacturer logos and career opponents (%s): not made, tried again next time (%s): %s", why,
            PathToUtf8(layout_.paths.user / "fm4_convert.log").c_str(), err.c_str());
  }
  ContentState st = ComputeState(inv_, layout_, ScanResult{});
  std::lock_guard<std::mutex> lock(mu_);
  EndLineLocked(0);
  update_view_.strings = false;
  state_.strings_behind = st.strings_behind;
  state_.strings_missing = st.strings_missing;
  return ok;
}

bool SetupApp::AutoRefreshStrings(std::string* report) {
  if (!WaitForUpdateWork()) {
    *report = "an earlier update isn't settled";
    return false;
  }
  JoinWorker();  // the first scan
  job_ = Job::kNone;
  const bool due = StringsUpdate();
  const bool ok = QuietStringsStep("--refresh-strings");
  ContentState st = ComputeState(inv_, layout_, ScanResult{});
  *report = std::string(!due ? "nothing to do: the strings pack is up to date"
                        : ok ? "made: the manufacturer logos and career opponents"
                             : "not made (logged; the install is as it was)") +
            "; now " + (st.strings_missing ? "missing" : st.strings_behind ? "behind" : "up to date");
  return ok;
}

// The arcade set's newer version: one line, ticked like a found row, below the ported cars.
void SetupApp::ArcadeUpdateRow() {
  const int cars = ArcadeUpdateCars();
  if (cars <= 0) return;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float h = S(46);
  ImGui::PushID(kArcadeRow);
  if (ImGui::InvisibleButton("##row", ImVec2(w, h)) && job_ == Job::kNone) {
    if (!unticked_.erase(kArcadeRow)) unticked_.insert(kArcadeRow);
  }
  const bool hovered = ImGui::IsItemHovered();
  ImGui::PopID();
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), hovered ? kSelected : kRow);
  dl->AddLine(ImVec2(p.x, p.y + h - 1), ImVec2(p.x + w, p.y + h - 1), Rgb(0x1E1E22));
  DrawTick(dl, ImVec2(p.x + S(22), p.y + h / 2), unticked_.count(kArcadeRow) ? 0 : 1);
  const bool narrow = w < S(600);
  const std::string adds = Plural(cars, "car", "cars");
  const std::string size = SizeText(uint64_t(cars) * kConvertedCarBytes);
  const float size_w = body_->CalcTextSizeA(S(13.5f), FLT_MAX, 0, size.c_str()).x;
  const float x_name = narrow ? p.x + S(74) : p.x + S(190);
  const float x_size_r = p.x + w - S(14);
  const float x_adds = x_size_r - S(76) - S(90);
  const float right = narrow ? x_size_r - size_w - S(14) : x_adds - S(14);
  DrawLight(dl, ImVec2(p.x + S(44), p.y + h / 2 - S(10)), Light::kUpdate, !narrow);
  dl->PushClipRect(ImVec2(x_name, p.y), ImVec2(right, p.y + h), true);
  dl->AddText(body_, S(15), ImVec2(x_name, p.y + S(5)), kText, "Arcade cars");
  const std::string line2 = std::string(narrow ? "Update \xC2\xB7 " : "") +
                            (cars == 1 ? "1 arcade car has a newer version" : Plural(cars, "arcade car", "arcade cars") + " have a newer version");
  dl->AddText(body_, S(12.5f), ImVec2(x_name, p.y + S(25)), kYellow, line2.c_str());
  dl->PopClipRect();
  if (!narrow) dl->AddText(body_, S(14), ImVec2(x_adds, p.y + (h - S(18)) / 2), kMuted, adds.c_str());
  dl->AddText(body_, S(13.5f), ImVec2(x_size_r - size_w, p.y + (h - S(18)) / 2), kMuted, size.c_str());
}

// ---------------------------------------------------------------------------------- FM4ever's own homespaces

bool SetupApp::HomespaceOffered(const InventoryHomespace& h) {
  auto it = homespace_kit_.find(h.key);
  if (it == homespace_kit_.end()) {
    std::error_code ec;
    it = homespace_kit_.emplace(h.key, fs::is_regular_file(StudioKitFolder(ExecutableFolder(), h.key) / "manifest.json", ec)).first;
  }
  return it->second;
}

std::string SetupApp::HomespacesText(const std::vector<const InventoryHomespace*>& rooms) {
  return rooms.size() == 1 ? rooms.front()->name : Plural(int(rooms.size()), "homespace", "homespaces");
}

SetupApp::HomespacePlan SetupApp::PlannedHomespaces(bool ticked_only) {
  HomespacePlan plan;
  ContentState st;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (!have_state_) return plan;
    st = state_;
  }
  for (const InventoryHomespace& h : inv_.homespaces) {
    if (!HomespaceOffered(h)) continue;
    const bool ticked = !ticked_only || !unticked_.count(HomespaceTick(h));
    const bool in = !shot_homespace_new_ && st.installed_homespaces.count(h.key) > 0;
    if (in && !ticked) {
      plan.remove.push_back(&h);
      continue;
    }
    if (!ticked || (in && !st.behind_homespaces.count(h.key))) continue;
    // made from files of the installed game (Disc 1): installed, not only found
    const bool sources_in = std::all_of(h.needs.begin(), h.needs.end(), [&](const std::string& id) {
      const SourceState* s = st.Find(id);
      return s && s->light == Light::kInstalled;
    });
    if (!sources_in) continue;
    plan.install.push_back(&h);
    plan.update += in ? 1 : 0;
    plan.install_bytes += h.size;
  }
  return plan;
}

bool SetupApp::RunHomespaces(const HomespacePlan& plan, const std::string& line, std::string* error, std::string* details) {
  size_t k;
  {
    std::lock_guard<std::mutex> lock(mu_);
    k = QueueIndex(install_items_, line);
  }
  auto report = [&](double frac, const std::string& current, const std::string& phase) {
    std::lock_guard<std::mutex> lock(mu_);
    ReportLineLocked(k, frac, current, phase);
  };
  const double steps = double(std::max<size_t>(1, plan.install.size() + plan.remove.size()));
  double step = 0;
  std::vector<std::string> in, out, failed;
  bool disc = false;  // a Disc 1 file missing or not the one the room is made from
  std::string tech;
  const fs::path record = PortsRecordPath(layout_);
  for (const InventoryHomespace* h : plan.remove) {
    report(step / steps, "Removing " + h->name, "removing");
    std::string e;
    if (RemoveStudio(layout_, h->package, &e)) {
      std::string rerr;
      std::lock_guard<std::mutex> lock(record_mu_);
      if (!ForgetInstalled(record, {h->package}, &rerr)) SDL_Log("homespace %s: the record: %s", h->key.c_str(), rerr.c_str());
      out.push_back(h->name);
      SDL_Log("homespace %s: removed", h->key.c_str());
    } else {
      failed.push_back(h->name);
      tech += h->name + ": " + e + "\n";
    }
    step += 1;
  }
  for (const InventoryHomespace* h : plan.install) {
    if (cancel_) break;
    const auto t0 = std::chrono::steady_clock::now();
    report(step / steps, h->name, "getting ready");
    StudioKit kit;
    std::string e;
    bool ok = LoadStudioKit(StudioKitFolder(ExecutableFolder(), h->key), kit, &e);
    if (ok && kit.package != h->package) {
      ok = false;
      e = "the kit is for package " + kit.package + ", the inventory's is " + h->package;
    }
    if (ok) {
      StudioAssembleOptions o;
      o.jobs = InstallJobs(options_.jobs);
      o.cancel = &cancel_;
      o.progress = [&](double f, const char* what) { report((step + 0.95 * f) / steps, h->name, what); };
      ok = InstallStudio(kit, layout_, o, &e);
    }
    if (ok) {
      std::string rerr;
      {
        std::lock_guard<std::mutex> lock(record_mu_);
        if (!RecordInstalled(record, {{h->package, h->rev}}, &rerr)) {
          SDL_Log("homespace %s: the record: %s", h->key.c_str(), rerr.c_str());
        }
      }
      in.push_back(h->name);
      SDL_Log("homespace %s: put together and installed in %.1f s (%d jobs)", h->key.c_str(),
              std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), InstallJobs(options_.jobs));
    } else if (cancel_) {
      break;  // stopped by an installed room stays as it was
    } else {
      failed.push_back(h->name);
      disc = disc || e.rfind("Disc 1's", 0) == 0;
      tech += h->name + ": " + e + "\n";
      SDL_Log("homespace %s: not installed: %s", h->key.c_str(), e.c_str());
    }
    step += 1;
  }
  report(1.0, line, "done");
  {
    std::lock_guard<std::mutex> lock(mu_);
    homespaces_in_ = in;
    homespaces_out_ = out;
  }
  if (failed.empty()) return true;
  *error = disc ? NameList(failed) + " couldn't be made: some of your installed Disc 1 files aren't the ones it's made from."
                : NameList(failed) + " couldn't be installed. This is an FM4ever bug, not a problem with your files.";
  if (disc) NoteRestore({inv_.Find("fm4.disc1")}, NameList(failed));
  *details = tech + std::string("(") + kSetupVersionLine + ")";
  return false;
}

// One room's row: tick | light | name and its line | what it adds | size, as a source's row (SourceRow).
void SetupApp::HomespaceRow(const InventoryHomespace& h, const ContentState& st, int index) {
  const bool in = !shot_homespace_new_ && st.installed_homespaces.count(h.key) > 0;
  const std::string tick = HomespaceTick(h);
  const bool ticked = !unticked_.count(tick);
  const bool behind = in && st.behind_homespaces.count(h.key) > 0;
  bool sources_in = true;
  for (const std::string& id : h.needs) {
    const SourceState* s = st.Find(id);
    sources_in = sources_in && s && s->light == Light::kInstalled;
  }
  const bool tickable = in || sources_in;
  Light light = in ? (behind && ticked && sources_in ? Light::kUpdate : Light::kInstalled)
                   : sources_in ? Light::kFound : Light::kNotFound;
  std::string sub = h.line;
  ImU32 sub_col = kMuted;
  if (in && !ticked) {
    sub = "Will be removed";
    sub_col = kYellow;
  } else if (light == Light::kUpdate) {
    sub = h.rev_note.empty() ? std::string("Has a newer version") : "Has a newer version: " + h.rev_note;
    sub_col = kYellow;
  } else if (!in && !sources_in) {
    sub = "Needs Disc 1 installed";
    sub_col = kRed;
  }
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float h_px = S(46);
  ImGui::PushID(tick.c_str());
  if (ImGui::InvisibleButton("##row", ImVec2(w, h_px)) && tickable && job_ == Job::kNone) {
    if (!unticked_.erase(tick)) unticked_.insert(tick);
  }
  const bool hovered = ImGui::IsItemHovered();
  ImGui::PopID();
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h_px), hovered ? kSelected : (index % 2 ? kRowAlt : kRow));
  dl->AddLine(ImVec2(p.x, p.y + h_px - 1), ImVec2(p.x + w, p.y + h_px - 1), Rgb(0x1E1E22));
  if (tickable) DrawTick(dl, ImVec2(p.x + S(22), p.y + h_px / 2), ticked ? 1 : 0);
  const bool narrow = w < S(600);
  const std::string adds = "1 homespace";
  const std::string size = SizeText(h.size);
  const float size_w = body_->CalcTextSizeA(S(13.5f), FLT_MAX, 0, size.c_str()).x;
  const float x_name = narrow ? p.x + S(74) : p.x + S(190);
  const float x_size_r = p.x + w - S(14);
  const float x_adds = x_size_r - S(76) - S(90);
  const float right = narrow ? x_size_r - size_w - S(14) : x_adds - S(14);
  DrawLight(dl, ImVec2(p.x + S(44), p.y + h_px / 2 - S(10)), light, !narrow);
  dl->PushClipRect(ImVec2(x_name, p.y), ImVec2(right, p.y + h_px), true);
  dl->AddText(body_, S(15), ImVec2(x_name, p.y + S(5)), kText, Elide(body_, S(15), h.name, right - x_name).c_str());
  float sx = x_name;
  auto piece = [&](const std::string& text, ImU32 col) {
    if (text.empty()) return;
    dl->AddText(body_, S(12.5f), ImVec2(sx, p.y + S(25)), col, text.c_str());
    sx += body_->CalcTextSizeA(S(12.5f), FLT_MAX, 0, text.c_str()).x;
  };
  if (narrow) {
    piece(kLightWords[int(light)], LightColor(light));
    piece(" \xC2\xB7 ", kMuted);
  }
  piece(sub, sub_col);
  dl->PopClipRect();
  if (!narrow) dl->AddText(body_, S(14), ImVec2(x_adds, p.y + (h_px - S(18)) / 2), kMuted, adds.c_str());
  dl->AddText(body_, S(13.5f), ImVec2(x_size_r - size_w, p.y + (h_px - S(18)) / 2), kMuted, size.c_str());
  if (hovered && narrow) ImGui::SetTooltip("%s", sub.c_str());  // cut short in a narrow list
}

bool SetupApp::SummaryRow(const std::string& text, const std::string& sub, const std::string& adds, int count,
                          int index) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float h = S(44);
  ImGui::PushID(text.c_str());
  const bool clicked = ImGui::InvisibleButton("##fold", ImVec2(w, h));
  const bool hovered = ImGui::IsItemHovered();
  ImGui::PopID();
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), hovered ? kSelected : (index % 2 ? kRowAlt : kRow));
  dl->AddLine(ImVec2(p.x, p.y + h - 1), ImVec2(p.x + w, p.y + h - 1), Rgb(0x1E1E22));
  // As SourceRow: on a narrow list the light's words move to the second line.
  const bool narrow = w < S(600);
  const std::string word = std::to_string(count) + " installed";
  DrawLight(dl, ImVec2(p.x + S(44), p.y + h / 2 - S(10)), Light::kInstalled, !narrow, word.c_str());
  const float x_text = narrow ? p.x + S(74) : p.x + S(190);
  const float x_adds = p.x + w - S(14) - S(130);
  const float right = narrow ? p.x + w - S(14) : x_adds - S(14);
  dl->PushClipRect(ImVec2(x_text, p.y), ImVec2(right, p.y + h), true);
  dl->AddText(body_, S(14), ImVec2(x_text, p.y + S(5)), kText, Elide(body_, S(14), text, right - x_text).c_str());
  const std::string line2 = narrow ? word + " \xC2\xB7 " + adds + " \xC2\xB7 " + sub : sub;
  dl->AddText(body_, S(12), ImVec2(x_text, p.y + S(24)), kMuted, line2.c_str());
  dl->PopClipRect();
  if (!narrow) dl->AddText(body_, S(13.5f), ImVec2(x_adds, p.y + (h - S(18)) / 2), kMuted, adds.c_str());
  return clicked;
}

// Optional content's DLSS line: FM4ever
// ships no DLSS file; the player adds NVIDIA's own. Not a numbered step and never in PLAY's way. A
// light, what is there, and Choose / Replace / Remove; the text wraps and the buttons go under it
// when the page is narrow.
// The DLSS state as shown: this PC's, or a made-up one for --shots.
SetupApp::DlssState SetupApp::ShownDlss(bool* running, bool* checking) {
  DlssState d;
  {
    std::lock_guard<std::mutex> lock(mu_);
    d = dlss_;
  }
  *running = GameRunning();
  *checking = dlss_busy_.load();
  d.downloading = dlss_downloading_.load();
  d.download_done = dlss_download_done_.load();
  d.download_total = dlss_download_total_.load();
  if (shot_dlss_ >= 0) {
    // --shots: a made-up state, so the pictures don't depend on this PC's folder.
    d = {};
    d.checked = true;
    *checking = false;
    if (shot_dlss_ == 1 || shot_dlss_ == 4 || shot_dlss_ == 5) {
      d.present = true;
      d.check.verdict = shot_dlss_ == 4 ? DlssVerdict::kUnverified : DlssVerdict::kOk;
      d.check.version = "310.9.1";
      d.check.label = DlssLabel("310.9.1");
    }
    if (shot_dlss_ == 1 || shot_dlss_ == 5) {  // frame generation's files too
      d.fg_present = true;
      d.fg.verdict = DlssVerdict::kOk;
      d.fg.plugin_version = "2.14.1";
      d.fg.model_version = "310.9.1";
    }
    if (shot_dlss_ == 2) {
      d.refused = "This file isn't signed by NVIDIA, or it was changed, so the game couldn't use it. Use the "
                  "file from NVIDIA's own DLSS download.";
      d.fg_refused = "That sl.dlss_g.dll is from Streamline 2.13.0; FM4ever needs the one from Streamline 2.14. "
                     "Choose sl.dlss_g.dll in the bin\\x64 folder of NVIDIA's Streamline 2.14 download "
                     "(github.com/NVIDIA-RTX/Streamline/releases).";
    }
    if (shot_dlss_ == 3) {
      d.possible = false;
      d.not_possible = "DLSS needs an NVIDIA GeForce RTX graphics card.";
    }
    if (shot_dlss_ == 6) {  // downloading from NVIDIA
      *checking = true;
      d.downloading = 1;
      d.download_done = 24760000;
      d.download_total = 58956912;
    }
    if (shot_dlss_ == 7) {  // a download from NVIDIA that failed: the message, the page as it was
      d.error = "Setup couldn't reach NVIDIA's GitHub. Check your internet connection, then try again.";
    }
    *running = shot_dlss_ == 5;
  }
  return d;
}

std::string SetupApp::DlssSidebarText(bool* added) {
  bool running, checking;
  const DlssState d = ShownDlss(&running, &checking);
  *added = d.checked && d.present && d.check.usable();
  if (d.downloading) return "Downloading\xE2\x80\xA6";
  if (!d.checked) return "Checking\xE2\x80\xA6";
  if (!d.possible) return "Not available on this PC";
  if (!d.present) return "Optional \xC2\xB7 not set up";
  if (!d.check.usable()) return "The file added can't be used";
  std::string label = d.check.label;  // "NVIDIA DLSS 4.5": the title already says NVIDIA
  if (label.rfind("NVIDIA ", 0) == 0) label = label.substr(7);
  return label + " added";
}

void SetupApp::PageDlss() {
  Heading("NVIDIA DLSS");
  ImGui::Dummy(ImVec2(0, S(4)));
  Paragraph(kDlssFrameGenHere
                ? "Optional NVIDIA upscaler for GeForce RTX cards, shown in PC GRAPHICS > UPSCALING once added. "
                  "FSR works on any card without it. Frame generation needs two more NVIDIA files, below."
                : "Optional NVIDIA upscaler for GeForce RTX cards, shown in PC GRAPHICS > UPSCALING once added. "
                  "FSR works on any card without it.",
            kMuted);
  ImGui::Dummy(ImVec2(0, S(8)));
  DlssLine();
  // Frame generation's files: only where DLSS can run at all, and on Windows.
  bool running, checking;
  if (kDlssFrameGenHere && ShownDlss(&running, &checking).possible) DlssLine(true);
}

void SetupApp::DlssLine(bool frame_gen) {
  bool running, checking;
  const DlssState d = ShownDlss(&running, &checking);
  const bool busy = checking || job_ != Job::kNone || !d.checked;
  // The light, the status line and the note under it.
  ImU32 color = kNotProvided;
  Glyph glyph = Glyph::kDash;
  bool filled = false;
  std::string status, note;
  // Download from NVIDIA: offered beside the picker while the folder lacks the pinned file (nothing usable
  // there, or an older version); the picker stays for any file the player brings.
  const bool downloading = d.downloading == (frame_gen ? 2 : 1);
  // The other card keeps its state while one downloads (its buttons wait, as busy says).
  const bool checking_status = checking && (d.downloading == 0 || downloading);
  const bool pin_here = frame_gen || NvidiaDlssPinHere() != nullptr;
  const bool offer_download =
      downloading ||
      (pin_here && d.possible && d.checked &&
       (frame_gen ? NvidiaDownloadOffered(d.fg_present && d.fg.usable() ? d.fg.model_version : "", kNvidiaDlssgModelVersion)
                  : NvidiaDownloadOffered(d.present && d.check.usable() ? d.check.version : "", kNvidiaDlssVersion)));
  if (downloading) {
    glyph = Glyph::kDot;
    if (d.download_total && d.download_done >= d.download_total) {
      status = "Checking\xE2\x80\xA6";
    } else {
      status = "Downloading from NVIDIA\xE2\x80\xA6";
      if (d.download_total) status += " " + std::to_string(int(d.download_done * 100 / d.download_total)) + " %";
    }
  } else if (frame_gen) {
    if (!d.checked || (checking_status && !d.fg_present)) {
      status = "Checking\xE2\x80\xA6";
      glyph = Glyph::kDot;
    } else if (!d.fg_present) {
      status = "Not set up";
      note = "For races with DLSS on an RTX 40 series card or newer. Download them from NVIDIA, or choose sl.dlss_g.dll "
             "in the bin\\x64 folder of a Streamline " +
             std::string(kDlssgPluginVersion) + " download (" + kDlssgDownload + ").";
    } else if (d.fg.usable()) {
      status = "NVIDIA frame generation found (" + d.fg.model_version + ")";
      filled = true;
      if (d.fg.verdict == DlssVerdict::kOk) {
        color = kGreen;
        glyph = Glyph::kCheck;
        note = "The game offers FRAME GENERATION in PC GRAPHICS while UPSCALING is DLSS, on a GeForce RTX 40 "
               "series card or newer.";
      } else {
        color = kYellow;
        glyph = Glyph::kBang;
        note = "Signed by NVIDIA, but the certificates couldn't be checked on this PC. The game checks them "
               "again when it starts.";
      }
    } else {
      color = kRed;
      glyph = Glyph::kCross;
      filled = true;
      status = "The frame generation files that were added can't be used";
      note = d.fg.problem + " Choose others, or remove them.";
    }
  } else if (!d.checked || (checking_status && !d.present)) {
    status = "Checking\xE2\x80\xA6";
    glyph = Glyph::kDot;
  } else if (!d.possible) {
    status = d.not_possible;
    note = "FSR works on any graphics card.";
  } else if (!d.present) {
    status = "Not set up";
    note = std::string("Download it from NVIDIA, or choose your own ") + kDlssFileText + ".";
  } else if (d.check.usable()) {
    status = d.check.label + " found (" + d.check.version + ")";
    filled = true;
    if (d.check.verdict == DlssVerdict::kOk) {
      color = kGreen;
      glyph = Glyph::kCheck;
      note = "The game offers it in PC GRAPHICS > UPSCALING on a GeForce RTX card.";
    } else {
      color = kYellow;
      glyph = Glyph::kBang;
      note = "Signed by NVIDIA, but its certificate couldn't be checked on this PC. The game checks it again "
             "when it starts.";
    }
  } else {
    color = kRed;
    glyph = Glyph::kCross;
    filled = true;
    status = "The DLSS file that was added can't be used";
    note = d.check.problem + " Choose another, or remove it.";
  }
  if (running && d.possible && d.checked) {
    note += (note.empty() ? "" : " ") + std::string(frame_gen ? "Close FM4ever to change them." : "Close FM4ever to change it.");
  }
  std::string message = frame_gen ? d.fg_error : d.error;
  const std::string& refused = frame_gen ? d.fg_refused : d.refused;
  const std::string& refused_detail = frame_gen ? d.fg_refused_detail : d.refused_detail;
  if (message.empty() && !refused.empty()) {
    message = (frame_gen ? "Those files weren't added. " : "That file wasn't added. ") + refused;
  }

  // The buttons, measured in their own font.
  const bool present = (frame_gen ? d.fg_present : d.present) && d.checked;
  const std::string choose_file = std::string("Choose ") + kDlssFileText + "\xE2\x80\xA6";
  const char* choose = present     ? "Replace\xE2\x80\xA6"
                       : frame_gen ? "Choose sl.dlss_g.dll\xE2\x80\xA6"
                                   : choose_file.c_str();
  const char* download = downloading ? "Cancel" : "Download from NVIDIA";
  ImGui::PushFont(bold_, 15.0f);
  const float pad_x = ImGui::GetStyle().FramePadding.x * 2;
  const float choose_w = ImGui::CalcTextSize(choose).x + pad_x;
  const float remove_w = present ? ImGui::CalcTextSize("Remove").x + pad_x : 0.0f;
  // The download button keeps one width, whichever of its two words it shows.
  const float download_w =
      offer_download ? std::max(ImGui::CalcTextSize("Download from NVIDIA").x, ImGui::CalcTextSize("Cancel").x) + pad_x : 0.0f;
  const float frame_h = ImGui::GetFrameHeight();
  ImGui::PopFont();
  const float buttons_w = (offer_download ? download_w + S(10) : 0.0f) + choose_w + (present ? S(10) + remove_w : 0.0f);
  // The line by the download button: whose file it is, where it comes from, and NVIDIA's licence (a link).
  // Its words, the last two the link; laid out word by word so the link wraps with the sentence.
  const char* source_text = frame_gen ? "The files are NVIDIA's, downloaded from NVIDIA's GitHub and used under NVIDIA's license"
                                      : "The file is NVIDIA's, downloaded from NVIDIA's GitHub and used under NVIDIA's license";
  constexpr int kLinkWords = 2;
  const char* licence_url = frame_gen ? kNvidiaDlssgLicence : kNvidiaDlssLicence;

  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float full = ImGui::GetContentRegionAvail().x;
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float pad = S(14), r = S(10);
  const float text_x = pad + 2 * r + S(12);
  // The text beside the buttons until it would be narrower than this (then the buttons go under it). 280 keeps the
  // DLSS card's two buttons beside its text at the smallest default window, as its one button was before.
  const bool below = full - text_x - pad - buttons_w - S(16) < S(280);
  const float text_w = below ? full - text_x - pad : full - text_x - pad - buttons_w - S(16);
  const float title_h = S(16) * 1.25f;
  const float status_h = WrappedHeight(bold_, S(14), status, text_w);
  const float note_h = note.empty() ? 0.0f : S(3) + WrappedHeight(body_, S(13), note, text_w);
  const float message_h = message.empty() ? 0.0f : S(5) + WrappedHeight(body_, S(13), message, text_w);
  // The source line's words placed within text_w (a full stop after the last), each word's place kept.
  const float line_size = S(12.5f);
  const float line_h = body_->CalcTextSizeA(line_size, FLT_MAX, 0, "Ag").y;
  const float space_w = body_->CalcTextSizeA(line_size, FLT_MAX, 0, " ").x;
  struct PlacedWord {
    std::string text;
    float x = 0, y = 0, w = 0;
    bool link = false;
  };
  std::vector<PlacedWord> words;
  float source_text_h = 0.0f;
  if (offer_download) {
    std::vector<std::string> split;
    for (const char* at = source_text; *at;) {
      const char* end = std::strchr(at, ' ');
      if (!end) end = at + std::strlen(at);
      split.emplace_back(at, end);
      at = *end ? end + 1 : end;
    }
    split.emplace_back(".");
    float x = 0, y = 0;
    for (size_t i = 0; i < split.size(); ++i) {
      PlacedWord wd;
      wd.text = split[i];
      wd.link = i + 1 < split.size() && i + 1 + kLinkWords >= split.size();
      wd.w = body_->CalcTextSizeA(line_size, FLT_MAX, 0, wd.text.c_str()).x;
      float gap = (x == 0 || wd.text == ".") ? 0.0f : space_w;
      if (x > 0 && x + gap + wd.w > text_w && wd.text != ".") {
        x = 0;
        y += line_h;
        gap = 0;
      }
      wd.x = x + gap;
      wd.y = y;
      x = wd.x + wd.w;
      words.push_back(std::move(wd));
    }
    source_text_h = y + line_h;
  }
  const float source_h = offer_download ? S(5) + source_text_h : 0.0f;
  const float text_h = title_h + S(2) + status_h + note_h + source_h + message_h;
  const float h = pad * 2 + std::max(below ? text_h + S(10) + frame_h : text_h, frame_h);
  dl->AddRectFilled(p, ImVec2(p.x + full, p.y + h), kPanel, S(8));
  dl->AddRect(p, ImVec2(p.x + full, p.y + h), kLine, S(8));
  DrawGlyphCircle(dl, ImVec2(p.x + pad + r, p.y + pad + title_h / 2), r, color, glyph, filled);
  float ty = p.y + pad;
  dl->AddText(head_, S(16), ImVec2(p.x + text_x, ty), kText,
              Elide(head_, S(16), frame_gen ? "FRAME GENERATION FILES" : "DLSS FILE", text_w).c_str());
  ty += title_h + S(2);
  const ImU32 status_color = color == kNotProvided ? kText : color;
  dl->AddText(bold_, S(14), ImVec2(p.x + text_x, ty), status_color, status.c_str(), nullptr, text_w);
  ty += status_h;
  if (!note.empty()) {
    ty += S(3);
    dl->AddText(body_, S(13), ImVec2(p.x + text_x, ty), kMuted, note.c_str(), nullptr, text_w);
    ty += note_h - S(3);
  }
  if (offer_download) {
    ty += S(5);
    const ImVec2 o(p.x + text_x, ty);
    // NVIDIA's licence (the link words): opens its page on NVIDIA's GitHub. Each link word is a hit area of its own.
    bool hovered = false, open = false;
    ImGui::PushID(frame_gen ? "dlssg-licence" : "dlss-licence");
    for (size_t i = 0; i < words.size(); ++i) {
      if (!words[i].link) continue;
      ImGui::SetCursorScreenPos(ImVec2(o.x + words[i].x, o.y + words[i].y));
      ImGui::PushID(int(i));
      open = ImGui::InvisibleButton("word", ImVec2(std::max(words[i].w, 1.0f), line_h)) || open;
      hovered = ImGui::IsItemHovered() || hovered;
      ImGui::PopID();
    }
    ImGui::PopID();
    if (hovered) {
      ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
      ImGui::SetTooltip("%s", licence_url);
    }
    const ImU32 link_color = hovered ? kText : kMuted;
    const float underline = std::max(1.0f, S(1));
    for (size_t i = 0; i < words.size(); ++i) {
      const PlacedWord& wd = words[i];
      const ImVec2 at(o.x + wd.x, o.y + wd.y);
      dl->AddText(body_, line_size, at, wd.link ? link_color : kDim, wd.text.c_str());
      if (wd.link) {
        // Underlined, the space before it too when the word before is the link's and on the same line.
        const bool joined = i > 0 && words[i - 1].link && words[i - 1].y == wd.y;
        const float from = joined ? o.x + words[i - 1].x + words[i - 1].w : at.x;
        dl->AddLine(ImVec2(from, at.y + line_h - S(1)), ImVec2(at.x + wd.w, at.y + line_h - S(1)), link_color, underline);
      }
    }
    if (open) OpenReleasePage(licence_url);
    ty += source_text_h;
  }
  if (!message.empty()) {
    ty += S(5);
    dl->AddText(body_, S(13), ImVec2(p.x + text_x, ty), kRed, message.c_str(), nullptr, text_w);
    ImGui::SetCursorScreenPos(ImVec2(p.x + text_x, ty));
    ImGui::Dummy(ImVec2(text_w, message_h - S(5)));
    if (!refused_detail.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", refused_detail.c_str());
  }

  // Choose / Replace, Remove: not while checking, installing or the game runs; never without an
  // NVIDIA card.
  const bool can = d.possible && !busy && !running;
  const float bx = below ? p.x + text_x : p.x + full - pad - buttons_w;
  const float by = below ? p.y + pad + text_h + S(10) : p.y + (h - frame_h) / 2;
  ImGui::SetCursorScreenPos(ImVec2(bx, by));
  ImGui::PushID(frame_gen ? "dlssg" : "dlss");
  if (offer_download) {
    // Download from NVIDIA: nothing is fetched until it is pressed; Cancel while it runs.
    if (downloading) {
      if (Button(download, false, true, download_w)) dlss_download_cancel_ = true;
    } else if (Button(download, false, can, download_w) && !options_.no_writes) {
      {
        std::lock_guard<std::mutex> lock(mu_);
        (frame_gen ? dlss_.fg_error : dlss_.error).clear();
        (frame_gen ? dlss_.fg_refused : dlss_.refused).clear();
        (frame_gen ? dlss_.fg_refused_detail : dlss_.refused_detail).clear();
      }
      StartDlssCheck({}, frame_gen, true);
    }
    if (!can && !downloading && running && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("Close FM4ever first");
    }
    ImGui::SameLine(0, S(10));
  }
  if (Button(choose, false, can)) {  // optional: never the page's red button
    if (frame_gen) {
      static const SDL_DialogFileFilter kFilters[] = {{"NVIDIA frame generation (sl.dlss_g.dll)", "dll"}};
      SDL_ShowOpenFileDialog(DlssgDialogCallback, this, window_, kFilters, 1, nullptr, false);
    } else {
#ifdef _WIN32
      static const SDL_DialogFileFilter kFilters[] = {{"NVIDIA DLSS (nvngx_dlss.dll)", "dll"}};
#else
      // libnvidia-ngx-dlss.so.<version>: the version is its "extension", so every file is offered.
      static const SDL_DialogFileFilter kFilters[] = {{"NVIDIA DLSS (libnvidia-ngx-dlss.so.*)", "*"}};
#endif
      SDL_ShowOpenFileDialog(DlssDialogCallback, this, window_, kFilters, 1, nullptr, false);
    }
  }
  if (!can && running && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
    ImGui::SetTooltip("Close FM4ever first");
  }
  if (present) {
    ImGui::SameLine(0, S(10));
    if (Button("Remove", false, can) && !options_.no_writes) {
      std::string error;
      const bool removed = frame_gen ? RemoveDlssgFiles(layout_.paths.dlss, &error)
                                     : RemoveDlssFile(layout_.paths.dlss, &error);
      {
        std::lock_guard<std::mutex> lock(mu_);
        if (frame_gen) {
          dlss_.fg_error = removed ? std::string() : "The frame generation files couldn't be removed: " + error + ".";
        } else {
          dlss_.error = removed ? std::string() : "The DLSS file couldn't be removed: " + error + ".";
        }
      }
      StartDlssCheck({});
    }
  }
  ImGui::PopID();
  ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + S(8)));
  ImGui::Dummy(ImVec2(full, 0));
}

// Custom music: the folder whose songs the game's CUSTOM MUSIC plays, counted on a thread of its own (a
// large library on a slow drive takes a moment). A new count cancels the last one.
void SetupApp::StartMusicCount() {
  if (music_count_) music_count_->cancel = true;
  if (music_worker_.joinable()) music_worker_.join();
  auto state = std::make_shared<MusicCount>();
  state->folder = music_folder_.empty() ? SystemMusicFolder() : PathFromUtf8(music_folder_);
  music_count_ = state;
  if (shots_) {
    // --shots: made-up counts, no folder read (other pages' shots: as variant 0).
    const int v = std::max(shot_music_, 0);
    std::lock_guard<std::mutex> lock(state->mu);
    state->done = v != 5;
    state->count.exists = v != 3;
    state->count.songs = v == 0 ? 248 : v == 1 || v == 4 ? 1312 : 0;
    return;
  }
  music_worker_ = std::thread([state] {
    const SongCount count = CountSongs(state->folder, &state->cancel);
    std::lock_guard<std::mutex> lock(state->mu);
    state->count = count;
    state->done = true;
  });
}

std::string SetupApp::MusicSidebarText(bool* songs) {
  *songs = false;
  if (music_count_) {
    std::lock_guard<std::mutex> lock(music_count_->mu);
    *songs = music_count_->done && music_count_->count.songs > 0;
  }
  // As NVIDIA DLSS's: "Optional" first, then the folder's name.
  if (music_folder_.empty()) return "Optional \xC2\xB7 your Music folder";
  const fs::path folder = PathFromUtf8(music_folder_);
  const std::string name = PathToUtf8(folder.filename().empty() ? folder : folder.filename());
  return "Optional \xC2\xB7 " + (name.empty() ? music_folder_ : name);
}

void SetupApp::PageMusic() {
  Heading("CUSTOM MUSIC");
  ImGui::Dummy(ImVec2(0, S(4)));
  Paragraph("Optional. Your own songs can play in place of the game's music, in menus and races. Choose the folder "
            "they're in, then turn on CUSTOM MUSIC in the game's Options > AUDIO.",
            kMuted);
  ImGui::Dummy(ImVec2(0, S(8)));

  const bool chosen = !music_folder_.empty();
  // --shots: a made-up Music folder (no real user's name in the pictures).
  const fs::path folder = chosen                          ? PathFromUtf8(music_folder_)
                          : shots_ && shot_music_ >= 0 ? PathFromUtf8("C:\\Users\\Player\\Music")
                                                          : SystemMusicFolder();
  bool done = false;
  SongCount count;
  if (music_count_) {
    std::lock_guard<std::mutex> lock(music_count_->mu);
    done = music_count_->done;
    count = music_count_->count;
  }
  // The light, the status line (the folder) and the note under it (its songs).
  ImU32 color = kNotProvided;
  Glyph glyph = Glyph::kDash;
  bool filled = false;
  const std::string status = chosen ? music_folder_ : "Your Music folder";
  std::string note = chosen ? std::string() : PathToUtf8(folder) + "\n";
  if (!done) {
    glyph = Glyph::kDot;
    note += "Looking for songs\xE2\x80\xA6";
  } else if (!count.exists) {
    color = kRed;
    glyph = Glyph::kCross;
    filled = true;
    note += chosen ? "This folder can't be found. Choose another, or use your Music folder."
                   : "Your Music folder can't be found. Choose the folder your songs are in.";
  } else if (count.songs == 0) {
    note += "No songs found. The game plays mp3, flac, ogg and wav files, in subfolders too.";
  } else {
    color = kGreen;
    glyph = Glyph::kCheck;
    filled = true;
    std::string n = std::to_string(count.songs);  // 1,312
    for (int at = int(n.size()) - 3; at > 0; at -= 3) n.insert(size_t(at), ",");
    note += (count.more ? "Over " : "") + n + (count.songs == 1 ? " song found." : " songs found.");
  }
  const bool running = GameRunning();

  // The buttons, measured in their own font.
  const char* choose = chosen ? "Change\xE2\x80\xA6" : "Choose a folder\xE2\x80\xA6";
  const char* reset = "Use my Music folder";
  ImGui::PushFont(bold_, 15.0f);
  const float pad_x = ImGui::GetStyle().FramePadding.x * 2;
  const float choose_w = ImGui::CalcTextSize(choose).x + pad_x;
  const float reset_w = chosen ? ImGui::CalcTextSize(reset).x + pad_x : 0.0f;
  const float frame_h = ImGui::GetFrameHeight();
  ImGui::PopFont();
  const float buttons_w = choose_w + (chosen ? S(10) + reset_w : 0.0f);

  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float full = ImGui::GetContentRegionAvail().x;
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float pad = S(14), r = S(10);
  const float text_x = pad + 2 * r + S(12);
  const bool below = full - text_x - pad - buttons_w - S(16) < S(300);
  const float text_w = below ? full - text_x - pad : full - text_x - pad - buttons_w - S(16);
  const float title_h = S(16) * 1.25f;
  const std::string shown = Elide(bold_, S(14), status, text_w);
  const float status_h = S(14) * 1.25f;
  const float note_h = S(3) + WrappedHeight(body_, S(13), note, text_w);
  const float message_h = music_error_.empty() ? 0.0f : S(5) + WrappedHeight(body_, S(13), music_error_, text_w);
  const float text_h = title_h + S(2) + status_h + note_h + message_h;
  const float h = pad * 2 + std::max(below ? text_h + S(10) + frame_h : text_h, frame_h);
  dl->AddRectFilled(p, ImVec2(p.x + full, p.y + h), kPanel, S(8));
  dl->AddRect(p, ImVec2(p.x + full, p.y + h), kLine, S(8));
  DrawGlyphCircle(dl, ImVec2(p.x + pad + r, p.y + pad + title_h / 2), r, color, glyph, filled);
  float ty = p.y + pad;
  dl->AddText(head_, S(16), ImVec2(p.x + text_x, ty), kText, Elide(head_, S(16), "MUSIC FOLDER", text_w).c_str());
  ty += title_h + S(2);
  dl->AddText(bold_, S(14), ImVec2(p.x + text_x, ty), color == kRed ? kRed : kText, shown.c_str());
  if (shown != status) {
    ImGui::SetCursorScreenPos(ImVec2(p.x + text_x, ty));
    ImGui::Dummy(ImVec2(text_w, status_h));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", status.c_str());
  }
  ty += status_h + S(3);
  dl->AddText(body_, S(13), ImVec2(p.x + text_x, ty), kMuted, note.c_str(), nullptr, text_w);
  ty += note_h - S(3);
  if (!music_error_.empty()) {
    ty += S(5);
    dl->AddText(body_, S(13), ImVec2(p.x + text_x, ty), kRed, music_error_.c_str(), nullptr, text_w);
  }

  // Choose / Change, and back to the Music folder.
  const float bx = below ? p.x + text_x : p.x + full - pad - buttons_w;
  const float by = below ? p.y + pad + text_h + S(10) : p.y + (h - frame_h) / 2;
  ImGui::SetCursorScreenPos(ImVec2(bx, by));
  ImGui::PushID("music");
  if (Button(choose, false, true)) {  // optional: never the page's red button
    // The dialog opens at the folder shown (on a Steam Deck: an SD card is under its devices / removable media).
    std::error_code ec;
    const std::string start = fs::is_directory(folder, ec) ? PathToUtf8(folder) : std::string();
    SDL_ShowOpenFolderDialog(MusicDialogCallback, this, window_, start.empty() ? nullptr : start.c_str(), false);
  }
  if (chosen) {
    ImGui::SameLine(0, S(10));
    if (Button(reset, false, true)) {
      std::string error;
      music_error_.clear();
      if (options_.no_writes || SetMusicFolder(user_config_, "", &error)) {
        music_folder_.clear();
        SDL_Log("music folder: back to the Music folder");
        StartMusicCount();
      } else {
        music_error_ = "The folder couldn't be saved.";
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "music folder: %s", error.c_str());
      }
    }
  }
  ImGui::PopID();
  ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + S(8)));
  ImGui::Dummy(ImVec2(full, 0));
  if (running) Paragraph("FM4ever is running: a change shows the next time it starts.", kYellow);
}
void SetupApp::PageContent() {
  ContentState st;
  bool have;
  {
    std::lock_guard<std::mutex> lock(mu_);
    st = state_;
    have = have_state_;
  }
  Heading("OPTIONAL CONTENT");
  ImGui::Dummy(ImVec2(0, S(2)));
  if (!inventory_error_.empty()) {
    Paragraph("Setup's list of optional content is missing or damaged. Copy FM4ever's files again from the download.", kRed);
    return;
  }
  // Only what is optional: FM4's downloaded packs and the ported cars. The game and Disc 2 are the
  // Required game files step's.
  Paragraph("Expand FM4 with optional content. Setup will convert provided content for use with FM4ever. None of it is "
            "required to play, but is recommended for the full FM4ever experience.", kMuted);
  ImGui::Dummy(ImVec2(0, S(2)));

  // The counts on top.
  int found_packs = 0, not_found = 0, dlc_total = 0, dlc_installed = 0;
  uint64_t found_bytes = 0;
  std::string first_missing;
  int first_missing_hard = 0;
  for (const InstallItem& it : Planned(Scope::kOptional, false)) {
    ++found_packs;
    if (const InventorySource* s = inv_.Find(it.source_id)) found_bytes += s->size;
  }
  // and the new ported cars and tracks the install converts (the card said "Nothing to install" beside "Install 5 cars")
  if (have) {
    const ConvertPlan cars = PlannedCars();
    found_packs += int(cars.cars.size() - cars.update_cars + cars.tracks.size() - cars.update_tracks);
    found_bytes += uint64_t(cars.cars.size() - cars.update_cars) * (cars.cars.empty() ? 0 : cars.install_bytes / cars.cars.size());
    for (const InventoryTrack* t : cars.tracks) found_bytes += st.update_tracks.count(t->key) ? 0 : t->size;
  }
  // and FM4ever's own homespaces: the new ones to install; those with a newer version go with the updates
  const HomespacePlan rooms = have ? PlannedHomespaces() : HomespacePlan{};
  found_packs += int(rooms.install.size() - rooms.update);
  for (const InventoryHomespace* h : rooms.install) {
    found_bytes += !shot_homespace_new_ && st.installed_homespaces.count(h->key) ? 0 : h->size;
  }
  for (const SourceState& ss : st.sources) {
    if (ss.src->game != "fm4" || ss.src->kind != "dlc") continue;
    ++dlc_total;
    dlc_installed += ss.light == Light::kInstalled;
    if (ss.light == Light::kNotFound) {
      ++not_found;
      const int hard = needs_.count(ss.src->id) ? needs_[ss.src->id].hard : 0;
      if (first_missing.empty() || hard > first_missing_hard) {
        first_missing = ss.src->display_name;
        first_missing_hard = hard;
      }
    }
  }
  {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float full = ImGui::GetContentRegionAvail().x;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    struct Chip {
      std::string big, small;
      ImU32 border, big_col;
    };
    std::vector<Chip> chips;
    if (!have) {
      chips.push_back({"Checking\xE2\x80\xA6", std::to_string(scan_files_.load()) + " files looked at", kLine, kText});
    } else {
      chips.push_back({std::to_string(dlc_installed) + " of " + std::to_string(dlc_total),
                       "FM4 DLC installed", kLine, kText});
      chips.push_back({std::to_string(st.ports_installed) + " of " + std::to_string(st.ports_default),
                       "ported cars installed (" + std::to_string(st.ports_off) + " more off by default)", kLine, kText});
      // the ported tracks only: a scenery pack is not a track
      if (st.tracks_total > st.scenery_total) {
        chips.push_back({std::to_string(st.tracks_installed - st.scenery_installed) + " of " +
                             std::to_string(st.tracks_total - st.scenery_total),
                         "ported tracks installed", kLine, kText});
      }
      // installed ports with a newer version that can be updated now, the arcade set's cars among them
      int to_update = int(st.update_ports.size() + st.update_tracks.size());
      uint64_t update_bytes = uint64_t(st.update_ports.size()) * kConvertedCarBytes;
      for (const InventoryTrack& t : inv_.tracks) update_bytes += st.update_tracks.count(t.key) ? t.size : 0;
      if (const int arcade = ArcadeUpdateCars(); arcade > 0) {
        to_update += arcade;
        update_bytes += uint64_t(arcade) * kConvertedCarBytes;
      }
      for (const InventoryHomespace* h : rooms.install) {
        if (!st.installed_homespaces.count(h->key) || shot_homespace_new_) continue;
        ++to_update;
        update_bytes += h->size;
      }
      if (to_update) {
        chips.push_back({std::to_string(to_update) + " to update", SizeText(update_bytes), Rgb(0x6B5A1D), kYellow});
      }
      if (found_packs) {
        chips.push_back({std::to_string(found_packs) + " to install",
                         SizeText(found_bytes), Rgb(0x6B5A1D), kYellow});
      } else if (!to_update) {
        chips.push_back({"Nothing to install", "add packs with the buttons below", kLine, kText});
      }
      if (not_found) {
        chips.push_back({std::to_string(not_found) + " not found",
                         first_missing + (first_missing_hard ? ": " + Plural(first_missing_hard, "ported car waits", "ported cars wait") + " for it" : ""),
                         Rgb(0x6B2A35), kRed});
      }
    }
    // As many chips per row as fit at a readable width; each row as tall as its wrapped text.
    const int n = int(chips.size());
    const int per_row = std::max(1, std::min(n, int((full + S(10)) / (S(140) + S(10)))));
    const int rows = (n + per_row - 1) / per_row;
    float y = p.y;
    for (int row = 0; row < rows; ++row) {
      const int first = row * per_row, count = std::min(per_row, n - first);
      const float cw = (full - S(10) * float(per_row - 1)) / float(per_row);
      float ch = 0;
      for (int k = first; k < first + count; ++k) {
        ch = std::max(ch, S(29) + WrappedHeight(body_, S(12.5f), chips[size_t(k)].small, cw - S(24)) + S(10));
      }
      float x = p.x;
      for (int k = first; k < first + count; ++k) {
        const Chip& c = chips[size_t(k)];
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + cw, y + ch), kPanel, S(8));
        dl->AddRect(ImVec2(x, y), ImVec2(x + cw, y + ch), c.border, S(8));
        dl->AddText(head_, S(18), ImVec2(x + S(12), y + S(5)), c.big_col, Elide(head_, S(18), c.big, cw - S(24)).c_str());
        dl->AddText(body_, S(12.5f), ImVec2(x + S(12), y + S(29)), kMuted, c.small.c_str(), nullptr, cw - S(24));
        x += cw + S(10);
      }
      y += ch + S(8);
    }
    ImGui::Dummy(ImVec2(full, y - p.y - S(2)));
  }

  // The toolbar: Add files / Add folder, the drop hint (only when it has room to say something), and
  // All / Hide installed at the right, on the next line when the page is narrow.
  const bool busy = job_ != Job::kNone;
  if (Button("+  Add files\xE2\x80\xA6", false, !busy)) {
    SDL_ShowOpenFileDialog(FileDialogCallback, this, window_, nullptr, 0, nullptr, true);
  }
  ImGui::SameLine();
  if (Button("Add folder\xE2\x80\xA6", false, !busy)) {
    SDL_ShowOpenFolderDialog(FileDialogCallback, this, window_, nullptr, true);
  }
  {
    ImGui::PushFont(bold_, 15.0f);
    const float pad = S(12) * 2;
    const float right = ImGui::CalcTextSize("All").x + pad + S(10) + ImGui::CalcTextSize("Hide installed").x + pad;
    ImGui::PopFont();
    ImGui::SameLine();
    const float room = ImGui::GetContentRegionAvail().x;
    const float drop_w = room - right - S(10);
    if (drop_w >= S(150)) {
      ImDrawList* dl = ImGui::GetWindowDrawList();
      const ImVec2 p = ImGui::GetCursorScreenPos();
      const float w = drop_w;
      const float h = ImGui::GetFrameHeight();
      // A dashed box.
      for (float x = p.x; x < p.x + w; x += S(10)) {
        dl->AddLine(ImVec2(x, p.y), ImVec2(std::min(x + S(5), p.x + w), p.y), kLine2, S(1.5f));
        dl->AddLine(ImVec2(x, p.y + h), ImVec2(std::min(x + S(5), p.x + w), p.y + h), kLine2, S(1.5f));
      }
      dl->AddLine(ImVec2(p.x, p.y), ImVec2(p.x, p.y + h), kLine2, S(1.5f));
      dl->AddLine(ImVec2(p.x + w, p.y), ImVec2(p.x + w, p.y + h), kLine2, S(1.5f));
      const char* hint = busy && job_ == Job::kScan ? "Looking through the files\xE2\x80\xA6"
                                                    : "or drop packs, discs or 360 drive copies here";
      dl->AddText(body_, S(13), ImVec2(p.x + S(14), p.y + (h - S(17)) / 2), kMuted,
                  Elide(body_, S(13), hint, w - S(28)).c_str());
      ImGui::Dummy(ImVec2(w, h));
      ImGui::SameLine();
    } else if (room < right) {
      ImGui::NewLine();
    }
    // Right-aligned.
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - right));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(S(12), S(8)));
    // "Hide installed" (was "Missing only")
    // is off until something is installed.
    const bool any_installed = have && (st.fm4_installed > 0 || st.ports_installed > 0 || !st.installed_homespaces.empty());
    if (!any_installed) missing_only_ = false;
    if (Button("All", !missing_only_)) missing_only_ = false;
    ImGui::SameLine(0, S(10));
    if (Button("Hide installed", missing_only_, any_installed)) missing_only_ = true;
    if (!any_installed && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("Nothing is installed yet");
    }
    ImGui::PopStyleVar();
  }
  ImGui::Dummy(ImVec2(0, S(4)));
  // The tabs (their pick B): FM4's own downloads, one per ported
  // game, and Extras for FM4ever's own content (the homespaces,
  // the arcade cars' update). Each tab says what it holds and
  // what waits there; the list shows the open tab's rows only.
  struct Tab {
    std::string key, label, line;
    std::string short_line;  // when `line` doesn't fit the tab (its counts only)
    int waiting = 0;      // to install or update (yellow)
    int missing = 0;      // not found, or cars waiting for an FM4 pack (red)
    bool all_in = false;  // something installed, nothing waiting or missing
  };
  std::vector<Tab> tabs;
  if (have) {
    const std::string dot = " \xC2\xB7 ";
    {
      Tab t{"fm4", GameShortName("fm4")};
      int in = 0, total = 0;
      for (const SourceState& ss : st.sources) {
        if (ss.src->game != "fm4" || ss.src->kind != "dlc") continue;
        ++total;
        in += ss.light == Light::kInstalled;
        t.waiting += ss.light == Light::kFound;
        t.missing += ss.light == Light::kNotFound;
      }
      t.line = t.short_line = std::to_string(in) + " of " + std::to_string(total) + " DLC";
      if (t.waiting) t.line += dot + std::to_string(t.waiting) + " to install";
      t.all_in = in > 0 && !t.waiting && !t.missing;
      tabs.push_back(t);
    }
    const ConvertPlan plan = PlannedCars();
    for (const char* game : {"fm1", "fm3", "fh1", "fh2", "fh2ff", "fm2023"}) {
      std::vector<const SourceState*> rows;
      int def = 0, inst = 0, waiting_for_pack = 0;
      bool any_source = false;
      for (const SourceState& ss : st.sources) {
        if (ss.src->game != game || !IsPortSourceRow(*ss.src)) continue;
        rows.push_back(&ss);
        def += ss.ports_default;
        inst += ss.ports_installed;
        // only a provided row's cars wait for a pack (a game not added says "Not provided", not a red count)
        if (ss.light != Light::kNotProvided) waiting_for_pack += ss.ports_waiting;
        any_source |= ss.light != Light::kNotProvided;
      }
      if (rows.empty()) continue;
      int real = 0, real_in = 0, tracks_in = 0;  // the tracks once each, without the scenery packs for the texts
      for (const InventoryTrack& tr : inv_.tracks) {
        if (std::none_of(rows.begin(), rows.end(), [&](const SourceState* s) { return tr.IsRow(s->src->id); })) continue;
        const bool in = st.installed_tracks.count(tr.key) > 0;
        tracks_in += in;
        if (any_source) waiting_for_pack += st.waiting_tracks.count(tr.key) > 0;
        if (!tr.scenery()) {
          ++real;
          real_in += in;
        }
      }
      Tab t{game, GameShortName(game)};
      for (const InventoryPort* c : plan.cars) t.waiting += c->game == game;
      for (const InventoryTrack* tr : plan.tracks) t.waiting += tr->game == game;
      t.missing = waiting_for_pack;
      std::vector<std::string> parts;
      if (!any_source) {
        if (def || !real) parts.push_back(Plural(def, "car", "cars"));
        if (real) parts.push_back(Plural(real, "track", "tracks"));
        t.short_line = parts[0] + (parts.size() > 1 ? ", " + parts[1] : std::string());
        t.line = "Not provided" + dot + t.short_line;
      } else {
        if (def || !real) parts.push_back(std::to_string(inst) + " of " + Plural(def, "car", "cars"));
        if (real) parts.push_back(std::to_string(real_in) + " of " + Plural(real, "track", "tracks"));
        for (size_t k = 0; k < parts.size(); ++k) t.line += (k ? dot : std::string()) + parts[k];
        t.short_line = parts[0];
        if (t.waiting) t.line += dot + std::to_string(t.waiting) + " to install";
      }
      t.all_in = any_source && inst + tracks_in > 0 && !t.waiting && !t.missing;
      tabs.push_back(t);
    }
    {
      Tab t{"extras", "Extras"};
      int total = 0, in = 0;
      for (const InventoryHomespace& h : inv_.homespaces) {
        if (!HomespaceOffered(h)) continue;
        ++total;
        const bool on = !shot_homespace_new_ && st.installed_homespaces.count(h.key) > 0;
        in += on;
        const bool sources_in = std::all_of(h.needs.begin(), h.needs.end(), [&](const std::string& id) {
          const SourceState* s = st.Find(id);
          return s && s->light == Light::kInstalled;
        });
        t.missing += !on && !sources_in;  // its sources not installed (Disc 1)
      }
      const int arcade = ArcadeUpdateCars();
      if (total || arcade > 0) {
        t.waiting = int(rooms.install.size()) + std::max(arcade, 0);
        t.line = t.short_line = total ? std::to_string(in) + " of " + Plural(total, "homespace", "homespaces") : std::string("Arcade cars");
        if (t.waiting) t.line += dot + std::to_string(t.waiting) + " to install";
        t.all_in = in > 0 && !t.waiting && !t.missing;
        tabs.push_back(t);
      }
    }
    // Which tab is open: --shots' own; else the first with something to do, once (the player's clicks then rule);
    // a tab that went away (Extras with nothing in it) gives way to the first.
    auto has = [&](const std::string& k) {
      return std::any_of(tabs.begin(), tabs.end(), [&](const Tab& t) { return t.key == k; });
    };
    const char* shot_tab = shot_fm3_ ? "fm3" : shot_fm1_ ? "fm1" : shot_fm2023_ ? "fm2023" : shot_homespace_new_ ? "extras" : nullptr;
    if (shot_tab && has(shot_tab)) {
      content_tab_ = shot_tab;
    } else if (!content_tab_chosen_ || options_.no_writes || !has(content_tab_)) {
      content_tab_ = tabs.front().key;
      for (const Tab& t : tabs) {
        if (t.waiting || t.missing) {
          content_tab_ = t.key;
          break;
        }
      }
      content_tab_chosen_ = true;
    }
  }
  // The open tab's span over the list's top edge: the list's
  // top border breaks there, so tab and list are one. Only when
  // the tabs fit in one row: wrapped onto more rows they stay
  // separate cards, in their own order, apart from the list.
  float open_x0 = 0, open_x1 = 0;
  bool joined_tabs = false;
  if (!tabs.empty()) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float full = ImGui::GetContentRegionAvail().x;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float gap = S(6), h = std::round(S(58));
    const int n = int(tabs.size());
    auto mark_w = [&](int count) {
      return count ? std::max(S(22), bold_->CalcTextSizeA(S(12.5f), FLT_MAX, 0, std::to_string(count).c_str()).x + S(14))
                   : S(18);
    };
    // As many tabs a row as fit at a readable width (two rows in a small window), all one width: each name whole at
    // the smallest title size at least, beside its marks.
    float min_w = S(128);
    for (const Tab& t : tabs) {
      float marks = 0;
      if (t.missing) marks += mark_w(t.missing) + S(6);
      if (t.waiting) marks += mark_w(t.waiting) + S(6);
      if (!t.waiting && !t.missing) marks += S(18) + S(6);
      min_w = std::max(min_w, S(14) + head_->CalcTextSizeA(S(14), FLT_MAX, 0, t.label.c_str()).x + marks + S(12) + S(1));
    }
    const int per_row = std::max(1, std::min(n, int((full + gap) / (std::ceil(min_w) + gap))));
    const int rows = (n + per_row - 1) / per_row;
    joined_tabs = rows == 1;
    // One row: top corners rounded, bottom open (a tab's bottom edge is the list's top border).
    const float rt = S(7);
    auto outline = [&](const ImVec2& a, const ImVec2& b, ImU32 col) {
      dl->PathLineTo(ImVec2(a.x + 0.5f, b.y));
      dl->PathArcToFast(ImVec2(a.x + 0.5f + rt, a.y + 0.5f + rt), rt, 6, 9);
      dl->PathArcToFast(ImVec2(b.x - 0.5f - rt, a.y + 0.5f + rt), rt, 9, 12);
      dl->PathLineTo(ImVec2(b.x - 0.5f, b.y));
      dl->PathStroke(col, ImDrawFlags_None, 1.0f);
    };
    for (int k = 0; k < n; ++k) {
      const Tab& t = tabs[size_t(k)];
      const int row = k / per_row, col = k % per_row;
      // on whole pixels, so the outlines stay sharp
      const float step = (full - gap * float(per_row - 1)) / float(per_row) + gap;
      const float x0 = std::round(p.x + float(col) * step), y0 = p.y + float(row) * (h + gap);
      const float cw = (col == per_row - 1 ? p.x + full : std::round(p.x + float(col + 1) * step - gap)) - x0;
      const bool on = t.key == content_tab_;
      ImGui::SetCursorScreenPos(ImVec2(x0, y0));
      ImGui::PushID(k);
      if (ImGui::InvisibleButton("##tab", ImVec2(cw, h)) && !on) {
        content_tab_ = t.key;
        content_tab_chosen_ = true;
        open_["g." + (t.key == "fm4" ? std::string("dlc") : t.key == "extras" ? std::string("homespaces") : t.key)] = true;
      }
      const bool hovered = ImGui::IsItemHovered();
      ImGui::PopID();
      // One row: the open tab has the list's header color and outline and no bottom edge, running into the list below.
      // More rows: cards rounded all round, the open one with its red top only.
      const ImVec2 a(x0, y0), b(x0 + cw, y0 + h);
      const ImU32 edge_col = t.waiting ? Rgb(0x6B5A1D) : t.missing ? Rgb(0x6B2A35) : kLine;
      dl->AddRectFilled(a, b, on ? kGroup : hovered ? kSelected : kPanel, rt,
                        joined_tabs ? ImDrawFlags_RoundCornersTop : ImDrawFlags_RoundCornersAll);
      if (joined_tabs) outline(a, b, on ? kLine : edge_col);
      else if (!on) dl->AddRect(a, b, edge_col, rt);
      if (on) {
        dl->AddRectFilled(a, ImVec2(b.x, y0 + S(3)), kAccent, rt, ImDrawFlags_RoundCornersTop);
        if (joined_tabs) {
          open_x0 = x0;
          open_x1 = x0 + cw;
        }
      }
      // The marks at the top right: to install (yellow), missing (red), else all in (a tick) or nothing yet (a dash).
      float mx = x0 + cw - S(12);
      const float cy = y0 + S(21);
      auto pill = [&](int count, ImU32 col) {
        const float w = mark_w(count);
        mx -= w;
        dl->AddRectFilled(ImVec2(mx, cy - S(10)), ImVec2(mx + w, cy + S(10)), col, S(10));
        const std::string s = std::to_string(count);
        const ImVec2 ts = bold_->CalcTextSizeA(S(12.5f), FLT_MAX, 0, s.c_str());
        dl->AddText(bold_, S(12.5f), ImVec2(mx + (w - ts.x) / 2, cy - ts.y / 2), Rgb(0x141414), s.c_str());
        mx -= S(6);
      };
      if (t.missing) pill(t.missing, kRed);
      if (t.waiting) pill(t.waiting, kYellow);
      if (!t.waiting && !t.missing) {
        const ImU32 col = t.all_in ? kGreen : kNotProvided;
        const ImVec2 c(mx - S(9), cy);
        dl->AddCircle(c, S(8), col, 0, S(1.8f));
        if (t.all_in) {
          const ImVec2 pts[3] = {ImVec2(c.x - S(4), c.y), ImVec2(c.x - S(1), c.y + S(3.5f)), ImVec2(c.x + S(4.5f), c.y - S(3.5f))};
          dl->AddPolyline(pts, 3, col, ImDrawFlags_None, S(1.8f));
        } else {
          dl->AddLine(ImVec2(c.x - S(4), c.y), ImVec2(c.x + S(4), c.y), col, S(1.8f));
        }
        mx -= S(18) + S(6);
      }
      const float title_room = mx - (x0 + S(14));
      // A name too long for a narrow tab ("FH2 F&F (360)") gets a little smaller first, on the same baseline.
      // (measured at each size: glyph widths don't scale exactly)
      float title_px = S(18);
      while (title_px > S(14) && head_->CalcTextSizeA(title_px, FLT_MAX, 0, t.label.c_str()).x > title_room) {
        title_px -= S(0.5f);
      }
      dl->AddText(head_, title_px, ImVec2(x0 + S(14), y0 + S(9) + (S(18) - title_px) * 0.8f),
                  on ? kText : (t.waiting || t.missing) ? kFm4Grey : kMuted,
                  Elide(head_, title_px, t.label, title_room).c_str());
      const bool fits = body_->CalcTextSizeA(S(12.5f), FLT_MAX, 0, t.line.c_str()).x <= cw - S(28);
      dl->AddText(body_, S(12.5f), ImVec2(x0 + S(14), y0 + S(35)),
                  t.waiting ? kYellow : t.missing ? kRed : on ? kMuted : kDim,
                  Elide(body_, S(12.5f), fits ? t.line : t.short_line, cw - S(28)).c_str());
    }
    ImGui::SetCursorScreenPos(p);
    if (joined_tabs) {
      // No spacing after the tabs: the list starts at their bottom edge.
      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0));
      ImGui::Dummy(ImVec2(full, h));
      ImGui::PopStyleVar();
    } else {
      ImGui::Dummy(ImVec2(full, float(rows) * h + float(rows - 1) * gap + S(6)));
    }
  }
  // The list.
  ImGui::PushStyleColor(ImGuiCol_ChildBg, kRow);
  ImGui::PushStyleColor(ImGuiCol_Border, kLine);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  // At least a few rows tall: on a short window the page scrolls instead of the list collapsing.
  ImGui::BeginChild("##list", ImVec2(0, std::max(ImGui::GetContentRegionAvail().y, S(250))), ImGuiChildFlags_Borders);
  if (joined_tabs) {
    // Under the tabs: square top corners (the end tabs sit on them) and no top border under the open tab. Drawn over
    // the list's own border, before its rows (which cover the corners' insides).
    ImDrawList* ldl = ImGui::GetWindowDrawList();
    const ImVec2 lp = ImGui::GetWindowPos(), ls = ImGui::GetWindowSize();
    const float r = ImGui::GetStyle().ChildRounding, top = lp.y, left = lp.x, right = lp.x + ls.x;
    ldl->PushClipRect(lp, ImVec2(right, lp.y + ls.y), false);
    for (int side = 0; side < 2; ++side) {
      const float edge = side ? right : left, dir = side ? -1.0f : 1.0f;
      // the round corner's outside, filled from the square corner: a fan from the side edge, along an arc a little
      // inside the border's, to the top edge
      const ImVec2 c(edge + dir * r, top + r);
      const int steps = 8;
      auto at = [&](int j) {
        if (j < 0) return ImVec2(edge, top + r);
        if (j > steps) return ImVec2(edge + dir * r, top);
        const float ang = IM_PI * (1.0f + 0.5f * float(j) / float(steps));  // 180..270 degrees: the top-left quarter
        return ImVec2(c.x + dir * std::cos(ang) * (r - 3.0f), c.y + std::sin(ang) * (r - 3.0f));
      };
      // without anti-aliasing, so the triangles meet with no seams (the border would show through the fringes)
      const ImDrawListFlags fill_flags = ldl->Flags;
      ldl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
      for (int j = -1; j <= steps; ++j) ldl->AddTriangleFilled(ImVec2(edge, top), at(j), at(j + 1), kRow);
      ldl->Flags = fill_flags;
      // (AddLine adds half a pixel itself: these land on the border's own pixels)
      const float x = side ? right - 1.0f : left;
      ldl->AddLine(ImVec2(x, top), ImVec2(x, top + r + 1.0f), kLine);
      const bool open_here = open_x1 > open_x0 && (side ? open_x1 >= right - 0.5f : open_x0 <= left + 0.5f);
      if (!open_here) ldl->AddLine(ImVec2(edge - float(side), top), ImVec2(edge + dir * (r + 1.0f), top), kLine);
    }
    // the seam under the open tab, in its color, between its side lines
    if (open_x1 > open_x0) ldl->AddRectFilled(ImVec2(open_x0 + 1.0f, top - 1.0f), ImVec2(open_x1 - 1.0f, top + 1.0f), kGroup);
    ldl->PopClipRect();
  }
  if (have) {
    auto rows_of = [&](auto pred) {
      std::vector<const SourceState*> out;
      for (const SourceState& ss : st.sources) {
        if (pred(*ss.src)) out.push_back(&ss);
      }
      return out;
    };
    auto counts = [](const std::vector<const SourceState*>& rows, int& g, int& y, int& r) {
      g = y = r = 0;
      for (const SourceState* s : rows) {
        g += s->light == Light::kInstalled;
        y += s->light == Light::kFound;
        r += s->light == Light::kNotFound;
      }
    };
    auto fm4_group = [&](const char* key, const char* title, const char* tag, bool required,
                         std::vector<const SourceState*> rows, const std::string& extra) {
      int g, y, r;
      counts(rows, g, y, r);
      const std::string count = std::to_string(g) + " of " + std::to_string(rows.size()) + " installed" + extra;
      std::vector<std::string> tick_ids;
      for (const SourceState* s : rows) {
        if (Installable(*s)) tick_ids.push_back(s->src->id);
      }
      GroupHeader(key, title, tag, required, count, g, y, r, int(rows.size()), tick_ids);
      if (!open_[key]) return;
      // Rows that need the player first, then by offer.
      std::stable_sort(rows.begin(), rows.end(), [](const SourceState* a, const SourceState* b) {
        auto rank = [](Light l) { return l == Light::kNotFound ? 0 : l == Light::kFound ? 1 : 2; };
        return rank(a->light) < rank(b->light);
      });
      int i = 0;
      for (const SourceState* s : rows) {
        if (missing_only_ && s->light == Light::kInstalled) continue;
        SourceRow(*s, false, i++);
      }
    };
    // FM4ever's own homespaces: one row each, ticked by default; only with their kits beside setup (on Extras)
    if (content_tab_ == "extras") {
      std::vector<const InventoryHomespace*> rooms_shown;
      for (const InventoryHomespace& h : inv_.homespaces) {
        if (HomespaceOffered(h)) rooms_shown.push_back(&h);
      }
      if (!rooms_shown.empty()) {
        int g = 0, y = 0, r = 0;
        std::vector<std::string> tick_ids;
        for (const InventoryHomespace* h : rooms_shown) {
          const bool in = !shot_homespace_new_ && st.installed_homespaces.count(h->key) > 0;
          const bool sources_in = std::all_of(h->needs.begin(), h->needs.end(), [&](const std::string& id) {
            const SourceState* s = st.Find(id);
            return s && s->light == Light::kInstalled;
          });
          g += in;
          y += !in && sources_in;
          r += !in && !sources_in;
          if (in || sources_in) tick_ids.push_back(HomespaceTick(*h));
        }
        const std::string count = std::to_string(g) + " of " + std::to_string(rooms_shown.size()) + " installed";
        GroupHeader("g.homespaces", "Homespaces", nullptr, false, count, g, y, r, int(rooms_shown.size()), tick_ids);
        if (open_["g.homespaces"]) {
          int i = 0;
          for (const InventoryHomespace* h : rooms_shown) {
            const bool in = !shot_homespace_new_ && st.installed_homespaces.count(h->key) > 0;
            if (missing_only_ && in && !st.behind_homespaces.count(h->key) && !unticked_.count(HomespaceTick(*h))) continue;
            HomespaceRow(*h, st, i++);
          }
        }
      }
    }
    if (content_tab_ == "fm4") {
      fm4_group("g.dlc", "FM4 downloadable content", nullptr, false,
                rows_of([](const InventorySource& s) { return s.kind == "dlc" && s.game == "fm4"; }), "");
    }

    // A user folder too deep for the converter (kMaxConvertUserPath): said once, above the ported
    // cars, before anything is staged (on each ported game's tab).
    if (content_tab_ != "fm4" && content_tab_ != "extras" && ConvertPathTooLong(layout_)) {
      ImDrawList* ndl = ImGui::GetWindowDrawList();
      const ImVec2 p = ImGui::GetCursorScreenPos();
      const float w = ImGui::GetContentRegionAvail().x;
      // Wrapped, not cut short: the advice must stay readable in a narrow window.
      const char* head = "The ported cars and tracks can't be converted in this folder: its path is too long.";
      const char* advice = "Move FM4ever to a shorter folder, such as C:\\Games\\FM4ever, and run setup again.";
      const float x = p.x + S(44), right = p.x + w - S(14);
      const float head_h = WrappedHeight(bold_, S(14), head, right - x);
      const float advice_h = WrappedHeight(body_, S(12.5f), advice, right - x);
      const float h = S(6) + head_h + S(3) + advice_h + S(8);
      ndl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), kRow);
      ndl->AddText(bold_, S(14), ImVec2(x, p.y + S(6)), kRed, head, nullptr, right - x);
      ndl->AddText(body_, S(12.5f), ImVec2(x, p.y + S(6) + head_h + S(3)), kMuted, advice, nullptr, right - x);
      ImGui::Dummy(ImVec2(w, h));
    }
    for (const char* game : {"fm3", "fm1", "fh1", "fh2", "fh2ff", "fm2023"}) {
      if (content_tab_ != game) continue;  // the open tab's game only
      const std::string key = std::string("g.") + game;
      std::vector<const SourceState*> rows =
          rows_of([&](const InventorySource& s) { return s.game == game && IsPortSourceRow(s); });
      int def = 0, inst = 0, waiting = 0, off = 0, tracks = 0, tracks_in = 0, tracks_waiting = 0;
      int real = 0, real_in = 0;           // the tracks without the scenery packs, for the texts
      std::vector<std::string> scenery;    // and those, by name
      bool any_source = false;
      for (const SourceState* s : rows) {
        def += s->ports_default;
        inst += s->ports_installed;
        waiting += s->ports_waiting;
        off += s->ports_off;
        any_source |= s->light != Light::kNotProvided;
      }
      // the tracks once each, though one may be on two rows
      for (const InventoryTrack& t : inv_.tracks) {
        if (std::none_of(rows.begin(), rows.end(), [&](const SourceState* s) { return t.IsRow(s->src->id); })) continue;
        ++tracks;
        tracks_in += int(state_.installed_tracks.count(t.key));
        tracks_waiting += int(state_.waiting_tracks.count(t.key));
        if (t.scenery()) {
          scenery.push_back(t.name);
        } else {
          ++real;
          real_in += int(state_.installed_tracks.count(t.key));
        }
      }
      // FM3's group offers the ported tracks too: "Ported cars and tracks from ...".
      // (FM1's group has only a track: "0 of 1 track")
      std::string count = std::to_string(inst) + " of " + std::to_string(def) + " cars";
      if (real && !def) count = std::to_string(real_in) + " of " + std::to_string(real) + (real == 1 ? " track" : " tracks");
      else if (real) count += " \xC2\xB7 " + std::to_string(real_in) + " of " + std::to_string(real) + " tracks";
      if (off) count += " \xC2\xB7 " + std::to_string(off) + " off by default";
      // installed ports with a newer version that can be updated now
      int to_update = 0;
      for (const SourceState* s : rows) to_update += s->ports_update;
      for (const InventoryTrack& t : inv_.tracks) {
        if (state_.update_tracks.count(t.key) &&
            std::any_of(rows.begin(), rows.end(), [&](const SourceState* s) { return t.IsRow(s->src->id); })) {
          ++to_update;
        }
      }
      if (to_update) count += " \xC2\xB7 " + std::to_string(to_update) + " to update";
      if (!any_source) {
        // "93 cars, 4 tracks and scenery need it": a scenery pack not counted; its full name would push the group's
        // title out at large text in a small window (its rows name it)
        std::vector<std::string> parts;
        if (def || !real) parts.push_back(Plural(def, "car", "cars"));
        if (real) parts.push_back(Plural(real, "track", "tracks"));
        if (!scenery.empty()) parts.push_back("scenery");
        count = "Not provided \xC2\xB7 " + ListText(parts) +
                (parts.size() == 1 && (def == 1 || (!def && real == 1)) ? " needs it" : " need it");
      }
      std::vector<std::string> tick_ids;
      for (const SourceState* s : rows) {
        if (Installable(*s)) tick_ids.push_back(s->src->id);
      }
      if (shot_fm3_ && std::string(game) == "fm3") ImGui::SetScrollHereY(0.0f);  // --shots "content-fm3"
      if (shot_fm1_ && std::string(game) == "fm1") ImGui::SetScrollHereY(0.0f);  // --shots "content-fm1"
      // --shots "content-fm2023": the group open at the list's end (the last group: its rows in view)
      if (shot_fm2023_ && !shot_end_ && std::string(game) == "fm2023") ImGui::SetScrollHereY(0.0f);
      GroupHeader(key, std::string(!def && tracks ? "Ported tracks from " : tracks ? "Ported cars and tracks from " : "Ported cars from ") + GameName(game) +
                      (std::string(game) == "fm1" ? " (2005)" : ""),
                  "OPTIONAL", false, count, inst + tracks_in, 0, waiting + tracks_waiting, def + tracks, tick_ids);
      if (!open_[key]) continue;
      // Installed sources fold into one line; click it to show them (a title update too, which has none of its own).
      std::vector<const SourceState*> folded, shown;
      for (const SourceState* s : rows) {
        const bool done = s->light == Light::kInstalled && s->ports_waiting == 0 && s->tracks_waiting == 0 &&
                          (s->ports_installed + s->tracks_installed > 0 || s->src->kind == "title_update");
        (done && !open_[key + ".fold"] ? folded : shown).push_back(s);
      }
      int i = 0;
      for (const SourceState* s : shown) {
        if (missing_only_ && s->light == Light::kInstalled && s->ports_waiting == 0 && s->tracks_waiting == 0) continue;
        SourceRow(*s, true, i++);
      }
      if (!folded.empty() && !missing_only_) {
        std::string names;
        int cars = 0, done_tracks = 0;
        for (size_t k = 0; k < folded.size(); ++k) {
          names += (k ? ", " : "") + inv_.RowName(*folded[k]->src);
          cars += folded[k]->ports_installed;
        }
        // each installed track once, though it may be on two folded rows
        for (const InventoryTrack& t : inv_.tracks) {
          const bool on = std::any_of(folded.begin(), folded.end(), [&](const SourceState* s) { return t.IsRow(s->src->id); });
          done_tracks += on && state_.installed_tracks.count(t.key) ? 1 : 0;
        }
        std::string adds = cars ? Plural(cars, "car", "cars") : std::string();
        if (done_tracks) adds += (adds.empty() ? "" : ", ") + Plural(done_tracks, "track", "tracks");
        if (SummaryRow(names, "all installed \xC2\xB7 click to show them", adds, int(folded.size()), i++)) {
          open_[key + ".fold"] = true;
        }
      }
    }
    // The arcade cars are installed silently, with no row; only a newer version of the set shows, as one line
    // with the same tick and button as the ported cars' rows, and only once it can be made (on Extras).
    if (content_tab_ == "extras") ArcadeUpdateRow();
  }
  // --shots: "-end" screens show the list's end too (the ported cars' and tracks' groups)
  if (shot_end_ && !shot_fm3_) ImGui::SetScrollY(ImGui::GetScrollMaxY());  // "content-fm3-end": the page only
  else if (options_.no_writes && !shot_fm3_ && !shot_fm1_ && !shot_fm2023_) ImGui::SetScrollY(0);
  ImGui::EndChild();
  ImGui::PopStyleVar(2);
  ImGui::PopStyleColor(2);
}

void SetupApp::PageProgress() {
  InstallProgress p;
  std::vector<InstallItem> items;
  std::vector<LineState> lines;
  {
    std::lock_guard<std::mutex> lock(mu_);
    p = install_progress_;
    items = install_items_;
    lines = line_state_;
  }
  if (lines.size() != items.size()) lines.assign(items.size(), LineState{});
  // The lines that run side by side: each running one is marked, with its own words at its right.
  const bool lines_started = std::any_of(lines.begin(), lines.end(), [](const LineState& s) { return s.state != 0; });
  bool code_running = false, others_running = false;
  for (size_t k = 0; k < items.size(); ++k) {
    if (!items[k].source_id.empty() || lines[k].state != 1) continue;
    (items[k].display_name == kGameCodeLine ? code_running : others_running) = true;
  }
  Heading("INSTALLING");
  ImGui::Dummy(ImVec2(0, S(2)));
  const bool building = p.current == kGameCodeLine;
  const bool tracks = p.current.rfind("Ported tracks", 0) == 0 || p.current.rfind("Building ", 0) == 0 ||
                      (p.current.rfind("Installing ", 0) == 0 && convert_tracks_ > 0);
  // a track with a long build says so while it builds (FM1's Tokyo Circuit)
  std::string long_build;
  for (const InventoryTrack& t : inv_.tracks) {
    if (!t.note.empty() && p.current == "Building " + t.name) {
      // "takes about 3 minutes and 4 GB of memory to build" (the row's words) reads "This takes about ... memory."
      std::string note = t.note;
      const std::string tail = " to build";
      if (note.size() > tail.size() && note.compare(note.size() - tail.size(), tail.size(), tail) == 0)
        note.erase(note.size() - tail.size());
      long_build = "Building " + t.name + " from your " + GameName(t.game) + " disc. This " + note + ".";
    }
  }
  bool converting = building || tracks || p.current.rfind("Ported cars", 0) == 0 ||
                    p.current.rfind("Converting", 0) == 0 || p.current == kLogosLine;
  bool with_update = true;  // a disc with the update built in: from Disc 1 alone
  std::string room_line;    // FM4ever's own homespaces' line, when queued
  {
    std::lock_guard<std::mutex> lock(mu_);
    with_update = state_.NeedsUpdate();
    room_line = homespace_line_;
  }
  std::string room_text;
  for (const InventoryHomespace& h : inv_.homespaces) {
    if (p.current == h.name) room_text = "Putting " + h.name + " together from your Disc 1.";
    if (p.current == "Removing " + h.name) room_text = "Removing " + h.name + ".";
  }
  converting = converting || !room_text.empty();  // a room's line: no byte counts
  Paragraph(code_running && others_running
                ? std::string("Recompiling FM4's game code and converting ported content. This can take a bit "
                              "depending on the speed of your PC.")
            : building ? std::string("Recompiling FM4's game code for this PC. This takes a few minutes and keeps "
                                     "the PC busy.")
            : p.current == kLogosLine ? std::string("Making the manufacturer logos and career opponents from your "
                                                    "game files.")
            : p.current == kNamesLine ? (room_line.empty() ? std::string("Updating car names and career opponents "
                                                                         "for the new packs.")
                                                           : std::string("Updating the game's lists of names."))
            : !room_text.empty() ? room_text
            : !long_build.empty() ? long_build
            : tracks     ? "Building ported tracks from your discs and packs."
            : converting ? "Converting ported cars from your discs and packs."
                         : "Each item is checked as it is copied in.",
            kMuted);
  ImGui::Dummy(ImVec2(0, S(6)));
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 o = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  // Two rows (a label with its numbers at the right, then a bar); the numbers go under the label when
  // both don't fit on one line.
  const size_t shown_index = std::min(p.index + 1, std::max<size_t>(p.count, 1));
  // With ported cars in the queue its lines are items, not all packages; a car's conversion has no
  // byte count worth showing (its bar is the cars done).
  const bool queued = convert_cars_ > 0 || convert_tracks_ > 0 || code_building_ || !room_line.empty();
  const std::string overall_nums = std::string(queued ? "item " : "package ") + std::to_string(shown_index) +
                                   " of " + std::to_string(p.count) +
                                   // with the game code, cars or tracks queued the totals are time, not sizes
                                   (converting || queued
                                        ? std::string()
                                        : " \xC2\xB7 " + SizeText(p.overall_done) + " of " + SizeText(p.overall_total));
  const std::string current_nums = (p.phase.empty() ? std::string("starting") : p.phase) +
                                   (converting ? std::string()
                                               : " \xC2\xB7 " + SizeText(p.current_done) + " of " + SizeText(p.current_total));
  std::string current = p.current;
  for (char& c : current) c = char(std::toupper(static_cast<unsigned char>(c)));
  const float inner = w - S(40);
  auto nums_w = [&](const std::string& s) { return body_->CalcTextSizeA(S(13.5f), FLT_MAX, 0, s.c_str()).x; };
  const float overall_label_w = head_->CalcTextSizeA(S(16), FLT_MAX, 0, "OVERALL").x;
  const bool overall_two = overall_label_w + S(20) + nums_w(overall_nums) > inner;
  const bool current_two = S(160) + S(20) + nums_w(current_nums) > inner;
  const float line = S(16) * 1.3f;
  float y = S(16);
  struct Row {
    float label_y, nums_y, bar_y;
  } rows[2];
  for (int k = 0; k < 2; ++k) {
    const bool two = k == 0 ? overall_two : current_two;
    rows[k].label_y = y;
    rows[k].nums_y = two ? y + line + S(2) : y + S(1);
    rows[k].bar_y = (two ? rows[k].nums_y + line : y + line) + S(6);
    y = rows[k].bar_y + (k == 0 ? S(14) : S(10)) + S(16);
  }
  const float h = y;
  dl->AddRectFilled(o, ImVec2(o.x + w, o.y + h), kPanel, S(10));
  dl->AddRect(o, ImVec2(o.x + w, o.y + h), kLine, S(10));
  auto bar = [&](float by, float frac, ImU32 col, float bh) {
    const ImVec2 a(o.x + S(20), o.y + by), b(o.x + w - S(20), o.y + by + bh);
    dl->AddRectFilled(a, b, Rgb(0x060606), bh / 2);
    if (frac > 0) dl->AddRectFilled(a, ImVec2(a.x + (b.x - a.x) * std::min(frac, 1.0f), b.y), col, bh / 2);
  };
  auto nums = [&](float ny, bool two, const std::string& s) {
    const std::string shown = Elide(body_, S(13.5f), s, inner);
    const float x = two ? o.x + S(20) : o.x + w - S(20) - nums_w(shown);
    dl->AddText(body_, S(13.5f), ImVec2(x, o.y + ny), kMuted, shown.c_str());
  };
  dl->AddText(head_, S(16), ImVec2(o.x + S(20), o.y + rows[0].label_y), kText, "OVERALL");
  nums(rows[0].nums_y, overall_two, overall_nums);
  bar(rows[0].bar_y, p.overall_total ? float(double(p.overall_done) / double(p.overall_total)) : 0.0f, kAccent, S(14));
  const float name_w = current_two ? inner : inner - S(20) - nums_w(current_nums);
  dl->AddText(head_, S(16), ImVec2(o.x + S(20), o.y + rows[1].label_y), kText, Elide(head_, S(16), current, name_w).c_str());
  nums(rows[1].nums_y, current_two, current_nums);
  bar(rows[1].bar_y, p.current_total ? float(double(p.current_done) / double(p.current_total)) : 0.0f, kFm4Grey, S(10));
  ImGui::Dummy(ImVec2(w, h + S(14)));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, kRow);
  ImGui::PushStyleColor(ImGuiCol_Border, kLine);
  ImGui::BeginChild("##queue", ImVec2(0, 0), ImGuiChildFlags_Borders);
  ImDrawList* ql = ImGui::GetWindowDrawList();
  for (size_t i = 0; i < items.size(); ++i) {
    const ImVec2 r = ImGui::GetCursorScreenPos();
    const float rw = ImGui::GetContentRegionAvail().x;
    const float rh = S(35);
    const bool line = items[i].source_id.empty() && lines_started;
    const bool done = line ? lines[i].state == 2 : i < p.index;
    const bool cur = line ? lines[i].state == 1 : i == p.index;
    if (cur) ql->AddRectFilled(r, ImVec2(r.x + rw, r.y + rh), kSelected);
    ql->AddLine(ImVec2(r.x, r.y + rh - 1), ImVec2(r.x + rw, r.y + rh - 1), kLine);
    const ImVec2 c(r.x + S(24), r.y + rh / 2);
    if (done) DrawGlyphCircle(ql, c, S(10), kGreen, Glyph::kCheck, true);
    else if (cur) DrawGlyphCircle(ql, c, S(10), kFm4Grey, Glyph::kPlay, true);
    else DrawGlyphCircle(ql, c, S(10), kDim, Glyph::kDot, false);
    // The item's own size from the inventory, never its bytes: those are the
    // work that weighs the overall bar (Disc 1's image read for the check,
    // then its files copied: "16 GB"; the game code's and the cars' are time).
    const InventorySource* src = items[i].source_id.empty() ? nullptr : inv_.Find(items[i].source_id);
    // a line running beside the current one: its own progress words instead
    const std::string sz = cur && line && i != p.index ? lines[i].phase : src && src->size ? SizeText(src->size) : "";
    const ImVec2 ts = body_->CalcTextSizeA(S(13.5f), FLT_MAX, 0, sz.c_str());
    ql->AddText(bold_, S(14), ImVec2(r.x + S(48), r.y + S(8)), done || cur ? kText : kMuted,
                Elide(bold_, S(14), items[i].display_name, rw - S(48) - ts.x - S(28)).c_str());
    ql->AddText(body_, S(13.5f), ImVec2(r.x + rw - S(14) - ts.x, r.y + S(8)), kMuted, sz.c_str());
    ImGui::Dummy(ImVec2(rw, rh));
    // The list follows the install: when a new line starts, it scrolls into view (the
    // current line sat just below the list's edge, only its top showing - "weird
    // horizontal scroll bar"). Only on a change, so the player can still scroll by hand.
    if (cur && i == p.index && queue_scrolled_ != i) {
      ImGui::SetScrollHereY(1.0f);
      queue_scrolled_ = i;
    }
  }
  ImGui::EndChild();
  ImGui::PopStyleColor(2);
}

void SetupApp::Footer() {
  ImGui::PushStyleColor(ImGuiCol_ChildBg, kFooter);
  ImGui::BeginChild("##footer", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 o = ImGui::GetWindowPos();
  const ImVec2 sz = ImGui::GetWindowSize();
  dl->AddLine(o, ImVec2(o.x + sz.x, o.y), kLine);
  const float cy = o.y + sz.y / 2;
  const float margin = S(34);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(12), 0));
  // A button as wide as its label (bold, the style's padding) with a floor for short ones.
  auto btn_w = [&](const char* label, float floor) {
    ImGui::PushFont(bold_, 15.0f);
    const float w = ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2 + S(4);
    ImGui::PopFont();
    return std::max(floor, w);
  };
  auto right_buttons = [&](float width) {
    ImGui::SetCursorScreenPos(ImVec2(o.x + sz.x - margin - width, cy - ImGui::GetFrameHeight() / 2));
  };
  // A note left of the buttons: wrapped into the room there, centred on the footer's middle.
  auto note = [&](const std::string& text, ImU32 col, bool icon, float right_w) {
    float x = o.x + margin;
    const float room_right = o.x + sz.x - margin - right_w - S(16);
    if (icon) {
      DrawGlyphCircle(dl, ImVec2(x + S(9), cy), S(9), kYellow, Glyph::kBang, true);
      x += S(26);
    }
    const float wrap = room_right - x;
    if (wrap < S(60) || text.empty()) return;
    const float th = WrappedHeight(body_, S(13), text, wrap);
    dl->PushClipRect(ImVec2(x, o.y + S(2)), ImVec2(room_right, o.y + sz.y - S(2)), true);
    dl->AddText(body_, S(13), ImVec2(x, cy - th / 2), col, text.c_str(), nullptr, wrap);
    dl->PopClipRect();
  };
  if (job_ == Job::kUpdate) {
    // The update's three kinds of step (the player's 02A, 02B, 02C).
    UpdateView v;
    {
      std::lock_guard<std::mutex> lock(mu_);
      v = update_view_;
    }
    const bool stopping = cancel_;
    if (v.finishing && !v.building) {
      note("Keep this window open until it has finished.", kMuted, false, 0);
    } else {
      const char* label = stopping ? "Stopping\xE2\x80\xA6" : "Cancel";
      const float bw = btn_w(label, S(200));
      const bool can = !stopping && (v.building || v.stage != UpdateStage::kReplace);
      note(v.building ? "Cancel stops recompiling the game code; what is done is kept for the next try."
           : v.stage == UpdateStage::kReplace ? "This takes a few seconds and can't be stopped; if it fails, everything is put back."
                                              : "Cancel stops the update; nothing has been changed yet.",
           kMuted, false, bw);
      right_buttons(bw);
      if (Button(label, false, can, bw)) cancel_ = true;
    }
  } else if (job_ == Job::kInstall) {
    const bool stopping = cancel_;
    bool building;
    {
      std::lock_guard<std::mutex> lock(mu_);
      building = install_progress_.current == kGameCodeLine;
    }
    // The game code stops at once; what is already made is kept for the next try.
    const char* label = stopping ? (building ? "Stopping\xE2\x80\xA6" : "Stopping after this one\xE2\x80\xA6")
                                 : (building ? "Cancel" : "Cancel after this one");
    const float bw = btn_w(label, S(200));
    note(building ? "Cancel stops recompiling the game code; what is done is kept for the next try."
                  : "Cancel stops after the current item. Nothing is left half installed.",
         kMuted, false, bw);
    right_buttons(bw);
    if (Button(label, false, !stopping, bw)) cancel_ = true;
  } else if (job_ == Job::kUninstall) {
    note("Keep this window open until it has finished.", kMuted, false, 0);
  } else if (page_ == Page::kUninstall) {
    const UninstallPlan& p = uninstall_plan_;
    const bool running = GameRunning();
    const uint64_t frees = p.remove_bytes + (delete_saves_ ? p.saves_bytes : 0);
    const std::string label = running             ? std::string("Close FM4ever to uninstall")
                              : !p.refused.empty() ? std::string("Uninstall")
                                                   : "Uninstall \xC2\xB7 frees " + SizeText(frees);
    std::string text;
    ImU32 col = kMuted;
    if (!p.refused.empty()) {
      text = "A development setup can't be uninstalled from here.";
      col = kYellow;
    } else if (running) {
      text = "FM4ever is running from this folder: close it first.";
      col = kYellow;
    } else if (delete_saves_) {
      text = "Your saves will be deleted too.";
      col = kYellow;
    } else if (!p.saves.empty()) {
      text = p.portable ? "Your saves are copied out first." : "Your saves stay.";
    }
    const char* back = "\xE2\x86\x90  Back";
    const float back_w = btn_w(back, S(110)), go_w = btn_w(label.c_str(), S(220));
    note(text, col, col == kYellow, back_w + S(12) + go_w);
    right_buttons(back_w + S(12) + go_w);
    if (Button(back, false, true, back_w)) page_ = Page::kInstall;
    ImGui::SameLine();
    if (Button(label.c_str(), true, p.refused.empty() && !running && job_ == Job::kNone, go_w)) {
      if (delete_saves_ && !p.saves.empty()) {
        // The second confirmation: saves never go on one click.
        ModalDeleteSaves();
      } else {
        StartUninstall();
      }
    }
  } else if (page_ == Page::kContent || page_ == Page::kGame) {
    // Required game files installs only the game files; Optional content the ticked downloads.
    const bool game_only = page_ == Page::kGame;
    const Scope scope = game_only ? Scope::kGame : Scope::kOptional;
    const std::vector<InstallItem> plan = Planned(scope);
    const size_t found = Planned(scope, false).size();
    // Optional content also converts the ticked sources' ported cars.
    const ConvertPlan cars = game_only ? ConvertPlan{} : PlannedCars();
    size_t cars_found = 0;
    if (!game_only) {
      const ConvertPlan all = PlannedCars(false);
      cars_found = all.cars.size() + all.tracks.size();
    }
    // Ported cars and tracks with a newer version, and the arcade set's: "Update 12 cars (0.38 GB)".
    const int arcade_update = !game_only && !unticked_.count(kArcadeRow) ? ArcadeUpdateCars() : 0;
    if (!game_only) cars_found += size_t(ArcadeUpdateCars());
    // FM4ever's own homespaces: new ones, newer versions, and installed ones unticked (removed)
    const HomespacePlan rooms = game_only ? HomespacePlan{} : PlannedHomespaces();
    if (!game_only) cars_found += PlannedHomespaces(false).install.size();
    std::vector<const InventoryHomespace*> rooms_new, rooms_upd;
    for (size_t k = 0; k < rooms.install.size(); ++k) {
      bool upd;
      {
        std::lock_guard<std::mutex> lock(mu_);
        upd = !shot_homespace_new_ && state_.installed_homespaces.count(rooms.install[k]->key) > 0;
      }
      (upd ? rooms_upd : rooms_new).push_back(rooms.install[k]);
    }
    const size_t update_cars = cars.update_cars + size_t(arcade_update), update_tracks = cars.update_tracks;
    const size_t new_cars = cars.cars.size() - cars.update_cars, new_tracks = cars.tracks.size() - cars.update_tracks;
    uint64_t bytes = (cars.cars.empty() ? 0 : cars.install_bytes) + cars.track_install_bytes +
                     uint64_t(arcade_update) * kConvertedCarBytes + rooms.install_bytes;
    for (const InstallItem& it : plan) {
      if (const InventorySource* s = inv_.Find(it.source_id)) bytes += s->size;
    }
    const bool running = GameRunning();
    // The game code: Disc 1 and the update are in, the code for this PC is not built yet.
    const bool code_needed = game_only && GameCodeNeeded();
    std::string label;
    // (the shared strings pack's newer revision is never offered, an update makes
    // it after the game code, and any install makes it with its other work)
    const bool converts = !cars.cars.empty() || !cars.tracks.empty() || arcade_update > 0 || !rooms.install.empty() ||
                          !rooms.remove.empty();
    auto join = [](const std::vector<std::string>& parts) {
      std::string what;
      for (size_t k = 0; k < parts.size(); ++k) what += (k == 0 ? "" : k + 1 == parts.size() ? " and " : ", ") + parts[k];
      return what;
    };
    if (plan.empty() && !converts) {
      label = code_needed ? "Recompile game code" : found || cars_found ? "Nothing ticked" : "Nothing to install";
    } else {
      // "Install 3 items, 51 cars and 2 tracks (4.10 GB)"; "Install 3 items and update 12 cars (...)"; "Update 12 cars (...)"
      std::vector<std::string> parts, updates;
      if (!plan.empty()) {
        parts.push_back(plan.size() < found ? std::to_string(plan.size()) + " of " + std::to_string(found)
                                            : Plural(int(plan.size()), "item", "items"));
      }
      if (new_cars) parts.push_back(Plural(int(new_cars), "car", "cars"));
      if (new_tracks) parts.push_back(Plural(int(new_tracks), "track", "tracks"));
      if (!rooms_new.empty()) parts.push_back(HomespacesText(rooms_new));
      if (update_cars) updates.push_back(Plural(int(update_cars), "car", "cars"));
      if (update_tracks) updates.push_back(Plural(int(update_tracks), "track", "tracks"));
      if (!rooms_upd.empty()) updates.push_back(HomespacesText(rooms_upd));
      label = parts.empty() && updates.empty() ? std::string()
              : parts.empty()                  ? "Update " + join(updates)
              : updates.empty()                ? "Install " + join(parts)
                                               : "Install " + join(parts) + " and update " + join(updates);
      // an installed room unticked: "Remove The Photo Studio", "Install 2 items and remove The Photo Studio"
      if (!rooms.remove.empty()) {
        label = label.empty() ? "Remove " + HomespacesText(rooms.remove) : label + " and remove " + HomespacesText(rooms.remove);
      }
      if (bytes || !(parts.empty() && updates.empty())) label += " (" + SizeText(bytes) + ")";
    }
    // Only updates to make: what the button does, in the legend's place (the player's 05A).
    std::string update_note;
    if (!game_only && plan.empty() && (cars.update_cars || cars.update_tracks) && !new_cars && !new_tracks &&
        rooms_new.empty() && rooms.remove.empty()) {
      const char* what = cars.update_tracks == 0 ? "cars" : cars.update_cars == 0 ? "tracks" : "cars and tracks";
      const uint64_t stage = std::max(cars.cars.empty() ? 0 : cars.stage_bytes, cars.track_stage_bytes);
      update_note = "Setup copies what the conversion needs from your game first (about " + RoughSize(stage) +
                    ", a few minutes), then converts only these " + what + ".";
    }
    if (running) label = "Close FM4ever to install";
    bool game_ok = false;
    {
      std::lock_guard<std::mutex> lock(mu_);
      game_ok = have_state_;
      for (const char* id : {"fm4.disc1", "fm4.disc2", "fm4.tu8"}) {
        const SourceState* s = state_.Find(id);
        game_ok = game_ok && s && s->light == Light::kInstalled;
      }
    }
    const bool next_step = game_only && found == 0 && game_ok && !code_needed && job_ == Job::kNone;
    // Step 2 done: on to the next step (the player found no way on from here).
    const bool to_profile = !ProfileOk() && !profile_later_;
    const char* next_label = to_profile ? "Next: User profile  \xE2\x86\x92" : "Next: Optional content  \xE2\x86\x92";
    const float bw = next_step ? btn_w(next_label, S(220)) : btn_w(label.c_str(), S(220));
    // The legend: the words in full, "Found" alone, the icons alone, or nothing, whatever fits.
    // With rows to update their light too; with only updates to make, what the button does instead.
    const float room = sz.x - 2 * margin - bw - S(20);
    bool any_update = false;
    if (!game_only) {
      std::lock_guard<std::mutex> lock(mu_);
      for (const SourceState& ss : state_.sources) any_update |= ss.light == Light::kUpdate || ss.light == Light::kUpdateWaiting;
    }
    std::vector<Light> lights = {Light::kInstalled, Light::kFound, Light::kNotFound, Light::kNotProvided};
    if (any_update) lights.insert(lights.begin() + 2, Light::kUpdate);
    auto legend_w = [&](int mode) {
      float w = 0;
      for (Light l : lights) {
        w += mode == 2 ? S(20) + S(14) : LightSize(l, l == Light::kFound && mode == 0 ? "Found \xC2\xB7 waiting to install" : nullptr).x + S(22);
      }
      return w;
    };
    int mode = 0;
    while (mode < 3 && legend_w(mode) > room) ++mode;
    // One of the required files in and another not yet: the next
    // one, in the page's order, is the next step (Disc 1, then
    // Disc 2, then the Title Update, whichever was added first).
    const char* next_file = nullptr;
    if (game_only) {
      std::lock_guard<std::mutex> lock(mu_);
      if (have_state_ && AnyGameFileIn(state_)) next_file = NextGameFile(state_);
    }
    if (next_file) {
      note(std::string("Next, add ") + GameFileName(next_file) + ": FM4ever needs it to start.", kYellow, true, bw);
    } else if (!update_note.empty() && !next_step) {
      note(update_note, kMuted, false, bw);
    } else if (mode < 3) {
      float x = o.x + margin;
      for (Light l : lights) {
        const char* word = l == Light::kFound && mode == 0 ? "Found \xC2\xB7 waiting to install" : nullptr;
        DrawLight(dl, ImVec2(x, cy - S(10)), l, mode < 2, word);
        x += mode == 2 ? S(20) + S(14) : LightSize(l, word).x + S(22);
      }
    }
    right_buttons(bw);
    if (next_step) {
      if (Button(next_label, true, true, bw)) page_ = to_profile ? Page::kProfile : Page::kContent;
    } else if (Button(label.c_str(), true, (!plan.empty() || converts || code_needed) && job_ == Job::kNone && !running, bw)) {
      StartInstall(scope);
    }
  } else if (page_ == Page::kProfile) {
    std::string why;
    const std::string name = name_buf_;
    const bool has_profiles = !KnownProfiles().empty();
    const bool naming = has_profiles || profile_mode_ == ProfileMode::kNew;
    bool can_next = false;
    std::string text;
    ImU32 col = kMuted;
    if (naming) {
      can_next = ValidGamertag(name, &why);
      if (!can_next) {
        text = name.empty() ? "Enter a profile name to go on (or import your Xbox 360 save)."
                            : "The profile name isn't valid yet.";
        col = kYellow;
      } else if (ProfileOk() && name != profile_.gamertag) {
        text = "Renamed from " + profile_.gamertag + ": saved when you go on.";
      } else if (!ProfileOk()) {
        text = "Saved when you go on.";
      }
    } else if (profile_mode_ == ProfileMode::k360) {
      text = "Pick your save and press Use this profile.";
      col = kYellow;
    } else {
      can_next = true;
      text = "The game stays locked until you make a profile or import your save.";
      col = kYellow;
    }
    const char* back = "\xE2\x86\x90  Back";
    const char* next = "Next: Optional content  \xE2\x86\x92";
    const float back_w = btn_w(back, S(110)), next_w = btn_w(next, S(180));
    note(text, col, col == kYellow, back_w + S(12) + next_w);
    right_buttons(back_w + S(12) + next_w);
    if (Button(back, false, true, back_w)) page_ = Page::kGame;
    ImGui::SameLine();
    if (Button(next, true, can_next, next_w)) {
      std::string error;
      bool ok = true;
      if (naming) {
        ok = CommitProfile(&error);
      } else {
        // "Import my 360 save later": setup goes on; the game is locked by fm4_require_profile.
        profile_later_ = true;
        SaveSetupPrefs();
        RequireProfile();
      }
      if (ok) {
        page_ = Page::kContent;
      } else {
        modal_ = {};
        modal_.kind = Modal::Kind::kError;
        modal_.title = "Profile not saved";
        modal_.text = "The profile could not be saved. Check that this folder isn't read-only, then try again.";
        modal_.tech = error;
      }
    }
  } else if (page_ == Page::kInstall) {
    const char* next = "Next: Required game files  \xE2\x86\x92";
    const float bw = btn_w(next, S(200));
    right_buttons(bw);
    if (Button(next, true, true, bw)) page_ = Page::kGame;
  }
  ImGui::PopStyleVar();
  ImGui::EndChild();
  ImGui::PopStyleColor();
}
// ---------------------------------------------------------------------------------- dialogs

void SetupApp::ModalWindow() {
  if (modal_.kind == Modal::Kind::kNone) {
    // A dialog cleared from outside (a new screen in --shots) closes its popup too.
    if (ImGui::IsPopupOpen("##modal") && ImGui::BeginPopupModal("##modal")) {
      ImGui::CloseCurrentPopup();
      ImGui::EndPopup();
    }
    return;
  }
  if (!ImGui::IsPopupOpen("##modal")) {
    ImGui::OpenPopup("##modal");
    show_tech_ = shot_tech_;  // a new dialog opens with its Details folded (--shots may open them)
  }
  const ImGuiViewport* vp = ImGui::GetMainViewport();
  // Never wider or taller than the window: a tall dialog scrolls.
  const float w = std::min(modal_.kind == Modal::Kind::kFound ? S(780) : S(660), vp->Size.x - S(24));
  ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x / 2, vp->Pos.y + vp->Size.y / 2), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSizeConstraints(ImVec2(w, 0), ImVec2(w, vp->Size.y - S(24)));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(28), S(24)));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(10), S(8)));
  ImGui::PushStyleColor(ImGuiCol_Border, kLine2);
  ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
  // Auto-sized to its content each frame.
  if (ImGui::BeginPopupModal("##modal", nullptr,
                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize |
                                 (modal_tall_ ? 0 : ImGuiWindowFlags_NoScrollbar))) {
    // A scrollbar only for a dialog taller than the window (a fitted one showed a needless full-height
    // bar from rounding).
    modal_tall_ = ImGui::GetWindowHeight() >= vp->Size.y - S(24) - 1;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImU32 icon_col = kAccent;
    Glyph icon = Glyph::kSearch;
    std::string title = modal_.title;
    if (modal_.kind == Modal::Kind::kFound) {
      title = "WHAT SETUP FOUND";
    } else if (modal_.kind == Modal::Kind::kDeleteSaves) {
      icon_col = kRed;
      icon = Glyph::kBang;
    } else if (modal_.kind == Modal::Kind::kRestoreSave) {
      icon_col = kYellow;
      icon = Glyph::kBang;
    } else if (modal_.kind == Modal::Kind::kUpdateRefused) {
      icon_col = kYellow;
      icon = Glyph::kBang;
    } else if (modal_.kind == Modal::Kind::kError && modal_.info) {
      icon_col = kAccent;  // help: the search glyph
    } else if (modal_.kind == Modal::Kind::kError) {
      icon_col = modal_.title == "Imported" || modal_.good ? kGreen : modal_.title.rfind("Not enough", 0) == 0 ? kYellow : kRed;
      icon = icon_col == kGreen ? Glyph::kCheck : icon_col == kYellow ? Glyph::kBang : Glyph::kCross;
    } else if (install_outcome_.status == InstallStatus::kDone) {
      // the install finished, but the game code or the cars may not have (a
      // tester's screenshot, a green tick on "The ported cars weren't converted")
      const bool failed = !code_error_.empty() || (!convert_error_.empty() && convert_cars_ && converted_ == 0) ||
                          (!track_error_.empty() && convert_tracks_ && built_tracks_ == 0 && !convert_cars_);
      const bool partly = !convert_error_.empty() || !track_error_.empty() || modal_.title == "Stopped";
      icon_col = failed ? kRed : partly ? kYellow : kGreen;
      icon = failed ? Glyph::kCross : partly ? Glyph::kBang : Glyph::kCheck;
    } else {
      icon_col = install_outcome_.status == InstallStatus::kFailed ? kRed : kYellow;
      icon = install_outcome_.status == InstallStatus::kFailed ? Glyph::kCross : Glyph::kBang;
    }
    // The update's own boxes open straight on their question (the player's 01A, 07B).
    const bool update_box = modal_.kind == Modal::Kind::kUpdateConfirm || modal_.kind == Modal::Kind::kUpdateFile ||
                            modal_.kind == Modal::Kind::kUpdateNotNewer || modal_.kind == Modal::Kind::kUpdateChecking;
    if (modal_.kind == Modal::Kind::kUpdateConfirm) ModalUpdateConfirm();  // what the signed list says, once it is in
    title = modal_.title;
    if (modal_.kind == Modal::Kind::kFound) title = "WHAT SETUP FOUND";
    const float icon_w = update_box ? 0.0f : S(46);
    if (!update_box) {
      DrawGlyphCircle(dl, ImVec2(p.x + S(17), p.y + S(17)), S(17), icon_col, icon, true,
                      icon_col == kAccent ? kText : kBackground);
    }
    for (char& c : title) c = char(std::toupper(static_cast<unsigned char>(c)));
    const float inner = w - 2 * S(28);
    const float title_h = WrappedHeight(head_, S(21), title, inner - icon_w);
    dl->AddText(head_, S(21), ImVec2(p.x + icon_w, p.y + S(4)), kText, title.c_str(), nullptr, inner - icon_w);
    ImGui::Dummy(ImVec2(0, std::max(update_box ? 0.0f : S(40), S(4) + title_h + S(12))));
    if (modal_.kind == Modal::Kind::kFound) {
      const ScanResult& f = modal_.found;
      struct Line {
        Light look;
        const char* word;
        std::string what, why;
      };
      std::vector<Line> lines;
      std::vector<std::string> fresh, have;
      std::map<std::string, int> other_forza, other_discs, other_updates;
      int updates = 0, saves = 0, images = 0, unknown_forza = 0, other_games = 0;
      int older_updates = 0, fm4_edition_updates = 0, edition_updates = 0, unused_fm4_updates = 0;
      std::set<std::string> other_titles;
      ContentState st;
      {
        std::lock_guard<std::mutex> lock(mu_);
        st = state_;
      }
      std::vector<std::string> broken, folders_only;  // unpacked folders setup can't use: why
      std::vector<std::string> refused_discs;         // another game's disc setup can't use: which, and why
      std::vector<std::string> unknown_prints;        // FM4 discs of a print setup doesn't know
      std::set<FoundFile::Digital> digital_copies;    // FM4 Games on Demand packages, hard drive installs
      std::vector<std::string> image_labels;
      std::set<std::string> game_folders;
      for (const FoundFile& file : f.files) {
        switch (file.kind) {
          case FoundKind::kKnownPackage: {
            const InventorySource* s = inv_.Find(file.source_id);
            if (!s) break;
            if (!file.problem.empty()) {
              // an unpacked folder: an FM4 pack with files missing or different, or another game's
              // pack (setup reads those only as package files)
              (s->game == "fm4" ? broken : folders_only)
                  .push_back(s->game == "fm4" ? s->display_name + " (" + file.problem + ")" : s->display_name);
              break;
            }
            if (s->game == "fm4") {
              const SourceState* ss = st.Find(s->id);
              (ss && ss->light == Light::kInstalled ? have : fresh).push_back(s->display_name);
            } else {
              ++other_forza[s->game];
            }
            break;
          }
          case FoundKind::kTitleUpdate: {
            // An update of a row's game setup can't use: older, or another edition's; FM4's still nudge to
            // the Title Update (fm4_added)
            if (!file.update_row.empty()) {
              const bool fm4 = file.info.title_id == kTitleFm4;
              ++(file.update_older ? older_updates : fm4 ? fm4_edition_updates : edition_updates);
              unused_fm4_updates += fm4;
              break;
            }
            // FM4's goes on Required game files; FM3's and Horizon's are their game's sources, and another
            // Forza game's update setup doesn't know is not used
            const std::string game = FoundUpdateGame(inv_, file);
            if (game == "fm4") ++updates;
            else if (!game.empty()) ++other_updates[game];
            else ++unknown_forza;
            break;
          }
          case FoundKind::kSave: ++saves; break;
          case FoundKind::kDiscImage:
            // Another Forza game's disc (FM3, Horizon): a source for ported cars, like its packages.
            if (const InventorySource* s = inv_.Find(file.source_id); s && s->form == "marker") {
              game_folders.insert(s->display_name);  // a PC game's install folder (Forza Motorsport (2023))
            } else if (s && s->game != "fm4") {
              if (!file.problem.empty()) refused_discs.push_back(s->display_name + ": " + file.problem);
              else ++other_discs[s->game];
            } else if (file.unknown_print) {
              unknown_prints.push_back(file.note);  // an FM4 print setup doesn't know
            } else {
              ++images;
              if (!file.label.empty()) image_labels.push_back(file.label);
            }
            break;
          case FoundKind::kForzaPackage:
            // FM4 that isn't the disc: named, with what FM4ever needs instead
            if (file.digital != FoundFile::Digital::kNone) digital_copies.insert(file.digital);
            else ++unknown_forza;
            break;
          case FoundKind::kOtherGame: {
            ++other_games;
            char t[16];
            std::snprintf(t, sizeof(t), "%08X", file.info.title_id);
            other_titles.insert(t);
            break;
          }
        }
      }
      auto join = [](const std::vector<std::string>& v, size_t max) {
        std::string s;
        for (size_t i = 0; i < v.size() && i < max; ++i) s += (i ? ", " : "") + v[i];
        if (v.size() > max) s += ", \xE2\x80\xA6";
        return s;
      };
      if (!fresh.empty()) lines.push_back({Light::kFound, "New", "FM4 packs: " + std::to_string(fresh.size()), join(fresh, 4)});
      if (!have.empty()) lines.push_back({Light::kInstalled, "Have it", "FM4 packs: " + std::to_string(have.size()) + " already installed", "skipped"});
      if (!broken.empty()) {
        lines.push_back({Light::kNotFound, "Can't use", "FM4 pack folders not complete: " + std::to_string(broken.size()),
                         join(broken, 3) + ". Copy them again from where you got them."});
      }
      if (!folders_only.empty()) {
        lines.push_back({Light::kNotProvided, "Not used", "Unpacked folders of other Forza games' packs: " +
                         std::to_string(folders_only.size()), "setup reads these only as package files"});
      }
      for (const std::string& d : refused_discs) {
        lines.push_back({Light::kNotFound, "Can't use", d, "Use the disc image, or an unchanged copy of the disc."});
      }
      for (const std::string& n : unknown_prints) {
        std::string what = n;
        if (!what.empty()) what[0] = char(std::toupper(static_cast<unsigned char>(what[0])));
        lines.push_back({Light::kNotFound, "Can't use", what, SupportedPrintsText(inv_)});
      }
      for (FoundFile::Digital d : digital_copies) {
        lines.push_back({Light::kNotFound, "Can't use",
                         d == FoundFile::Digital::kGamesOnDemand ? "Forza Motorsport 4, Games on Demand (digital) copy"
                                                                 : "Forza Motorsport 4, a console's hard drive install",
                         "FM4ever needs the disc: its image, or an unchanged copy of its files."});
      }
      for (const auto& [game, n] : other_discs) other_forza.try_emplace(game, 0);
      for (const auto& [game, n] : other_updates) other_forza.try_emplace(game, 0);
      for (const auto& [game, n] : other_forza) {
        const int discs = other_discs.count(game) ? other_discs[game] : 0;
        const int game_updates = other_updates.count(game) ? other_updates[game] : 0;
        std::string what = discs ? Plural(discs, "disc", "discs") : std::string();
        if (n) what += (what.empty() ? "" : ", ") + Plural(n, "package", "packages");
        if (game_updates) what += (what.empty() ? "" : ", ") + Plural(game_updates, "Title Update", "Title Updates");
        lines.push_back({Light::kNotProvided, "Used", std::string(GameName(game)) + ": " + what,
                         game == "fm3" ? "used for the ported cars and tracks"
                         : game == "fm1" ? "used for its ported track"
                                         : "used for the ported cars"});
      }
      for (const std::string& g : game_folders) {
        lines.push_back({Light::kNotProvided, "Used", g + ": the game's folder", "used for the ported cars"});
      }
      if (updates) lines.push_back({Light::kNotProvided, "Elsewhere", Plural(updates, "Title Update", "Title Updates"), "goes on Required game files"});
      if (images) {
        lines.push_back({Light::kNotProvided, "Elsewhere", Plural(images, "disc image", "disc images"),
                         (image_labels.empty() ? std::string() : join(image_labels, 2) + ": ") + "goes on Required game files"});
      }
      if (saves) lines.push_back({Light::kNotProvided, "Elsewhere", Plural(saves, "FM4 save", "FM4 saves"), "import it on Saves"});
      // updates of a game FM4ever uses that aren't the ones it needs
      if (older_updates) {
        lines.push_back({Light::kNotProvided, "Ignored", Plural(older_updates, "older Title Update", "older Title Updates"),
                         "FM4ever needs the newest one"});
      }
      if (fm4_edition_updates) {
        lines.push_back({Light::kNotProvided, "Ignored",
                         Plural(fm4_edition_updates, "FM4 Title Update", "FM4 Title Updates") + " for another edition",
                         "FM4ever takes the US Title Update 0.0.4.8" + FinalUpdatesText(inv_)});
      }
      if (edition_updates) {
        lines.push_back({Light::kNotProvided, "Ignored", Plural(edition_updates, "Title Update", "Title Updates") +
                         " for another edition of the game", "not used by FM4ever"});
      }
      if (unknown_forza) lines.push_back({Light::kNotProvided, "Ignored", Plural(unknown_forza, "Forza package", "Forza packages") + " FM4ever doesn't use", "not used"});
      if (other_games) {
        std::string ids;
        for (const std::string& t : other_titles) ids += (ids.empty() ? "" : ", ") + t;
        lines.push_back({Light::kNotProvided, "Ignored", "Xbox 360 content for other games: " + std::to_string(other_games), "not used by FM4ever"});
      }
      if (f.not_packages) lines.push_back({Light::kNotProvided, "Ignored", "Not Xbox 360 packages: " + Plural(int(f.not_packages), "file", "files"), join(f.not_package_names, 4)});
      if (lines.empty()) lines.push_back({Light::kNotProvided, "Nothing", "No files", "the paths were empty or could not be read"});
      // FM4's files added and a required one still missing: adding it is the
      // next step, before installing, in the page's order: Disc 1, Disc 2, the
      // Title Update (then: Disc 2 added on its own still offered "Install the
      // new packs"). All three in and some of them added: installing them is.
      const SourceState* d1 = st.Find("fm4.disc1");
      const SourceState* d2 = st.Find("fm4.disc2");
      const SourceState* tu = st.Find("fm4.tu8");
      const bool fm4_added = images || updates || unused_fm4_updates || !fresh.empty() || !have.empty();
      const char* next_id = fm4_added ? NextGameFile(st) : nullptr;
      const char* next_what = next_id ? GameFileName(next_id) : nullptr;
      const bool game_ready = fm4_added && !next_what &&
                              ((d1 && d1->light == Light::kFound) || (d2 && d2->light == Light::kFound) ||
                               (tu && tu->light == Light::kFound));
      Paragraph("Looked at " + Plural(int(f.files_seen), "file", "files") + " (" + SizeText(f.bytes_seen) + ").", kMuted);
      ImGui::Dummy(ImVec2(0, S(4)));
      // Each line as tall as its wrapped texts; the word column narrows to the icons when tight.
      const bool tight = inner < S(480);
      const float col = tight ? S(34) : S(130);
      for (const Line& l : lines) {
        const ImVec2 r = ImGui::GetCursorScreenPos();
        const float tw = inner - col;
        const std::string what = tight ? std::string(l.word) + ": " + l.what : l.what;
        const float what_h = WrappedHeight(bold_, S(14), what, tw);
        const float why_h = WrappedHeight(body_, S(12.5f), l.why, tw);
        DrawLight(dl, ImVec2(r.x, r.y + S(2)), l.look, !tight, l.word);
        dl->AddText(bold_, S(14), ImVec2(r.x + col, r.y), kText, what.c_str(), nullptr, tw);
        dl->AddText(body_, S(12.5f), ImVec2(r.x + col, r.y + what_h + S(2)), kMuted, l.why.c_str(), nullptr, tw);
        ImGui::Dummy(ImVec2(inner, std::max(S(26), what_h + S(2) + why_h) + S(12)));
      }
      if (next_what) {
        Paragraph(std::string("Next, add ") + next_what + ": FM4ever needs it to start.", kYellow);
      }
      ImGui::Dummy(ImVec2(0, S(6)));
      const bool main_button = next_what || game_ready || !fresh.empty();
      ImGui::SetCursorPosX(std::max(S(28), ImGui::GetWindowWidth() - S(28) - (main_button ? S(110) + S(10) + S(220) : S(110))));
      if (Button("Close", false, true, S(110))) {
        modal_ = {};
        ImGui::CloseCurrentPopup();
      }
      if (next_what) {
        ImGui::SameLine();
        const std::string add = std::string("Add ") + next_what + "\xE2\x80\xA6";
        if (Button(add.c_str(), true, true, S(220))) {
          modal_ = {};
          ImGui::CloseCurrentPopup();
          page_ = Page::kGame;
          SDL_ShowOpenFileDialog(FileDialogCallback, this, window_, nullptr, 0, nullptr, true);
        }
      } else if (main_button) {
        ImGui::SameLine();
        const char* what = game_ready              ? "Install"
                           : fresh.size() == 1 ? "Install the new pack"
                                               : "Install the new packs";
        if (Button(what, true, !GameRunning(), S(220))) {
          modal_ = {};
          ImGui::CloseCurrentPopup();
          StartInstall(Scope::kAll);
        }
      }
    } else {
      Paragraph(modal_.text, kMuted);
      if (!modal_.text2.empty()) Paragraph(modal_.text2, kMuted);
      // The restore's picker: the backups to pick from.
      const SaveBackup* restore_picked = nullptr;
      bool restore_running = false;
      if (modal_.kind == Modal::Kind::kRestoreSave) {
        if (job_ != Job::kRestore) RefreshBackups(false);
        ImGui::Dummy(ImVec2(0, S(4)));
        restore_picked = BackupRows(inner);
        restore_running = GameRunning();
      }
      if (modal_.kind == Modal::Kind::kUpdateChecking) {
        // How far the check has read through the zip.
        UpdateView v;
        {
          std::lock_guard<std::mutex> lock(mu_);
          v = update_view_;
        }
        ImGui::Dummy(ImVec2(0, S(4)));
        const ImVec2 a = ImGui::GetCursorScreenPos(), b(a.x + inner, a.y + S(10));
        dl->AddRectFilled(a, b, Rgb(0x060606), S(5));
        if (v.total) dl->AddRectFilled(a, ImVec2(a.x + inner * std::min(1.0f, float(double(v.done) / double(v.total))), b.y), kFm4Grey, S(5));
        ImGui::Dummy(ImVec2(inner, S(10)));
      }
      if (!modal_.details.empty()) {
        ImGui::Dummy(ImVec2(0, S(4)));
        // Key, value: a path loses its middle (tooltip: all of it), other text wraps; the value goes
        // under its key when the dialog is narrow.
        const float key_col = inner < S(480) ? 0 : S(150);
        for (const auto& [k, v] : modal_.details) {
          ImGui::PushStyleColor(ImGuiCol_Text, kDim);
          ImGui::TextUnformatted(k.c_str());
          ImGui::PopStyleColor();
          if (key_col) ImGui::SameLine(S(28) + key_col);
          else ImGui::SetCursorPosX(S(28) + S(16));
          const bool path = v.find(":\\") != std::string::npos || v.rfind("\\\\", 0) == 0;
          if (path) {
            PathText(PathFromUtf8(v), ImGui::GetContentRegionAvail().x, kText);
          } else {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
            ImGui::TextUnformatted(v.c_str());
            ImGui::PopTextWrapPos();
          }
        }
      }
      if (!modal_.tech.empty()) {
        // The technical cause (file names, SHA-1s), folded: for a bug report, not for reading.
        ImGui::Dummy(ImVec2(0, S(4)));
        if (Button(show_tech_ ? "Hide details" : "Details", false, true)) show_tech_ = !show_tech_;
        if (show_tech_) {
          ImGui::SameLine();
          if (Button("Copy details", false, true)) SDL_SetClipboardText((modal_.title + ": " + modal_.tech).c_str());
          ImGui::PushFont(body_, 13.0f);
          ImGui::PushStyleColor(ImGuiCol_Text, kDim);
          ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
          ImGui::TextUnformatted(modal_.tech.c_str());
          ImGui::PopTextWrapPos();
          ImGui::PopStyleColor();
          ImGui::PopFont();
        }
      }
      if (!modal_.notes.empty()) {
        ImGui::Dummy(ImVec2(0, S(4)));
        ImGui::PushFont(head_, 16.0f);
        ImGui::TextUnformatted("WHAT'S NEW");
        ImGui::PopFont();
        for (const std::string& n : modal_.notes) Paragraph("\xE2\x80\xA2  " + n, kText);
      }
      ImGui::Dummy(ImVec2(0, S(10)));
      // Right-aligned buttons, the first one quiet: the update's boxes.
      auto right_pair = [&](const char* quiet, const char* main) {
        ImGui::PushFont(bold_, 15.0f);
        const float pad = ImGui::GetStyle().FramePadding.x * 2 + S(4);
        const float quiet_w = std::max(S(120), ImGui::CalcTextSize(quiet).x + pad);
        const float main_w = main ? std::max(S(150), ImGui::CalcTextSize(main).x + pad) : 0.0f;
        ImGui::PopFont();
        ImGui::SetCursorPosX(std::max(S(28), ImGui::GetWindowWidth() - S(28) - quiet_w - (main ? S(10) + main_w : 0.0f)));
        int pressed = Button(quiet, !main, true, quiet_w) ? 1 : 0;
        if (main) {
          ImGui::SameLine();
          if (Button(main, true, true, main_w)) pressed = 2;
        }
        return pressed;
      };
      if (modal_.kind == Modal::Kind::kUpdateChecking) {
        if (right_pair(cancel_ ? "Stopping\xE2\x80\xA6" : "Cancel", nullptr) == 1) cancel_ = true;
      } else if (modal_.kind == Modal::Kind::kUpdateConfirm) {
        const int pressed = right_pair("Not now", "Update");
        if (pressed) {
          update_preview_cancel_ = true;
          JoinPreview();
          ReleaseList list;
          bool have = false;
          {
            std::lock_guard<std::mutex> lock(mu_);
            have = update_preview_.have_list;
            if (have) list = update_preview_.list;
          }
          // Room for it, as far as can be told before the download (RunUpdate checks again with the real plan).
          const uint64_t need = have ? UpdateSpaceEstimate(layout_.exe_dir, list, list.zip_size)
                                     : 2 * update_request_.assets.zip.size + kGameBuildBytes;
          const SpaceCheck space = CheckSpace(layout_.exe_dir, need);
          modal_ = {};
          ImGui::CloseCurrentPopup();
          if (pressed == 2) {
            if (!space.ok) ModalUpdateSpace(space, need);
            else StartUpdateRun();
          }
        }
      } else if (modal_.kind == Modal::Kind::kUpdateFile) {
        const int pressed = right_pair("Cancel", "Update");
        if (pressed) {
          modal_ = {};
          ImGui::CloseCurrentPopup();
          if (pressed == 2) StartUpdateRun();
        }
      } else if (modal_.kind == Modal::Kind::kUpdateNotNewer) {
        const int pressed = right_pair("Keep what I have", "Use this file");
        if (pressed) {
          modal_ = {};
          ImGui::CloseCurrentPopup();
          if (pressed == 2) StartUpdateFileCheck(update_request_.zip, true);
        }
      } else if (modal_.kind == Modal::Kind::kUpdateRefused) {
        const int pressed = modal_.release_page && (std::strstr(FM4EVER_RELEASES_PAGE, ".invalid") == nullptr || shot_updating_)
                                ? right_pair("Open the release page", "OK")
                                : right_pair("OK", nullptr);
        const bool one = !(modal_.release_page && (std::strstr(FM4EVER_RELEASES_PAGE, ".invalid") == nullptr || shot_updating_));
        if (pressed == 1 && !one) OpenReleasePage(FM4EVER_RELEASES_PAGE);
        if (pressed == 2 || (pressed == 1 && one)) {
          modal_ = {};
          ImGui::CloseCurrentPopup();
        }
      } else if (modal_.kind == Modal::Kind::kRestoreSave) {
        // Cancel, and Restore this save once one is picked (never while the game runs).
        const char* cancel = "Cancel";
        const char* go = "Restore this save";
        ImGui::PushFont(bold_, 15.0f);
        const float pad = ImGui::GetStyle().FramePadding.x * 2 + S(4);
        const float cancel_w = std::max(S(120), ImGui::CalcTextSize(cancel).x + pad);
        const float go_w = std::max(S(220), ImGui::CalcTextSize(go).x + pad);
        ImGui::PopFont();
        if (restore_running) {
          ImGui::TextColored(V(kYellow), "Close FM4ever to restore.");
          ImGui::Dummy(ImVec2(0, S(2)));
        }
        ImGui::SetCursorPosX(std::max(S(28), ImGui::GetWindowWidth() - S(28) - cancel_w - S(10) - go_w));
        if (Button(cancel, false, true, cancel_w)) {
          modal_ = {};
          ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (Button(go, true, restore_picked && !restore_running && job_ == Job::kNone, go_w)) {
          const SaveBackup b = *restore_picked;
          modal_ = {};
          ImGui::CloseCurrentPopup();
          StartRestore(b);
        }
      } else if (modal_.kind == Modal::Kind::kDeleteSaves) {
        // Keep is the safe way out; delete is spelled out on its button.
        const char* keep = "Keep my saves";
        const char* del = "Delete saves and uninstall";
        ImGui::PushFont(bold_, 15.0f);
        const float pad = ImGui::GetStyle().FramePadding.x * 2 + S(4);
        const float keep_w = ImGui::CalcTextSize(keep).x + pad, del_w = ImGui::CalcTextSize(del).x + pad;
        ImGui::PopFont();
        ImGui::SetCursorPosX(std::max(S(28), ImGui::GetWindowWidth() - S(28) - keep_w - S(10) - del_w));
        if (Button(keep, false, true, keep_w)) {
          delete_saves_ = false;
          modal_ = {};
          ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (Button(del, true, !GameRunning(), del_w)) {
          modal_ = {};
          ImGui::CloseCurrentPopup();
          StartUninstall();
        }
      } else {
        ImGui::SetCursorPosX(ImGui::GetWindowWidth() - S(28) - S(120));
        if (Button("OK", true, true, S(120))) {
          modal_ = {};
          ImGui::CloseCurrentPopup();
        }
      }
    }
    ImGui::EndPopup();
  }
  ImGui::PopStyleVar(3);
  ImGui::PopStyleColor();
}

// ---------------------------------------------------------------------------------- the update

namespace {

// "215 MB", "1.3 GB": the update's boxes, a rounder number than the install's.
std::string RoundSize(uint64_t bytes) {
  char buf[32];
  if (bytes >= 1000000000ull) std::snprintf(buf, sizeof(buf), "%.1f GB", double(bytes) / 1e9);
  else if (bytes < 9950000ull) std::snprintf(buf, sizeof(buf), "%.1f MB", double(bytes) / 1e6);  // an update that changed little
  else std::snprintf(buf, sizeof(buf), "%.0f MB", double(bytes) / 1e6);
  return buf;
}

// "1.3 GB on C:  (41 GB free)".
std::string SpaceLine(const fs::path& where, uint64_t need) {
  const SpaceCheck s = CheckSpace(where, need);
  char free_text[32];
  std::snprintf(free_text, sizeof(free_text), "%.0f GB", double(s.free) / 1e9);
#ifdef _WIN32
  return RoundSize(need) + " on " + PathToUtf8(where.root_name()) + "  (" + free_text + " free)";
#else
  return RoundSize(need) + "  (" + free_text + " free)";  // no drive letters
#endif
}

const char* TakesAbout(const std::string& game_code) {
  if (game_code == "none") return "about a minute";
  if (game_code == "hooks") return "2 to 4 minutes";
  return "3 to 6 minutes";
}

std::string SecondsText(double seconds) {
  const int s = std::max(1, int(seconds + 0.5));
  if (s < 60) return Plural(s, "second", "seconds");
  return Plural(s / 60, "minute", "minutes") + (s % 60 ? " " + Plural(s % 60, "second", "seconds") : std::string());
}

void OpenFolder(const fs::path& folder) {
#ifdef _WIN32
  ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
  // The desktop's file manager (xdg-open through SDL).
  SDL_OpenURL(("file://" + PathToUtf8(folder)).c_str());
#endif
}

// The exit codes of --update-from (main.cpp lists them).
int UpdateExitCode(UpdateProblem p) {
  switch (p) {
    case UpdateProblem::kNone: return 0;
    case UpdateProblem::kNotARelease: return 1;
    case UpdateProblem::kNotNewer: return 3;
    case UpdateProblem::kSetupTooOld: return 4;
    case UpdateProblem::kGameRunning: return 5;
    case UpdateProblem::kOtherSetup: return 6;
    case UpdateProblem::kLockBusy: return 7;
    case UpdateProblem::kCantUpdateHere: return 8;
    case UpdateProblem::kNoSpace: return 9;
    case UpdateProblem::kRolledBack: return 10;
    case UpdateProblem::kCouldNotGoBack: return 11;
    case UpdateProblem::kEarlierUpdate: return 14;
    default: return 12;  // cancelled, the network, the disk
  }
}

}  // namespace

// The update's log, beside the saves: technical, for a tester's report.
void SetupApp::UpdateLog(const std::string& line) {
  SDL_Log("%s", line.c_str());
  std::lock_guard<std::mutex> lock(update_log_mu_);
  if (options_.headless_update) {
    std::printf("%s\n", line.c_str());
    std::fflush(stdout);
  }
  std::error_code ec;
  fs::create_directories(LongPath(layout_.paths.user), ec);
  PrivateLogFile f(LongPath(layout_.paths.user / "fm4_update.log"), std::ios::binary | std::ios::app);
  if (!update_log_started_) {
    update_log_started_ = true;
    f << kSetupVersionLine << "\n";
  }
  f << line << "\n";
}

bool SetupApp::InstallCanUpdate() {
  if (shot_updating_) return shot_updating_ != ShotSpec::kUDevCopy && shot_updating_ != ShotSpec::kUReadOnly;
  if (options_.no_writes) return false;
  if (!update_can_known_) {
    update_can_known_ = true;
    // Only a setup in the folder it updates: --install-dir works on another one.
    std::error_code ec;
    update_can_ = fs::equivalent(layout_.exe_dir, ExecutableFolder(), ec) && UpdatePreflight(layout_).empty();
  }
  return update_can_;
}

bool SetupApp::UpdateIdle() const {
  return job_ == Job::kNone && !arcade_busy_ && update_screen_ == UpdateScreen::kNone && shot_updating_ != ShotSpec::kUBusy;
}

// One zip that is, or is meant as, a release: anything dropped on App options; elsewhere, by its name or its folder.
// A zipped disc goes on to the scan as ever.
bool SetupApp::IsUpdateZip(const fs::path& path) {
  std::string ext = PathToUtf8(path.extension()), name = PathToUtf8(path.filename());
  for (char& c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
  for (char& c : name) c = char(std::tolower(static_cast<unsigned char>(c)));
  if (ext != ".zip" || !InstallCanUpdate()) return false;
  if (page_ == Page::kOptions || name.rfind("fm4ever", 0) == 0) return true;
  std::vector<ZipEntry> entries;
  return ReadZipDirectory(LongPath(path), entries, nullptr) && !entries.empty() && entries.front().name.rfind("FM4ever/", 0) == 0;
}

UpdateInput SetupApp::MakeUpdateInput(const UpdateRequest& q) const {
  UpdateInput in;
  in.layout = layout_;
  in.installed_version = InstalledVersion();
  in.setup_version = FM4EVER_VERSION_STRING;
  in.zip = q.zip;
  in.assets = q.assets;
  in.allow_not_newer = q.allow_not_newer;
  return in;
}

UpdateHooks SetupApp::MakeUpdateHooks() {
  UpdateHooks h;
  h.cancel = &cancel_;
  h.progress = [this](UpdateStage stage, uint64_t done, uint64_t total) {
    std::lock_guard<std::mutex> lock(mu_);
    update_view_.stage = stage;
    update_view_.done = done;
    update_view_.total = total;
    // The download's real size, once known: the changed files only, or the whole zip if it falls back.
    if (stage == UpdateStage::kDownload && total) update_view_.download_bytes = total;
  };
  h.log = [this](const std::string& line) { UpdateLog(line); };
  return h;
}

void SetupApp::JoinPreview() {
  if (update_preview_thread_.joinable()) update_preview_thread_.join();
}

// Update now: nothing runs until the checks pass and the player says yes. The signed list comes in behind the box.
void SetupApp::RequestUpdate(const UpdateCheckResult& r) {
  if (!UpdateIdle()) return;
  UpdateRequest q;
  q.assets = r.assets;
  q.version = r.latest;
  q.page = r.page;
  std::string why;
  const UpdateProblem problem = UpdateChecks(MakeUpdateInput(q), &why);
  if (problem != UpdateProblem::kNone) {
    UpdateLog(std::string("update: not started: ") + UpdateProblemName(problem) + ": " + why);
    ModalUpdateProblem(problem, why);
    return;
  }
  update_request_ = q;
  JoinPreview();
  {
    std::lock_guard<std::mutex> lock(mu_);
    update_preview_ = {};
  }
  update_preview_cancel_ = false;
  update_confirm_built_ = -1;
  ReleaseDownloadInput d;
  d.install = layout_.exe_dir;
  d.from = InstalledVersion();
  d.to = r.assets.version;
  d.assets = r.assets;
  d.setup_version = FM4EVER_VERSION_STRING;
  d.partial = true;
  d.transport = AppUpdateTransport();
  update_preview_thread_ = std::thread([this, d] {
    UpdatePreview got;
    UpdateLock lock;
    std::string error;
    if (lock.Acquire(d.install, 0, &error)) {
      UpdateControl c;
      c.cancel = &update_preview_cancel_;
      const ReleaseDownloadResult res = PreviewReleaseList(lock, d, c);
      lock.Release();
      got.have_list = res.ok();
      got.list = res.list;
      got.too_old = res.problem == ReleaseDownloadResult::Problem::kSetupTooOld;
      got.download = res.download_size;
      error = res.error;
    }
    if (!error.empty() && !update_preview_cancel_) UpdateLog("update: the list wasn't fetched for the box: " + error);
    got.done = true;
    std::lock_guard<std::mutex> guard(mu_);
    update_preview_ = std::move(got);
  });
  modal_ = {};
  modal_.kind = Modal::Kind::kUpdateConfirm;
  ModalUpdateConfirm();
}

void SetupApp::ModalUpdateConfirm() {
  bool have = false;
  ReleaseList list;
  uint64_t download = 0;
  {
    std::lock_guard<std::mutex> lock(mu_);
    have = update_preview_.have_list;
    if (have) list = update_preview_.list;
    download = update_preview_.download;
  }
  if (update_confirm_built_ == int(have)) return;
  update_confirm_built_ = int(have);
  const uint64_t zip = have ? list.zip_size : update_request_.assets.zip.size;
  // Only the files that changed, when the zip's directory could be read; the whole zip until then, and when not.
  // The space keeps room for the whole zip: the download falls back to it if the server stops answering by parts.
  const uint64_t shown = have && download ? download : zip;
  // Before the list is in, the same sum with what is known: every file may change.
  const uint64_t need = have ? UpdateSpaceEstimate(layout_.exe_dir, list, zip) : 2 * zip + kGameBuildBytes;
  const std::string game_code = have ? list.game_code : std::string();
  modal_.title = "Update to FM4ever " + update_request_.version + "?";
  modal_.text = "Setup downloads, verifies and installs the new version. Your saves, settings, profile and installed "
                "content are kept.";
  modal_.text2 = game_code == "none" ? "This version leaves the game code as it is, so setup only checks it afterwards. FM4ever has to be closed."
                 : game_code == "hooks" ? "Afterwards setup recompiles the game code for this PC: a minute or two. FM4ever has to be closed."
                                        : "Afterwards setup recompiles the game code for this PC (a minute or two; a few more if the "
                                          "game code changed). FM4ever has to be closed.";
  modal_.details.clear();
  if (shown) modal_.details.push_back({"Download", RoundSize(shown)});
  modal_.details.push_back({"Space needed", SpaceLine(layout_.exe_dir, need)});
  modal_.details.push_back({"Takes about", TakesAbout(game_code)});
  modal_.notes = have ? list.notes : std::vector<std::string>{};
}

void SetupApp::ModalUpdateFile(const UpdateFileCheck& f) {
  modal_ = {};
  modal_.kind = Modal::Kind::kUpdateFile;
  modal_.title = "Update from this file?";
  modal_.text = "Verified: this is the official FM4ever " + f.list.version + " release.";
  modal_.text2 = "It replaces FM4ever's own files and recompiles the game code. Your saves, settings, profile and installed content are not touched.";
  modal_.details = {{"File", PathToUtf8(update_request_.zip.filename())},
                    {"Version", f.list.version + " (you have " + InstalledVersion() + ")"},
                    {"Space needed", SpaceLine(layout_.exe_dir, f.space_needed)}};
  modal_.notes = f.list.notes;
}

void SetupApp::ModalUpdateNotNewer(const UpdateFileCheck& f) {
  modal_ = {};
  modal_.kind = Modal::Kind::kUpdateNotNewer;
  bool ok = false;
  const bool same = CompareVersions(f.list.version, InstalledVersion(), &ok) == 0 && ok;
  modal_.title = same ? "This is the version you have" : "This is an older version";
  modal_.text = same ? "It is FM4ever " + f.list.version + ", the version you have. Using it puts FM4ever's own files back as they are in this release."
                     : "It is FM4ever " + f.list.version + ", and you have " + InstalledVersion() +
                           ". A save made with a newer version may not work with an older one.";
  modal_.text2 = "Use it anyway?";
  modal_.details = {{"File", PathToUtf8(update_request_.zip.filename())}};
}

void SetupApp::ModalUpdateSpace(const SpaceCheck& space, uint64_t need) {
  ModalSpace(space, need);
  modal_.text = "Nothing was changed. Free up space on that drive, then try again.";
}

void SetupApp::ModalUpdateProblem(UpdateProblem problem, const std::string& why) {
  modal_ = {};
  modal_.kind = Modal::Kind::kUpdateRefused;
  modal_.tech = why;
  switch (problem) {
    case UpdateProblem::kGameRunning:
      modal_.title = "Close FM4ever first";
      modal_.text = "FM4ever has to be closed while it is updated. Close the game, then try again.";
      modal_.tech.clear();
      break;
    case UpdateProblem::kOtherSetup:
      modal_.title = "Another FM4ever Setup is running";
      modal_.text = "Close the other setup window first: it could start installing while the files are being replaced.";
      modal_.tech.clear();
      break;
    case UpdateProblem::kLockBusy:
      modal_.title = "Another FM4ever Setup is updating";
      modal_.text = "Another setup is updating this folder. Wait until it has finished.";
      modal_.tech.clear();
      break;
    case UpdateProblem::kCantUpdateHere:
      modal_.title = "Can't write to this folder";
#ifdef _WIN32
      modal_.text = "Setup can't update FM4ever here: Windows doesn't let it write to this folder. Move the FM4ever folder "
                    "somewhere you own, or download the new version from the release page and unzip it by hand.";
#else
      modal_.text = "Setup can't update FM4ever here: it can't write to this folder. Move the FM4ever folder somewhere you "
                    "own, or download the new FM4ever Setup AppImage from the release page and open it.";
#endif
      modal_.details = {{"Folder", PathToUtf8(layout_.exe_dir)}};
      modal_.release_page = true;
      break;
    case UpdateProblem::kSetupTooOld:
      modal_.title = "This version needs a newer setup";
#ifdef _WIN32
      modal_.text = "This setup can't put that version in place. Download it from the release page and unzip it over "
                    "FM4ever's folder by hand.";
#else
      modal_.text = "This setup can't put that version in place. Download the new FM4ever Setup AppImage from the release "
                    "page and open it.";
#endif
      modal_.tech.clear();
      modal_.release_page = true;
      break;
    case UpdateProblem::kNotARelease:
      modal_.title = "This file isn't an FM4ever update";
      modal_.text = "This isn't an official FM4ever release: it's damaged, modified or something else. Nothing was changed.";
      modal_.text2 = "Download it again from the release page.";
      modal_.details = {{"File", PathToUtf8(update_request_.zip.filename())}};
      modal_.release_page = true;
      break;
    default:
      modal_.title = "The update didn't start";
      modal_.text = "Nothing was changed. Try again in a moment.";
      break;
  }
}

void SetupApp::StartUpdateFileCheck(fs::path zip, bool allow_not_newer) {
  if (!UpdateIdle()) {
    modal_ = {};
    modal_.kind = Modal::Kind::kUpdateRefused;
    modal_.title = "Setup is busy";
    modal_.text = "Setup is still working. Try again when it has finished.";
    return;
  }
  JoinWorker();
  update_request_ = {};
  update_request_.from_file = true;
  update_request_.zip = std::move(zip);
  update_request_.allow_not_newer = allow_not_newer;
  update_work_ = UpdateWork::kFileCheck;
  job_ = Job::kUpdateCheck;
  worker_done_ = false;
  cancel_ = false;
  update_close_after_ = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    update_view_ = {};
    update_file_ = {};
  }
  modal_ = {};
  modal_.kind = Modal::Kind::kUpdateChecking;
  modal_.title = "Checking the file";
  modal_.text = "Setup is checking that this is a real FM4ever release. Nothing is changed.";
  modal_.details = {{"File", PathToUtf8(update_request_.zip.filename())}};
  worker_ = std::thread([this, in = MakeUpdateInput(update_request_)] {
    UpdateFileCheck f = CheckUpdateFile(in, MakeUpdateHooks());
    UpdateLog("update: the file " + PathToUtf8(in.zip) + ": " + UpdateProblemName(f.problem) + (f.error.empty() ? "" : ": " + f.error));
    {
      std::lock_guard<std::mutex> lock(mu_);
      update_file_ = std::move(f);
    }
    worker_done_ = true;
  });
}

// The update itself, on the worker. Everything up to the swap can be cancelled; the swap can't, and goes back by itself
// if it fails. Then the lock is free, and the new setup finishes the job.
void SetupApp::StartUpdateRun() {
  JoinWorker();
  update_work_ = UpdateWork::kRun;
  job_ = Job::kUpdate;
  worker_done_ = false;
  cancel_ = false;
  update_close_after_ = false;
  update_restart_failed_ = false;
  update_screen_ = UpdateScreen::kNone;
  std::string to = update_request_.version;
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (update_request_.from_file) to = update_file_.list.version;
    update_view_ = {};
    update_view_.from_file = update_request_.from_file;
    // The confirm box's figure (only what changed) until the download knows its own.
    update_view_.download_bytes = update_preview_.have_list && update_preview_.download ? update_preview_.download : update_request_.assets.zip.size;
    update_view_.to = to;
    update_run_ = {};
  }
  worker_ = std::thread([this, in = MakeUpdateInput(update_request_)] {
    UpdateRunResult r = RunUpdate(update_lock_, in, MakeUpdateHooks());
    std::string why;
    bool restart_failed = false;
    if (r.problem == UpdateProblem::kNone) {
      restart_failed = !StartNewSetup(r.downloaded, &why);
      UpdateLog(restart_failed ? "update: the new setup couldn't start: " + why : std::string("update: the new setup is started"));
    }
    {
      std::lock_guard<std::mutex> lock(mu_);
      update_run_ = std::move(r);
      update_restart_failed_ = restart_failed;
      update_restart_why_ = why;
    }
    worker_done_ = true;
  });
}

bool SetupApp::StartNewSetup(uint64_t downloaded, std::string* why) {
  const std::string dir = PathToUtf8(layout_.exe_dir);
  const std::vector<std::string> args = FinishUpdateCommand(layout_.exe_dir, downloaded, options_.headless_update, options_.user_config);
  if (kUpdateRestartsInPlace) {
    // Linux: run in this process's place once the window is closed (RestartWith, from main). Only a
    // file that can't run is a failure here, so the player still sees this setup's message for it.
#ifndef _WIN32
    if (access(args[0].c_str(), X_OK) != 0) {
      if (why) *why = args[0] + " can't be run: " + std::strerror(errno);
      return false;
    }
#endif
    std::lock_guard<std::mutex> lock(mu_);
    restart_args_ = args;
    return true;
  }
  std::vector<const char*> argv;
  for (const std::string& a : args) argv.push_back(a.c_str());
  argv.push_back(nullptr);
  SDL_PropertiesID props = SDL_CreateProperties();
  SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void*)argv.data());
  SDL_SetStringProperty(props, SDL_PROP_PROCESS_CREATE_WORKING_DIRECTORY_STRING, dir.c_str());
  SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
  SDL_Process* proc = SDL_CreateProcessWithProperties(props);
  SDL_DestroyProperties(props);
  if (!proc) {
    if (why) *why = SDL_GetError();
    return false;
  }
  SDL_DestroyProcess(proc);
  return true;
}

std::vector<std::string> SetupApp::TakeRestartArgs() {
  std::vector<std::string> args;
  std::lock_guard<std::mutex> lock(mu_);
  args.swap(restart_args_);
  return args;
}

// After the window is gone (main, after SDL_Quit): the new setup in this process's place (Linux). If the exec
// fails, it is started beside this one; if that fails too, the next start of setup finishes the update (any start
// settles a journal).
int SetupApp::RestartWith(const std::vector<std::string>& args) {
  if (args.empty()) return 0;
  std::fprintf(stderr, "update: the new setup runs in this one's place: %s\n", QuoteCommand(args).c_str());
  const std::string failed = ExecInPlace(args);
  std::string why;
  if (SpawnDetached(args, PathFromUtf8(args[0]).parent_path(), &why)) {
    std::fprintf(stderr, "update: %s; the new setup was started beside instead\n", failed.c_str());
    return 0;
  }
  std::fprintf(stderr, "update: %s; %s. Start FM4ever Setup again: it finishes the update.\n", failed.c_str(), why.c_str());
  return 13;
}

void SetupApp::StartUpdateSettle(int wait_ms) {
  JoinWorker();
  settle_ran_ = true;
  update_work_ = UpdateWork::kSettle;
  job_ = Job::kUpdate;
  worker_done_ = false;
  cancel_ = false;
  {
    std::lock_guard<std::mutex> lock(mu_);
    update_view_ = {};
    update_view_.finishing = true;
    update_view_.stage = UpdateStage::kReplace;
    update_view_.from_file = options_.update_downloaded == 0;
    update_view_.download_bytes = options_.update_downloaded;
    update_settle_ = {};
    update_ports_ = {};
    update_code_done_ = false;
    update_code_kind_ = 0;
    update_code_time_.clear();
    code_error_.clear();
    code_details_.clear();
  }
  worker_ = std::thread([this, wait_ms] {
    SettleOnWorker(wait_ms);
    worker_done_ = true;
  });
}

// On the worker: an earlier update put right, and when the new files are all in, the game code and the end of it. A
// failed build isn't rolled back: the new files are complete and consistent, and the game waits for the build.
void SetupApp::SettleOnWorker(int wait_ms) {
  UpdateSettleResult s = SettleUpdate(update_lock_, layout_.exe_dir, wait_ms, MakeUpdateHooks());
  bool done = false;
  int kind = 0;
  std::string time;
  if (s.outcome == UpdateOutcome::kNeedsGameCode) {
    ContentState st = ComputeState(inv_, layout_, ScanResult{});
    bool game_in = true;
    for (const char* id : {"fm4.disc1", "fm4.tu8"}) {
      const SourceState* src = st.Find(id);
      game_in = game_in && src && src->light == Light::kInstalled;
    }
    {
      std::lock_guard<std::mutex> lock(mu_);
      state_ = std::move(st);
      have_state_ = true;
      update_view_.to = s.summary.to;
    }
    const fs::path& dir = layout_.exe_dir;
    UpdateControl c;
    std::string why;
    if (kit_.ok() && GameCodeReady(kit_, dir)) {
      done = CompleteUpdate(update_lock_, dir, kit_, c, &why);
      kind = 2;
      UpdateLog("update: the game code is already this version's");
    } else if (kit_.ok() && game_in) {
      InstallItem code;
      code.display_name = kGameCodeLine;
      code.bytes = GameCodeWeight();
      {
        std::lock_guard<std::mutex> lock(mu_);
        install_items_ = {code};
        line_state_.assign(1, LineState{});
        install_progress_ = {};
        install_progress_.count = 1;
        install_progress_.current = kGameCodeLine;
        code_building_ = true;
        code_built_ = false;
        update_view_.building = true;
      }
      UpdateLog("update: making the game code");
      const auto t0 = std::chrono::steady_clock::now();
      std::string err, details;
      const bool built = RunGameCodeBuild(0, code.bytes, &err, &details);
      const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      if (cancel_) {
        UpdateLog("update: making the game code was stopped");
      } else if (!built) {
        std::lock_guard<std::mutex> lock(mu_);
        code_error_ = err;
        code_details_ = details;
      } else if (done = CompleteUpdate(update_lock_, dir, kit_, c, &why); !done) {
        std::lock_guard<std::mutex> lock(mu_);
        code_error_ = "The game code couldn't be put in FM4ever's folder.";
        code_details_ = why;
      } else {
        kind = 1;
        time = SecondsText(seconds);
      }
      if (!err.empty()) UpdateLog("update: making the game code failed: " + err);
      std::lock_guard<std::mutex> lock(mu_);
      update_view_.building = false;
      code_built_ = done;
      code_made_ = code_made_ || done;
    } else {
      // No game installed yet: nothing to check or build. The first install does it, and writes the stamp.
      done = CompleteUpdateWithoutGameCode(update_lock_, dir, c, &why);
      kind = 3;
      UpdateLog("update: no game installed, so no game code to make");
    }
    if (!why.empty()) UpdateLog("update: " + why);
    if (done) {
      update_lock_.Release();
      UpdateLog("update: complete: " + s.summary.from + " to " + s.summary.to);
      RefreshGameCode();
      // The manufacturer logos and career opponents of this version, when the installed strings pack is missing or
      // behind (never offered: "it should be a stealth update"); a failure is logged and leaves the update done.
      if (!cancel_) {
        const bool due = StringsUpdate();
        const bool made = QuietStringsStep("update");
        if (due) UpdateLog(made ? "update: the manufacturer logos and career opponents made"
                                : "update: the manufacturer logos and career opponents not made (tried again next time)");
      }
      // The fixes of FM4's own car models this version has, made from the installed packs and Disc 1's car
      // files (an older package, as 4010_pri_70.zip, is replaced whole); quiet as the above.
      if (!cancel_ && !options_.no_writes && !GameRunning() && !AnyFm4everRunning()) {
        QuietCarFixes(layout_, [this](const std::string& line) { UpdateLog("update: " + line); });
      }
      // The last row: installed ported cars and tracks this version has a newer revision of. Nothing is
      // converted here; the done page says so, and Optional content offers them.
      {
        std::lock_guard<std::mutex> lock(mu_);
        update_view_.ports = true;
      }
      const UpdatePorts ports = PortsWithNewerVersion(ComputeState(inv_, layout_, ScanResult{}));
      UpdateLog("update: ported cars with a newer version: " + std::to_string(ports.cars_newer) + " of " +
                std::to_string(ports.cars_in) + ", tracks " + std::to_string(ports.tracks_newer) + " of " +
                std::to_string(ports.tracks_in) + ", arcade cars " + std::to_string(ports.arcade_newer) +
                ", homespaces " + std::to_string(ports.rooms_newer) + " of " + std::to_string(ports.rooms_in));
      std::lock_guard<std::mutex> lock(mu_);
      update_ports_ = ports;
    }
  }
  std::lock_guard<std::mutex> lock(mu_);
  update_settle_ = std::move(s);
  update_code_done_ = done;
  update_code_kind_ = kind;
  update_code_time_ = std::move(time);
}

SetupApp::UpdatePorts SetupApp::PortsWithNewerVersion(const ContentState& st) {
  UpdatePorts p;
  p.cars_in = st.ports_installed;
  p.cars_newer = int(st.behind_ports.size());
  p.tracks_in = st.tracks_installed;
  p.tracks_newer = int(st.behind_tracks.size());
  p.rooms_in = int(st.installed_homespaces.size());  // FM4ever's own homespaces
  p.rooms_newer = int(st.behind_homespaces.size());
  // the arcade set: its installed cars recorded at an older revision than the set's (whether its games' files are here
  // or not; Optional content offers it only when they are)
  const ConverterFiles conv = FindConverter(ExecutableFolder());
  std::vector<ArcadeCar> cars;
  int set_rev = 1;
  if (conv.ok() && LoadArcadeRegistry(conv.root / "scripts" / "data" / "arcade_cars.json", cars, nullptr, &set_rev)) {
    const PortsRecord record = LoadPortsRecord(PortsRecordPath(layout_));
    for (const ArcadeCar& c : cars) {
      if (IsPackageInstalled(layout_, c.package) && record.Rev(c.package) < set_rev) ++p.arcade_newer;
    }
  }
  return p;
}

void SetupApp::RememberFailure(UpdateProblem problem, const std::string& error) {
  update_failed_ = problem;
  update_failed_error_ = error;
  update_details_open_ = false;
  update_screen_ = UpdateScreen::kFailed;
}

void SetupApp::AfterRun(const UpdateRunResult& r) {
  switch (r.problem) {
    case UpdateProblem::kNone:
      if (update_restart_failed_) {
        modal_ = {};
        modal_.kind = Modal::Kind::kUpdateRefused;
        modal_.title = "Setup has to be started again";
        modal_.text = "FM4ever's new files are in place, but the new setup didn't start by itself. Close this window and start setup again: it finishes the update.";
        modal_.tech = update_restart_why_;
      } else {
        quit_ = true;  // the new setup carries on (and takes the lock when this one is gone)
      }
      break;
    case UpdateProblem::kCancelled:
      if (update_close_after_) quit_ = true;
      break;
    case UpdateProblem::kCouldNotGoBack:
      update_blocked_ = r.blocked;
      update_failed_error_ = r.error;
      update_details_open_ = false;
      update_screen_ = UpdateScreen::kPartWay;
      break;
    case UpdateProblem::kEarlierUpdate:
      StartUpdateSettle(1000);
      break;
    case UpdateProblem::kNoSpace:
      ModalUpdateSpace(r.space, r.space_needed);
      break;
    case UpdateProblem::kNotNewer: {
      UpdateFileCheck f;
      f.list = r.list;
      ModalUpdateNotNewer(f);
      break;
    }
    case UpdateProblem::kGameRunning:
    case UpdateProblem::kOtherSetup:
    case UpdateProblem::kCantUpdateHere:
    case UpdateProblem::kLockBusy:
    case UpdateProblem::kSetupTooOld:
      ModalUpdateProblem(r.problem, r.error);
      break;
    default:
      RememberFailure(r.problem, r.error);  // the files are as they were
      break;
  }
}

// What the work on the worker came to. On the UI thread, or the headless wait.
void SetupApp::OnUpdateWorkDone() {
  const UpdateWork work = update_work_;
  update_work_ = UpdateWork::kNone;
  if (work == UpdateWork::kFileCheck) {
    UpdateFileCheck f;
    {
      std::lock_guard<std::mutex> lock(mu_);
      f = update_file_;
    }
    modal_ = {};
    switch (f.problem) {
      case UpdateProblem::kNone: ModalUpdateFile(f); break;
      case UpdateProblem::kNotNewer: ModalUpdateNotNewer(f); break;
      case UpdateProblem::kNoSpace: ModalUpdateSpace(f.space, f.space_needed); break;
      case UpdateProblem::kCancelled:
        if (update_close_after_) quit_ = true;
        break;
      default: ModalUpdateProblem(f.problem, f.error); break;
    }
    return;
  }
  if (work == UpdateWork::kRun) {
    UpdateRunResult r;
    {
      std::lock_guard<std::mutex> lock(mu_);
      r = update_run_;
    }
    AfterRun(r);
    return;
  }
  if (work != UpdateWork::kSettle) return;
  UpdateSettleResult s;
  bool code_done;
  {
    std::lock_guard<std::mutex> lock(mu_);
    s = update_settle_;
    code_done = update_code_done_;
  }
  const auto carry_on = [&] {
    update_screen_ = UpdateScreen::kNone;
    // After a retry the install may have changed under what was shown: the lights again.
    if (normal_started_) {
      if (!options_.headless_update) StartScan({}, false);
    } else {
      BeginNormalStart();
    }
  };
  if (s.busy) {
    update_screen_ = UpdateScreen::kAnother;
    update_retry_at_ = SDL_GetTicks() + 2000;
    return;
  }
  switch (s.outcome) {
    case UpdateOutcome::kCouldNotGoBack:
      update_blocked_ = s.blocked;
      update_failed_error_ = s.error;
      update_screen_ = UpdateScreen::kPartWay;
      break;
    case UpdateOutcome::kDamaged:
      update_failed_error_ = s.error;
      update_screen_ = UpdateScreen::kDamaged;
      break;
    case UpdateOutcome::kNeedsGameCode:
      update_summary_ = s.summary;
      if (code_done) {
        update_unfinished_ = false;
        carry_on();
        update_screen_ = UpdateScreen::kDone;
      } else {
        update_details_open_ = false;
        update_screen_ = UpdateScreen::kBuildFailed;
      }
      break;
    case UpdateOutcome::kRolledBack:
      carry_on();
      if (!s.summary.from.empty()) {
        modal_ = {};
        modal_.kind = Modal::Kind::kUpdateRefused;
        modal_.title = "The last update didn't finish";
        modal_.text = "FM4ever is back to " + s.summary.from + ", exactly as it was. Nothing of yours was changed.";
      }
      break;
    default:
      carry_on();
      break;
  }
}

bool SetupApp::WaitForUpdateWork() {
  while (job_ == Job::kUpdate || job_ == Job::kUpdateCheck) {
    while (!worker_done_) SDL_Delay(20);
    JoinWorker();
    job_ = Job::kNone;
    OnUpdateWorkDone();
  }
  if (update_screen_ == UpdateScreen::kDone) update_screen_ = UpdateScreen::kNone;
  return update_screen_ == UpdateScreen::kNone;
}

int SetupApp::AutoFinishUpdate(std::string* report) {
  WaitForUpdateWork();
  int code = 0;
  std::string what = "update: settled";
  switch (update_screen_) {
    case UpdateScreen::kBuildFailed:
      code = 20;
      what = "update: the game code wasn't built: " + code_error_ + "\n" + code_details_;
      break;
    case UpdateScreen::kPartWay:
      code = 21;
      what = "update: could not go back: " + update_failed_error_;
      for (const std::string& b : update_blocked_) what += "\nblocked: " + b;
      break;
    case UpdateScreen::kDamaged:
      code = 22;
      what = "update: the journal is damaged and the install isn't complete by its list: nothing touched";
      break;
    case UpdateScreen::kAnother:
      code = 23;
      what = "update: another setup holds the lock";
      break;
    default:
      break;
  }
  // For the tests: whether this install would be offered an update.
  const std::string can_update = std::string("update: this install can be updated: ") + (InstallCanUpdate() ? "yes" : "no");
  std::error_code ec;
  if (code || fs::exists(LongPath(layout_.paths.user / "fm4_update.log"), ec)) UpdateLog(what + " (exit " + std::to_string(code) + ")");
  *report = what + "\n" + can_update;
  return code;
}

int SetupApp::AutoUpdateFrom(const fs::path& zip, std::string* report) {
  if (!WaitForUpdateWork()) {
    const int code = AutoFinishUpdate(report);
    return code ? code : 14;
  }
  StartUpdateFileCheck(zip, false);
  WaitForUpdateWork();
  UpdateFileCheck f;
  {
    std::lock_guard<std::mutex> lock(mu_);
    f = update_file_;
  }
  if (f.problem != UpdateProblem::kNone) {
    *report = std::string("refused: ") + UpdateProblemName(f.problem) + ": " + f.error;
    UpdateLog("update: " + *report + " (exit " + std::to_string(UpdateExitCode(f.problem)) + ")");
    return UpdateExitCode(f.problem);
  }
  modal_ = {};
  StartUpdateRun();
  while (!worker_done_) SDL_Delay(20);
  JoinWorker();
  job_ = Job::kNone;
  update_work_ = UpdateWork::kNone;
  UpdateRunResult r;
  {
    std::lock_guard<std::mutex> lock(mu_);
    r = update_run_;
  }
  const int code = r.problem == UpdateProblem::kNone ? (update_restart_failed_ ? 13 : 0) : UpdateExitCode(r.problem);
  *report = r.problem == UpdateProblem::kNone ? std::string("swapped: the new setup finishes it")
                                              : std::string("stopped: ") + UpdateProblemName(r.problem) + (r.error.empty() ? "" : ": " + r.error);
  for (const std::string& b : r.blocked) *report += "\nblocked: " + b;
  UpdateLog("update: " + *report + " (exit " + std::to_string(code) + ")");
  return code;
}

#if defined(FM4EVER_UPDATE_TEST) && FM4EVER_UPDATE_TEST
int SetupApp::AutoUpdateLatest(std::string* report) {
  if (!WaitForUpdateWork()) {
    const int code = AutoFinishUpdate(report);
    return code ? code : 14;
  }
  std::string json;
  if (!UpdateTestLatestReply(json)) {
    *report = "no latest.json in the test build's folder";
    return 2;
  }
  const UpdateCheckResult r = EvaluateLatestRelease(json, InstalledVersion(), FM4EVER_RELEASES_PAGE);
  if (r.kind != UpdateCheckResult::Kind::kNewer || !r.can_update) {
    *report = "nothing to update to: " + r.why + r.no_update_why;
    return 2;
  }
  UpdateRequest q;
  q.assets = r.assets;
  q.version = r.latest;
  q.page = r.page;
  std::string why;
  const UpdateProblem problem = UpdateChecks(MakeUpdateInput(q), &why);
  if (problem != UpdateProblem::kNone) {
    *report = std::string("refused: ") + UpdateProblemName(problem) + ": " + why;
    UpdateLog("update: " + *report);
    return UpdateExitCode(problem);
  }
  update_request_ = q;
  StartUpdateRun();
  while (!worker_done_) SDL_Delay(20);
  JoinWorker();
  job_ = Job::kNone;
  update_work_ = UpdateWork::kNone;
  UpdateRunResult res;
  {
    std::lock_guard<std::mutex> lock(mu_);
    res = update_run_;
  }
  *report = std::string(res.problem == UpdateProblem::kNone ? "swapped: the new setup finishes it" : UpdateProblemName(res.problem)) +
            (res.error.empty() ? "" : ": " + res.error);
  for (const std::string& b : res.blocked) *report += "\nblocked: " + b;
  UpdateLog("update: " + *report);
  return res.problem == UpdateProblem::kNone ? (update_restart_failed_ ? 13 : 0) : UpdateExitCode(res.problem);
}
#endif

bool SetupApp::PlayReady() {
  std::error_code ec;
  if (!fs::exists(layout_.exe_dir / kGameExeName, ec) || !ProfileOk() || GameRunning() || job_ != Job::kNone || arcade_busy_) return false;
  std::lock_guard<std::mutex> lock(mu_);
  // the game code ready by the game's own rule: never PLAY while the game would refuse it
  if (!have_state_ || (!code_ready_ && (kit_.ok() || code_checked_))) return false;
  for (const char* id : {"fm4.disc1", "fm4.disc2", "fm4.tu8"}) {
    const SourceState* s = state_.Find(id);
    if (!s || s->light != Light::kInstalled) return false;
  }
  return true;
}

void SetupApp::StartGame() {
  const std::string exe8 = PathToUtf8(layout_.exe_dir / kGameExeName);
  SDL_PropertiesID props = SDL_CreateProperties();
  const char* args[] = {exe8.c_str(), nullptr};
  SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void*)args);
  const std::string dir8 = PathToUtf8(layout_.exe_dir);
  SDL_SetStringProperty(props, SDL_PROP_PROCESS_CREATE_WORKING_DIRECTORY_STRING, dir8.c_str());
  SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
  if (SDL_Process* proc = SDL_CreateProcessWithProperties(props)) SDL_DestroyProcess(proc);
  SDL_DestroyProperties(props);
}

// The progress page: the player's 02A, 02B and 02C. A row per step; the overall bar counts them by their usual time.
void SetupApp::PageUpdate() {
  UpdateView v;
  InstallProgress code;
  bool with_update = true;
  {
    std::lock_guard<std::mutex> lock(mu_);
    v = update_view_;
    code = install_progress_;
    with_update = state_.NeedsUpdate();
  }
  if (v.finishing && v.to.empty()) {
    // A start of setup putting an earlier update right; usually over in a moment.
    Heading("CHECKING THE LAST UPDATE");
    ImGui::Dummy(ImVec2(0, S(2)));
    Paragraph("Setup is putting an earlier update right. Keep this window open.", kMuted);
    return;
  }
  Heading(v.finishing ? "FINISHING THE UPDATE" : "UPDATING FM4EVER");
  ImGui::Dummy(ImVec2(0, S(2)));
  Paragraph(v.finishing && v.strings ? std::string("Making the manufacturer logos and career opponents from your game "
                                                   "files.")
            : v.finishing ? "FM4ever " + v.to + " is in place. The game code is recompiled for this PC from your own " +
                              (with_update ? "Disc 1 and Title Update." : "Disc 1.")
                        : "Setup is putting FM4ever " + v.to + " in place. Keep this window open; it takes a few minutes.",
            kMuted);
  ImGui::Dummy(ImVec2(0, S(6)));
  // The rows, and which one is running.
  struct Row {
    std::string name, size;
  };
  std::vector<Row> rows;
  if (!v.from_file) rows.push_back({"Download FM4ever " + v.to, v.download_bytes ? RoundSize(v.download_bytes) : ""});
  rows.push_back({"Validate FM4ever update", ""});
  rows.push_back({"Replace FM4ever's files", ""});
  rows.push_back({"Recompile the game code for this PC", ""});
  // the player's 02A: the fifth row; only looked for here, never converted
  rows.push_back({"Look for ported cars with a newer version", ""});
  const size_t first = v.from_file ? 0 : 1;  // the check's row
  size_t cur = first;
  if (v.finishing) cur = v.ports ? first + 3 : first + 2;
  else if (v.stage == UpdateStage::kChecks || v.stage == UpdateStage::kDownload) cur = 0;
  else if (v.stage == UpdateStage::kReplace) cur = first + 1;

  const float frac = v.ports ? 0.5f
                     : v.strings ? 1.0f  // the game code's row, done; the step's own line below
                     : v.building ? (code.current_total ? float(double(code.current_done) / double(code.current_total)) : 0.0f)
                                  : (v.total ? std::min(1.0f, float(double(v.done) / double(v.total))) : 0.0f);
  // Their usual share of the time, roughly.
  const float weights_download[] = {0.30f, 0.05f, 0.05f, 0.58f, 0.02f}, weights_file[] = {0.10f, 0.05f, 0.83f, 0.02f};
  const float* weights = v.from_file ? weights_file : weights_download;
  float overall = 0;
  for (size_t k = 0; k < cur; ++k) overall += weights[k];
  overall += weights[cur] * frac;

  std::string current, nums;
  if (v.finishing && v.ports) {
    current = "LOOKING FOR PORTED CARS WITH A NEWER VERSION";
  } else if (v.finishing && v.strings) {
    current = "MANUFACTURER LOGOS AND CAREER OPPONENTS";
    nums = code.phase;
  } else if (v.finishing) {
    current = "RECOMPILING GAME CODE";
    nums = v.building ? code.phase : std::string();
  } else {
    char buf[64];
    switch (v.stage) {
      case UpdateStage::kChecks:
        current = "GETTING READY";
        break;
      case UpdateStage::kDownload:
        current = "DOWNLOADING FM4EVER " + v.to;
        std::snprintf(buf, sizeof(buf), v.total < 9950000ull ? "%.1f of %.1f MB \xC2\xB7 %d %%" : "%.0f of %.0f MB \xC2\xB7 %d %%", double(v.done) / 1e6,
                      double(v.total) / 1e6, int(frac * 100));
        if (v.total) nums = buf;
        break;
      case UpdateStage::kCheck:
        current = "VALIDATING FM4EVER UPDATE";
        break;
      case UpdateStage::kStage:
        current = "UNPACKING THE NEW FILES";
        std::snprintf(buf, sizeof(buf), "%.0f of %.0f MB", double(v.done) / 1e6, double(v.total) / 1e6);
        if (v.total) nums = buf;
        break;
      case UpdateStage::kReplace:
        current = "REPLACING FM4EVER'S FILES";
        if (v.total) nums = std::to_string(v.done) + " of " + std::to_string(v.total) + " files";
        break;
    }
  }
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 o = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float inner = w - S(40);
  const std::string overall_nums = "step " + std::to_string(cur + 1) + " of " + std::to_string(rows.size());
  auto nums_w = [&](const std::string& s) { return body_->CalcTextSizeA(S(13.5f), FLT_MAX, 0, s.c_str()).x; };
  const float head_w = head_->CalcTextSizeA(S(16), FLT_MAX, 0, current.c_str()).x;
  const bool current_two = head_w + S(20) + nums_w(nums) > inner;
  const float line = S(16) * 1.3f;
  const float y0 = S(16), bar0 = y0 + line + S(6), y1 = bar0 + S(14) + S(16);
  const float nums1 = current_two ? y1 + line + S(2) : y1 + S(1);
  const float bar1 = (current_two ? nums1 + line : y1 + line) + S(6);
  const float h = bar1 + S(10) + S(16);
  dl->AddRectFilled(o, ImVec2(o.x + w, o.y + h), kPanel, S(10));
  dl->AddRect(o, ImVec2(o.x + w, o.y + h), kLine, S(10));
  auto bar = [&](float by, float f, ImU32 col, float bh) {
    const ImVec2 a(o.x + S(20), o.y + by), b(o.x + w - S(20), o.y + by + bh);
    dl->AddRectFilled(a, b, Rgb(0x060606), bh / 2);
    if (f > 0) dl->AddRectFilled(a, ImVec2(a.x + (b.x - a.x) * std::min(f, 1.0f), b.y), col, bh / 2);
  };
  dl->AddText(head_, S(16), ImVec2(o.x + S(20), o.y + y0), kText, "OVERALL");
  dl->AddText(body_, S(13.5f), ImVec2(o.x + w - S(20) - nums_w(overall_nums), o.y + y0 + S(1)), kMuted, overall_nums.c_str());
  bar(bar0, overall, kAccent, S(14));
  dl->AddText(head_, S(16), ImVec2(o.x + S(20), o.y + y1), kText, Elide(head_, S(16), current, inner).c_str());
  if (!nums.empty()) {
    const std::string shown = Elide(body_, S(13.5f), nums, inner);
    dl->AddText(body_, S(13.5f), ImVec2(current_two ? o.x + S(20) : o.x + w - S(20) - nums_w(shown), o.y + nums1), kMuted, shown.c_str());
  }
  bar(bar1, frac, kFm4Grey, S(10));
  ImGui::Dummy(ImVec2(w, h + S(14)));
  ImGui::PushStyleColor(ImGuiCol_ChildBg, kRow);
  ImGui::PushStyleColor(ImGuiCol_Border, kLine);
  ImGui::BeginChild("##update_rows", ImVec2(0, 0), ImGuiChildFlags_Borders);
  ImDrawList* ql = ImGui::GetWindowDrawList();
  for (size_t i = 0; i < rows.size(); ++i) {
    const ImVec2 r = ImGui::GetCursorScreenPos();
    const float rw = ImGui::GetContentRegionAvail().x;
    const float rh = S(35);
    const bool done = i < cur, is_cur = i == cur;
    if (is_cur) ql->AddRectFilled(r, ImVec2(r.x + rw, r.y + rh), kSelected);
    ql->AddLine(ImVec2(r.x, r.y + rh - 1), ImVec2(r.x + rw, r.y + rh - 1), kLine);
    const ImVec2 c(r.x + S(24), r.y + rh / 2);
    if (done) DrawGlyphCircle(ql, c, S(10), kGreen, Glyph::kCheck, true);
    else if (is_cur) DrawGlyphCircle(ql, c, S(10), kFm4Grey, Glyph::kPlay, true);
    else DrawGlyphCircle(ql, c, S(10), kDim, Glyph::kDot, false);
    const ImVec2 ts = body_->CalcTextSizeA(S(13.5f), FLT_MAX, 0, rows[i].size.c_str());
    ql->AddText(bold_, S(14), ImVec2(r.x + S(48), r.y + S(8)), done || is_cur ? kText : kMuted,
                Elide(bold_, S(14), rows[i].name, rw - S(48) - ts.x - S(28)).c_str());
    ql->AddText(body_, S(13.5f), ImVec2(r.x + rw - S(14) - ts.x, r.y + S(8)), kMuted, rows[i].size.c_str());
    ImGui::Dummy(ImVec2(rw, rh));
    // In a short window the running row stays in view, as on the install's list.
    if (is_cur && queue_scrolled_ != i) {
      ImGui::SetScrollHereY(1.0f);
      queue_scrolled_ = i;
    }
  }
  ImGui::EndChild();
  ImGui::PopStyleColor(2);
}

// The update's whole-window screens, laid out as the uninstaller's: the player's 03, 04A and 04B, and the ones
// the pictures didn't need.
void SetupApp::ScreenUpdate(float w, float h) {
  struct TextRow {
    std::string key, value;
    ImU32 color;
  };
  std::string title, text, tech, list_heading, code_error, code_details, to, code_time;
  std::vector<TextRow> rows;
  std::vector<std::string> list, notes;  // list: the files still to put back, by full path
  bool ok_icon = false;
  int code_kind = 0;
  UpdatePorts ports;
  {
    std::lock_guard<std::mutex> lock(mu_);
    code_error = code_error_;
    code_details = code_details_;
    to = update_view_.to;
    code_kind = update_code_kind_;
    code_time = update_code_time_;
    ports = update_ports_;
  }
  const std::string cur = FM4EVER_VERSION_STRING;
  switch (update_screen_) {
    case UpdateScreen::kDone: {
      const UpdateSummary& s = update_summary_;
      title = "FM4ever " + s.to + " is ready";
      ok_icon = true;
      text = "Updated from " + s.from + ". Your saves, settings, profile and installed content were kept.";
      rows.push_back({"Game code",
                      code_kind == 1   ? "Recompiled for this PC (" + code_time + ")"
                      : code_kind == 2 ? std::string("Already right for this version")
                                       : std::string("Recompiled when Disc 1 and the Title Update are installed"),
                      kText});
      if (s.total) {
        const size_t same = s.total > s.replaced ? s.total - s.replaced : 0;
        rows.push_back({"Files replaced",
                        std::to_string(s.replaced) + " of " + std::to_string(s.total) +
                            (same ? " (" + std::to_string(same) + (same == 1 ? " was" : " were") + " already the newest)" : std::string()),
                        kText});
      }
      if (s.removed) rows.push_back({"Files removed", std::to_string(s.removed) + " no longer in FM4ever", kText});
      if (s.settings_kept) rows.push_back({"Settings", "You had changed FM4ever's settings file by hand: your copy is kept beside the new one.", kYellow});
      // Installed ported cars and tracks this version has a newer version of: said,
      // never changed until the player asks.
      auto newer = [](int n) {
        return n == 1 ? std::string("1 has a newer version. Setup doesn't change it until you say so.")
                      : std::to_string(n) + " have a newer version. Setup doesn't change them until you say so.";
      };
      if (ports.cars_in) rows.push_back({"Ported cars", ports.cars_newer ? newer(ports.cars_newer) : "All up to date", ports.cars_newer ? kYellow : kText});
      if (ports.tracks_in) rows.push_back({"Ported tracks", ports.tracks_newer ? newer(ports.tracks_newer) : "All up to date", ports.tracks_newer ? kYellow : kText});
      if (ports.arcade_newer) rows.push_back({"Arcade cars", newer(ports.arcade_newer), kYellow});
      if (ports.rooms_in) rows.push_back({"Homespaces", ports.rooms_newer ? newer(ports.rooms_newer) : "All up to date", ports.rooms_newer ? kYellow : kText});
      notes = s.notes;
      break;
    }
    case UpdateScreen::kFailed: {
      title = "The update didn't finish";
      text = "FM4ever is back to " + cur + ", exactly as it was. Nothing of yours was changed.";
      std::string wrong, what_to_do;
      const std::string again = "Press Try again. If it keeps failing, download the zip from the release page and use UPDATE FROM A FILE on App options.";
      switch (update_failed_) {
        case UpdateProblem::kNotARelease:
          wrong = update_request_.from_file ? "The file is not the one FM4ever published: it is damaged or was changed. Nothing from it was used."
                                            : "The download is not the one FM4ever published: it is damaged or was cut short. Nothing from it was used.";
          what_to_do = again;
          break;
        case UpdateProblem::kOffline:
          wrong = "Setup couldn't reach GitHub: this PC may be offline.";
          what_to_do = "Check the connection and press Try again. With no internet here, download the zip on another PC and use UPDATE FROM A FILE on App options.";
          break;
        case UpdateProblem::kNetwork:
          wrong = "The connection broke off during the download.";
          what_to_do = again;
          break;
        case UpdateProblem::kCertificate:
          wrong = "The secure connection to GitHub was refused, so nothing was downloaded. Something between this PC and GitHub may be in the way.";
          what_to_do = again;
          break;
        case UpdateProblem::kHostRefused:
          wrong = "GitHub sent the download somewhere setup doesn't know, so setup refused it.";
          what_to_do = "Download the zip from the release page and use UPDATE FROM A FILE on App options.";
          break;
        case UpdateProblem::kDisk:
          wrong = "Setup couldn't write the new files: the drive may be full, or something is holding them.";
          what_to_do = "Free some space on the drive, then press Try again.";
          break;
        default:
          wrong = "A file couldn't be replaced: another program is using it. Everything was put back.";
          what_to_do = "Close other windows that use FM4ever's folder (Explorer, an antivirus scan), then press Try again.";
          break;
      }
      if (!to.empty()) rows.push_back({"Tried to install", "FM4ever " + to, kText});
      rows.push_back({"What went wrong", wrong, kYellow});
      rows.push_back({"Try", what_to_do, kText});
      tech = update_failed_error_;
      break;
    }
    case UpdateScreen::kPartWay: {
      title = "FM4ever is part way between versions";
      text = "Setup couldn't put a file back, so FM4ever won't start until the update is finished or undone.";
      const std::string first = update_blocked_.empty() ? std::string() : update_blocked_.front();
#ifdef _WIN32
      rows.push_back({"Why", first.empty() ? std::string("Windows doesn't let setup write to this folder.") : first + " is in use by another program.", kYellow});
      rows.push_back({"Do this", "Close other windows that use FM4ever's folder (Explorer, an antivirus scan), then press Finish going back. "
                                 "Setup also offers this every time it starts until it is done.", kText});
#else
      rows.push_back({"Why", first.empty() ? std::string("Setup can't write to this folder.") : first + " couldn't be moved back.", kYellow});
      rows.push_back({"Do this", "Check that FM4ever's folder can be written to, then press Finish going back. "
                                 "Setup also offers this every time it starts until it is done.", kText});
#endif
      list_heading = "STILL TO PUT BACK";
      for (const std::string& b : update_blocked_) list.push_back(PathToUtf8((layout_.exe_dir / PathFromUtf8(b)).make_preferred()));
      tech = update_failed_error_;
      break;
    }
    case UpdateScreen::kDamaged:
      title = "Setup can't tell how the last update ended";
      text = "The notes setup keeps during an update are damaged, so it hasn't touched anything. FM4ever may not start until this is repaired.";
#ifdef _WIN32
      rows.push_back({"Do this", "Unzip the release by hand over FM4ever's folder, from the release page or your own copy, then press Check again.", kText});
#else
      // The AppImage copies over a damaged journal (fm4setup/program_copy.h ProgramCopyRefusal), then this setup clears it.
      rows.push_back({"Do this", "Open the newest FM4ever Setup AppImage, from the release page or your own copy. It puts FM4ever's files back.", kText});
#endif
      tech = update_failed_error_;
      break;
    case UpdateScreen::kAnother:
      title = "Another FM4ever Setup is updating";
      text = "Another setup is updating this folder. This window carries on by itself when it has finished.";
      break;
    case UpdateScreen::kBuildFailed:
      title = "The game code wasn't recompiled";
      text = code_error.empty() ? "Stopped. FM4ever won't start until the game code for this PC is recompiled."
                                : code_error + " FM4ever won't start until the game code is recompiled.";
      if (!to.empty()) rows.push_back({"Now in place", "FM4ever " + to, kText});
      tech = code_details;
      break;
    case UpdateScreen::kNone:
      break;
  }

  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(34), S(28)));
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(10), S(8)));
  const float footer_h = S(66);
  ImGui::BeginChild("##update_screen", ImVec2(w, h - footer_h), ImGuiChildFlags_AlwaysUseWindowPadding);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  {
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const float logo = S(52);
    if (logo_) dl->AddImage(ImTextureRef(logo_), o, ImVec2(o.x + logo, o.y + logo));
    dl->AddText(head_, S(22), ImVec2(o.x + (logo_ ? logo + S(10) : 0), o.y + S(12)), kText, "FM4ever");
    ImGui::Dummy(ImVec2(logo, logo + S(14)));
  }
  {
    std::string upper = title;
    for (char& c : upper) c = char(std::toupper(static_cast<unsigned char>(c)));
    const ImVec2 o = ImGui::GetCursorScreenPos();
    DrawGlyphCircle(dl, ImVec2(o.x + S(17), o.y + S(17)), S(17), ok_icon ? kGreen : kYellow, ok_icon ? Glyph::kCheck : Glyph::kBang, true);
    ImGui::SetCursorScreenPos(ImVec2(o.x + S(46), o.y));
    ImGui::PushFont(head_, 30.0f);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
    ImGui::TextUnformatted(upper.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    ImGui::SetCursorScreenPos(ImVec2(o.x, ImGui::GetCursorScreenPos().y));
  }
  ImGui::Dummy(ImVec2(0, S(4)));
  Paragraph(text, kMuted);
  ImGui::Dummy(ImVec2(0, S(8)));
  const float avail = ImGui::GetContentRegionAvail().x;
  const float key_col = avail < S(560) ? 0 : S(190);
  const float wrap_w = std::min(key_col ? avail - key_col : avail - S(16), S(760));
  for (const TextRow& r : rows) {
    ImGui::PushStyleColor(ImGuiCol_Text, kDim);
    ImGui::TextUnformatted(r.key.c_str());
    ImGui::PopStyleColor();
    if (key_col) ImGui::SameLine(S(34) + key_col);
    else ImGui::SetCursorPosX(S(34) + S(16));
    ImGui::PushStyleColor(ImGuiCol_Text, r.color);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap_w);
    ImGui::TextUnformatted(r.value.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
  }
  if (!list.empty()) {
    ImGui::Dummy(ImVec2(0, S(8)));
    ImGui::PushFont(head_, 16.0f);
    ImGui::TextUnformatted(list_heading.c_str());
    ImGui::PopFont();
    size_t shown = 0;
    for (const std::string& path : list) {
      if (++shown > 12) break;
      PathText(PathFromUtf8(path), ImGui::GetContentRegionAvail().x, kText);
      ImGui::SetCursorPosX(S(34) + S(16));
      ImGui::PushStyleColor(ImGuiCol_Text, kYellow);
      ImGui::TextUnformatted("in use by another program");
      ImGui::PopStyleColor();
    }
    if (list.size() > 12) Paragraph("and " + std::to_string(list.size() - 12) + " more", kDim);
  }
  if (!notes.empty()) {
    ImGui::Dummy(ImVec2(0, S(8)));
    ImGui::PushFont(head_, 16.0f);
    ImGui::TextUnformatted("WHAT'S NEW");
    ImGui::PopFont();
    for (const std::string& n : notes) Paragraph("\xE2\x80\xA2  " + n, kText);
  }
  if (!tech.empty()) {
    ImGui::Dummy(ImVec2(0, S(8)));
    const ImVec2 a = ImGui::GetCursorScreenPos();
    dl->AddLine(a, ImVec2(a.x + avail, a.y), kLine);
    ImGui::Dummy(ImVec2(0, S(6)));
    if (Button(update_details_open_ ? "Hide details" : "Details", false, true)) update_details_open_ = !update_details_open_;
    if (update_details_open_) {
      ImGui::SameLine();
      if (Button("Copy details", false, true)) SDL_SetClipboardText((title + ": " + tech).c_str());
      ImGui::PushFont(body_, 13.0f);
      ImGui::PushStyleColor(ImGuiCol_Text, kDim);
      ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x);
      ImGui::TextUnformatted(tech.c_str());
      ImGui::PopTextWrapPos();
      ImGui::PopStyleColor();
      ImGui::PopFont();
    }
  }
  ImGui::EndChild();
  ImGui::PopStyleVar(2);

  // The footer.
  ImGui::PushStyleColor(ImGuiCol_ChildBg, kFooter);
  ImGui::BeginChild("##update_footer", ImVec2(w, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
  const ImVec2 o = ImGui::GetWindowPos();
  const ImVec2 sz = ImGui::GetWindowSize();
  ImGui::GetWindowDrawList()->AddLine(o, ImVec2(o.x + sz.x, o.y), kLine);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(S(12), 0));
  enum Action { kToPages, kQuit, kAgain, kPlay, kReleasePage, kFolder, kShowUpdates };
  struct Btn {
    const char* label;
    Action action;
    bool primary, enabled;
  };
  std::vector<Btn> btns;
  const bool free_to_act = job_ == Job::kNone;
  // A release page to open (none while the address is a .invalid placeholder, as test builds may set).
  const bool page = std::strstr(FM4EVER_RELEASES_PAGE, ".invalid") == nullptr || shot_updating_;
  switch (update_screen_) {
    case UpdateScreen::kDone:
      // To Optional content, where the rows with a newer version are
      if (ports.cars_newer || ports.arcade_newer) btns.push_back({"Show the cars to update", kShowUpdates, false, true});
      else if (ports.tracks_newer) btns.push_back({"Show the tracks to update", kShowUpdates, false, true});
      else if (ports.rooms_newer) btns.push_back({"Show the homespaces to update", kShowUpdates, false, true});
      btns.push_back({"Close", kToPages, false, true});
      btns.push_back({"Play FM4ever", kPlay, true, shot_updating_ != 0 || PlayReady()});
      break;
    case UpdateScreen::kFailed:
      if (page) btns.push_back({"Open the release page", kReleasePage, false, true});
      btns.push_back({"Close", kToPages, false, true});
      btns.push_back({"Try again", kAgain, true, free_to_act});
      break;
    case UpdateScreen::kPartWay:
      btns.push_back({"Open the folder", kFolder, false, true});
      btns.push_back({"Close", kQuit, false, true});
      btns.push_back({"Finish going back", kAgain, true, free_to_act});
      break;
    case UpdateScreen::kDamaged:
      if (page) btns.push_back({"Open the release page", kReleasePage, false, true});
      btns.push_back({"Open the folder", kFolder, false, true});
      btns.push_back({"Close", kQuit, false, true});
      btns.push_back({"Check again", kAgain, true, free_to_act});
      break;
    case UpdateScreen::kAnother:
      btns.push_back({"Close", kQuit, true, true});
      break;
    case UpdateScreen::kBuildFailed:
      btns.push_back({"Close", kToPages, false, free_to_act});
      btns.push_back({"Try again", kAgain, true, free_to_act});
      break;
    case UpdateScreen::kNone:
      break;
  }
  auto width_of = [&](const char* label) {
    ImGui::PushFont(bold_, 15.0f);
    const float bw = ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2 + S(4);
    ImGui::PopFont();
    return std::max(bw, S(110));
  };
  float total = 0;
  for (const Btn& b : btns) total += width_of(b.label) + (total > 0 ? S(12) : 0.0f);
  ImGui::SetCursorScreenPos(ImVec2(o.x + sz.x - S(34) - total, o.y + sz.y / 2 - ImGui::GetFrameHeight() / 2));
  int pressed = -1;
  for (size_t i = 0; i < btns.size(); ++i) {
    if (i) ImGui::SameLine();
    if (Button(btns[i].label, btns[i].primary, btns[i].enabled, width_of(btns[i].label))) pressed = btns[i].action;
  }
  ImGui::PopStyleVar();
  ImGui::EndChild();
  ImGui::PopStyleColor();
  switch (pressed) {
    case kToPages:
      if (update_screen_ == UpdateScreen::kBuildFailed) {
        // The journal stays: the next start, or a build from Required game files, ends the update.
        update_lock_.Release();
        update_unfinished_ = true;
        update_screen_ = UpdateScreen::kNone;
        if (normal_started_) StartScan({}, false);
        else BeginNormalStart();
      } else {
        update_screen_ = UpdateScreen::kNone;
      }
      break;
    case kQuit: quit_ = true; break;
    case kAgain:
      if (update_screen_ == UpdateScreen::kFailed) StartUpdateRun();
      else StartUpdateSettle(0);  // the journal again: going back, or the game code
      break;
    case kPlay:
      StartGame();
      update_screen_ = UpdateScreen::kNone;
      break;
    case kReleasePage: OpenReleasePage(FM4EVER_RELEASES_PAGE); break;
    case kFolder: OpenFolder(layout_.exe_dir); break;
    case kShowUpdates:
      update_screen_ = UpdateScreen::kNone;
      page_ = Page::kContent;
      start_page_chosen_ = true;  // the first scan, still running, doesn't move the window elsewhere
      // the ported groups open, so the rows to update are in view
      for (const char* g : {"g.homespaces", "g.dlc", "g.fm3", "g.fm1", "g.fh1", "g.fh2", "g.fh2ff", "g.fm2023"}) open_[g] = true;
      groups_initialised_ = true;
      break;
    default: break;
  }
}

// --shots: an install with every ported car and track in, some with a newer version, made up from the
// inventory (under mu_). 1: the player's 05A, FM3 Disc 1's first 12 cars to update, three of Fast & Furious's waiting
// for its game, the arcade set to update; 2: Tokyo Circuit to update (its row shows its size).
void SetupApp::ShotPorts(int variant) {
  ContentState& st = state_;
  st.installed_port_media.clear();
  st.installed_tracks.clear();
  st.waiting_tracks.clear();
  st.behind_ports.clear();
  st.update_ports.clear();
  st.behind_tracks.clear();
  st.update_tracks.clear();
  st.ports_installed = st.ports_waiting = st.ports_update = st.ports_update_waiting = 0;
  st.tracks_installed = st.tracks_update = st.tracks_update_waiting = 0;
  for (const InventoryPort& p : inv_.ports) {
    if (p.install_default) st.installed_port_media.insert(Lower(p.media));
  }
  for (const InventoryTrack& t : inv_.tracks) st.installed_tracks.insert(t.key);
  st.tracks_installed = int(inv_.tracks.size());
  st.scenery_installed = st.scenery_total;
  for (SourceState& ss : st.sources) {
    const InventorySource& s = *ss.src;
    ss.ports_update = ss.ports_update_waiting = ss.tracks_update = ss.tracks_update_waiting = 0;
    if (s.game == "fm4") {
      ss.light = Light::kInstalled;
      ss.found.clear();
      continue;
    }
    ss.ports_installed = ss.ports_default;
    ss.ports_waiting = 0;
    ss.tracks_installed = ss.tracks_total;
    ss.tracks_waiting = 0;
    st.ports_installed += ss.ports_installed;
    // every game's discs and packs found where the player keeps them, but Fast & Furious's (the 05A picture)
    const bool found = !s.same_as.size() && s.game != "fh2ff";
    ss.found = found ? fs::path("D:\\Forza\\" + s.file_name) : fs::path();
    ss.light = ss.ports_default + ss.tracks_total > 0 ? Light::kInstalled : found ? Light::kFound : Light::kNotProvided;
  }
  auto behind = [&](const char* source, int n, bool now) {
    SourceState* ss = nullptr;
    for (SourceState& s : st.sources) {
      if (s.src->id == source) ss = &s;
    }
    if (!ss) return;
    for (const InventoryPort& p : inv_.ports) {
      if (n == 0) break;
      if (p.source != source || !p.install_default) continue;
      st.behind_ports.insert(Lower(p.media));
      if (now) st.update_ports.insert(Lower(p.media));
      --n;
      ++(now ? ss->ports_update : ss->ports_update_waiting);
      ++(now ? st.ports_update : st.ports_update_waiting);
    }
    ss->light = ss->ports_update ? Light::kUpdate : Light::kUpdateWaiting;
  };
  if (variant == 1) {
    behind("fm3.disc1", 12, true);
    behind("fh2ff.disc", 3, false);
    arcade_behind_ = 6;
  } else if (variant == 2) {
    for (SourceState& ss : st.sources) {
      if (ss.src->id != "fm1.disc") continue;
      st.behind_tracks.insert("tokyo");
      st.update_tracks.insert("tokyo");
      ++st.tracks_update;
      ++ss.tracks_update;
      ss.light = Light::kUpdate;
    }
  } else if (variant >= 3 && variant <= 5) {
    // Forza Motorsport (2023)'s car packs not installed: 3 the game's folder found and every FM4 pack the cars read
    // installed (ready, ticked), 4 found but two of those FM4 packs not installed (all or nothing: the whole pack
    // waits), 5 the game's folder not added
    for (SourceState& ss : st.sources) {
      if (ss.src->game == "fm2023") {
        ss.found = variant == 5 ? fs::path() : fs::path("D:\\SteamLibrary\\steamapps\\common\\Forza Motorsport");
        if (ss.src->made_from.empty()) continue;
        for (const InventoryPort& p : inv_.ports) {
          if (p.source == ss.src->id) st.installed_port_media.erase(Lower(p.media));
        }
        st.ports_installed -= ss.ports_installed;
        ss.ports_installed = 0;
        ss.ports_waiting = variant == 3 ? 0 : ss.ports_default;
        st.ports_waiting += ss.ports_waiting;
        ss.light = variant == 5 ? Light::kNotProvided : Light::kFound;
      } else if (variant == 4 && (ss.src->id == "fm4.pack.34" || ss.src->id == "fm4.pack.25")) {
        ss.light = Light::kNotFound;
      }
    }
  }
}

// --shots: the update's screens (under mu_), with made-up numbers.
void SetupApp::ShotUpdate(int updating) {
  std::string next = "0.4.13";
  if (update_) {
    std::lock_guard<std::mutex> lock(update_->mu);
    if (!update_->result.latest.empty()) next = update_->result.latest;
  }
  const std::vector<std::string> notes = {"New: the four FM3 tracks and Montserrat's restored scenery.", "New: the Fast & Furious cars."};
  update_request_ = {};
  update_request_.version = next;
  update_request_.assets.version = next;
  update_request_.assets.zip.size = 215000000;
  update_confirm_built_ = -1;
  update_preview_ = {};
  queue_scrolled_ = size_t(-1);
  update_view_ = {};
  update_view_.to = next;
  update_view_.download_bytes = 215000000;
  update_code_kind_ = 0;
  update_summary_ = {};
  update_ports_ = {};
  update_details_open_ = false;
  code_error_.clear();
  code_details_.clear();
  UpdateFileCheck f;
  f.list.version = next;
  f.list.notes = notes;
  f.space_needed = 1100000000;
  const fs::path zip = fs::path("C:\\Downloads\\FM4ever-" + next + ".zip");
  switch (updating) {
    case ShotSpec::kUConfirm:
      update_preview_.have_list = true;
      update_preview_.done = true;
      update_preview_.list.version = next;
      update_preview_.list.zip_size = 215000000;
      update_preview_.download = 38000000;  // only the files that changed
      update_preview_.list.game_code = "hooks";
      update_preview_.list.notes = notes;
      modal_.kind = Modal::Kind::kUpdateConfirm;
      break;
    case ShotSpec::kUConfirmNoNotes:
      modal_.kind = Modal::Kind::kUpdateConfirm;
      break;
    case ShotSpec::kUDownloading:
      job_ = Job::kUpdate;
      update_view_.stage = UpdateStage::kDownload;
      update_view_.download_bytes = 38000000;
      update_view_.done = 24000000;
      update_view_.total = 38000000;
      break;
    case ShotSpec::kUReplacing:
      job_ = Job::kUpdate;
      update_view_.stage = UpdateStage::kReplace;
      update_view_.done = 41;
      update_view_.total = 96;
      break;
    case ShotSpec::kUGameCode:
      job_ = Job::kUpdate;
      update_view_.finishing = true;
      update_view_.building = true;
      update_view_.stage = UpdateStage::kReplace;
      install_progress_ = {};
      install_progress_.phase = "compiling \xC2\xB7 64 %";
      install_progress_.current_total = 100;
      install_progress_.current_done = 64;
      break;
    case ShotSpec::kUPortsCheck:  // the fifth row, after the game code
      job_ = Job::kUpdate;
      update_view_.finishing = true;
      update_view_.ports = true;
      update_view_.stage = UpdateStage::kReplace;
      break;
    case ShotSpec::kUDone:
    case ShotSpec::kUDoneNoGameCode:
    case ShotSpec::kUDonePorts:
      update_screen_ = UpdateScreen::kDone;
      update_summary_.from = FM4EVER_VERSION_STRING;
      update_summary_.to = next;
      update_summary_.replaced = 93;
      update_summary_.total = 96;
      update_summary_.notes = notes;
      update_code_kind_ = updating == ShotSpec::kUDoneNoGameCode ? 3 : 1;
      update_code_time_ = "1 minute 12 seconds";
      // 12 of the ported cars with a newer version, the tracks up to date
      if (updating == ShotSpec::kUDonePorts) update_ports_ = {172, 12, 6, 0, 0, 1, 1};  // and The Photo Studio
      break;
    case ShotSpec::kUFailed:
      update_screen_ = UpdateScreen::kFailed;
      update_failed_ = UpdateProblem::kNotARelease;
      update_failed_error_ = "the zip isn't the one the release's list names";
      break;
    case ShotSpec::kUPartWay:
      update_screen_ = UpdateScreen::kPartWay;
      update_blocked_ = {"rexruntime.dll"};
      update_failed_error_ = "rexruntime.dll wouldn't move aside: the process cannot access the file because it is being used by another process.";
      break;
    case ShotSpec::kUFileChecking:
      update_request_.zip = zip;
      job_ = Job::kUpdateCheck;
      update_view_.stage = UpdateStage::kCheck;
      update_view_.done = 120;
      update_view_.total = 412;
      modal_.kind = Modal::Kind::kUpdateChecking;
      modal_.title = "Checking the file";
      modal_.text = "Setup is checking that this is a real FM4ever release. Nothing is changed.";
      modal_.details = {{"File", PathToUtf8(update_request_.zip.filename())}};
      break;
    case ShotSpec::kUFileAccepted:
      update_request_.zip = zip;
      ModalUpdateFile(f);
      break;
    case ShotSpec::kUFileRefused:
      update_request_.zip = zip;
      ModalUpdateProblem(UpdateProblem::kNotARelease, "the zip has no signed list: it isn't an FM4ever release");
      break;
    case ShotSpec::kUOtherSetup: ModalUpdateProblem(UpdateProblem::kOtherSetup, ""); break;
    case ShotSpec::kUGameRunning:
      shot_running_ = true;
      ModalUpdateProblem(UpdateProblem::kGameRunning, "");
      break;
    case ShotSpec::kUNotNewer:
      update_request_.zip = fs::path("C:\\Downloads\\FM4ever-0.4.1.zip");
      f.list.version = "0.4.1";
      ModalUpdateNotNewer(f);
      break;
    case ShotSpec::kUSameVersion:
      update_request_.zip = fs::path(std::string("C:\\Downloads\\FM4ever-") + FM4EVER_VERSION_STRING + ".zip");
      f.list.version = FM4EVER_VERSION_STRING;
      ModalUpdateNotNewer(f);
      break;
    case ShotSpec::kUTooOld: ModalUpdateProblem(UpdateProblem::kSetupTooOld, ""); break;
    case ShotSpec::kUDamaged:
      update_screen_ = UpdateScreen::kDamaged;
      update_failed_error_ = "the update's journal is damaged: unexpected end of the text";
      break;
    case ShotSpec::kUAnother: update_screen_ = UpdateScreen::kAnother; break;
    case ShotSpec::kUBuildFailed:
      update_screen_ = UpdateScreen::kBuildFailed;
      code_error_ = "A part of the game code did not compile.";
      code_details_ = "fm4_recomp.12.cpp: error: out of memory\n(16 at a time)";
      break;
    case ShotSpec::kUNoSpace: {
      SpaceCheck sp;
      sp.probe = layout_.exe_dir;
      sp.needed = 1300000000ull;
      sp.free = 1700000000ull;
      sp.ok = false;
      ModalUpdateSpace(sp, sp.needed);
      break;
    }
    case ShotSpec::kURolledBackOnStart:
      modal_.kind = Modal::Kind::kUpdateRefused;
      modal_.title = "The last update didn't finish";
      modal_.text = std::string("FM4ever is back to ") + FM4EVER_VERSION_STRING + ", exactly as it was. Nothing of yours was changed.";
      break;
    default: break;
  }
}

}  // namespace fm4setup
