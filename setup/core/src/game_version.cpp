// FM4ever Setup: the installed game's version and the game code's next step (fm4setup/game_version.h).
#include "fm4setup/game_version.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <functional>
#include <vector>

#include "fm4setup/game_code_stamp.h"
#include "fm4setup/gamebuild.h"
#include "fm4setup/install_layout.h"
#include "fm4setup/json.h"
#include "fm4setup/release_update.h"
#include "fm4setup/update_check.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kPrefix = FM4SETUP_GAME_INFO_PREFIX;
// The longest info text after the prefix that is read: "version=" + 32 + ";stamp=" + 3 + ";".
constexpr size_t kMaxInfo = 64;

bool VersionChar(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '-' || c == '+' ||
         c == '_';
}

// "version=<v>;stamp=<n>;" at the start of s.
bool ParseInfo(std::string_view s, InstalledGame& out) {
  constexpr std::string_view kVersion = "version=", kStamp = ";stamp=";
  if (s.substr(0, kVersion.size()) != kVersion) return false;
  s.remove_prefix(kVersion.size());
  size_t n = 0;
  while (n < s.size() && n <= 32 && VersionChar(s[n])) ++n;
  if (n == 0 || n > 32) return false;
  const std::string version(s.substr(0, n));
  s.remove_prefix(n);
  if (s.substr(0, kStamp.size()) != kStamp) return false;
  s.remove_prefix(kStamp.size());
  int form = 0;
  size_t d = 0;
  while (d < s.size() && d < 3 && s[d] >= '0' && s[d] <= '9') form = form * 10 + (s[d++] - '0');
  if (d == 0 || d >= s.size() || s[d] != ';' || form < 1) return false;
  out.version = version;
  out.stamp_form = form;
  return true;
}

#ifdef _WIN32
// The product version of a Windows file's version resource, as "a.b.c" (FM4ever's versions have three parts).
std::string VersionResource(const fs::path& file) {
  DWORD handle = 0;
  const std::wstring path = LongPath(file).wstring();
  const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
  if (!size) return {};
  std::vector<char> data(size);
  if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return {};
  VS_FIXEDFILEINFO* fixed = nullptr;
  UINT length = 0;
  if (!VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&fixed), &length) || !fixed ||
      length < sizeof(VS_FIXEDFILEINFO) || fixed->dwSignature != 0xFEEF04BD) {
    return {};
  }
  return std::to_string(HIWORD(fixed->dwProductVersionMS)) + "." + std::to_string(LOWORD(fixed->dwProductVersionMS)) + "." +
         std::to_string(HIWORD(fixed->dwProductVersionLS));
}
#endif

std::string ReadSmallText(const fs::path& file, size_t max_bytes) {
  std::ifstream f(LongPath(file), std::ios::binary);
  if (!f) return {};
  std::string s(max_bytes, '\0');
  f.read(s.data(), std::streamsize(max_bytes));
  s.resize(size_t(f.gcount()));
  return s;
}

}  // namespace

bool FindGameInfo(std::string_view bytes, InstalledGame& out) {
  const std::boyer_moore_horspool_searcher search(kPrefix.begin(), kPrefix.end());
  for (auto at = bytes.begin();;) {
    const auto hit = std::search(at, bytes.end(), search);
    if (hit == bytes.end()) return false;
    const size_t pos = size_t(hit - bytes.begin()) + kPrefix.size();
    if (ParseInfo(bytes.substr(pos, kMaxInfo), out)) return true;
    at = hit + 1;
  }
}

bool ReadGameInfo(const fs::path& file, InstalledGame& out) {
  std::ifstream f(LongPath(file), std::ios::binary);
  if (!f) return false;
  // Pieces of 4 MB; the last bytes of one come again at the start of the next, so an info across the seam is seen.
  constexpr size_t kPiece = 4u << 20, kCarry = kPrefix.size() + kMaxInfo;
  std::vector<char> buf(kPiece + kCarry);
  size_t carried = 0;
  for (;;) {
    f.read(buf.data() + carried, std::streamsize(kPiece));
    const size_t got = size_t(f.gcount());
    if (got == 0) return false;
    const size_t have = carried + got;
    if (FindGameInfo(std::string_view(buf.data(), have), out)) return true;
    if (!f) return false;  // the end of the file
    carried = std::min(kCarry, have);
    std::memmove(buf.data(), buf.data() + have - carried, carried);
  }
}

InstalledGame ReadInstalledGame(const fs::path& exe_dir) {
  InstalledGame g;
  const fs::path exe = exe_dir / kGameExeName;
  if (ReadGameInfo(exe, g)) {
    g.has_info = true;
    g.from = "the game's file";
    return g;
  }
  g = {};
#ifdef _WIN32
  g.version = VersionResource(exe);
  if (!g.version.empty()) {
    g.from = "the game's version resource (a game from earlier)";
    return g;
  }
#endif
  JsonValue list;
  std::error_code ec;
  if (fs::exists(exe, ec) && ParseJson(ReadSmallText(exe_dir / "release.json", 16u << 20), list, nullptr) && list.IsObject()) {
    if (const JsonValue* v = list.Find("version"); v && v->IsString() && ParseVersion(v->string, nullptr)) {
      g.version = v->string;
      g.from = "release.json beside the game";
      return g;
    }
  }
  g.from = "not known";
  return g;
}

std::string ReadKitVersion(const fs::path& exe_dir) {
  std::string s = ReadSmallText(exe_dir / "gamebuild" / "version.txt", 64);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
  if (s.empty() || !std::all_of(s.begin(), s.end(), VersionChar)) return {};
  return s;
}

VersionMix CompareInstall(const std::string& game, const std::string& setup, const std::string& kit) {
  if (!game.empty() && !kit.empty() && game != kit) return VersionMix::kKitOther;
  if (game.empty() || setup.empty() || game == setup) return VersionMix::kNone;
  bool ok = false;
  const int c = CompareVersions(game, setup, &ok);
  if (!ok) return VersionMix::kGameOlder;  // not comparable: offered what an older game is, the update
  return c < 0 ? VersionMix::kGameOlder : c > 0 ? VersionMix::kGameNewer : VersionMix::kNone;
}

GameCodeCheck CheckGameCode(const fs::path& exe_dir, const GameBuildKit& kit, const InstalledGame& game,
                            const std::string& setup_version, bool may_write, bool require_stamp) {
  GameCodeCheck c;
  c.kit_version = ReadKitVersion(exe_dir);
  c.mix = CompareInstall(game.version, setup_version, c.kit_version);
  c.facts.kit_ok = kit.ok();
  c.facts.kit_fits = c.kit_version.empty() || game.version.empty() || c.kit_version == game.version;
  c.facts.dlls_ok = kit.ok() && GameCodeReady(kit, exe_dir);
  std::error_code ec;
  const bool updating = fs::exists(LongPath(UpdateFolder(exe_dir) / "journal.json"), ec);
  if (may_write && kit.ok() && !updating && !game.version.empty() && c.facts.kit_fits) {
    if (c.facts.dlls_ok) {
      if (!GameCodeStampMatches(exe_dir, game.version, game.stamp_form)) {
        c.stamp_written = WriteGameCodeStamp(exe_dir, game.version, &c.stamp_error, game.stamp_form);
      }
    } else {
      const fs::path stamp = GameCodeFolder(exe_dir) / kGameCodeStampName;
      if (fs::exists(LongPath(stamp), ec)) c.stamp_removed = fs::remove(LongPath(stamp), ec);
    }
  }
  c.facts.game_accepts = !require_stamp || GameCodeStampMatches(exe_dir, game.version, game.stamp_form);
  return c;
}

GameCodeNext NextForGameCode(const GameCodeFacts& f) {
  // A game whose game code wouldn't load has nothing a stamp shows: the DLLs decide.
  const bool load_failed = f.load_failed && !f.made_since;
  if (f.game_accepts && !load_failed) return GameCodeNext::kNothing;
  if (!f.kit_ok || !f.kit_fits) return GameCodeNext::kProgramFiles;
  if (!f.dlls_ok) return f.game_files_in ? GameCodeNext::kMake : GameCodeNext::kGameFiles;
  return load_failed ? GameCodeNext::kProgramFiles : GameCodeNext::kStampFailed;
}

}  // namespace fm4setup
