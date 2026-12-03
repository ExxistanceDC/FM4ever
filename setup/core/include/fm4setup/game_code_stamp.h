// gamecode.stamp in the program folder's bin\, beside the game code:
// FM4ever's version, the kit's identity and the sizes of the three game-code DLLs, written by setup once it has checked
// them against expected.json. Comparing it takes three stat calls and one read of the kit's small expected.json where
// hashing the DLLs would take half a second, so FM4ever.exe can do it at every start. Header-only: FM4ever-Setup.exe
// writes the stamp and FM4ever.exe, which doesn't link setup's core, reads it. Both take the exe's folder; the stamp
// and the DLLs are in its bin\ (GameCodeFolder: on Linux the folder itself).
//
// The stamp's forms. 1, FM4ever 0.4.12 and older: the version line and the DLLs' sizes. 2: a kit= line after
// the version, the FNV-1a 64 of gamebuild/expected.json, so game code left from another kit (a new FM4ever copied over
// an install, bin\ kept, the DLLs by chance the same sizes) is refused before setup has even looked. A game compares
// the form it was built with, so setup writes the form the installed game reads (fm4setup/game_version.h reads it out
// of the game's file: FM4SETUP_GAME_INFO below).
#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>

#include "fm4setup/gamebuild.h"
#include "fm4setup/install_layout.h"

namespace fm4setup {

inline constexpr const char* kGameCodeStampName = "gamecode.stamp";

// The form this code writes for a game that reads it, and the one FM4ever.exe built from it compares.
inline constexpr int kGameCodeStampForm = 2;

// What FM4ever.exe carries in its file for setup to read (fm4\src\fm4_app.cpp defines it; fm4setup/game_version.h
// finds it): the version its stamp check compares and the stamp's form. The 2 is kGameCodeStampForm.
#define FM4SETUP_GAME_INFO_PREFIX "FM4EVER-GAME-INFO:"
#define FM4SETUP_GAME_INFO(version) FM4SETUP_GAME_INFO_PREFIX "version=" version ";stamp=2;"

// The kit's identity: FNV-1a 64 of gamebuild/expected.json (under 1 KB), as 16 hex digits. False when there is none.
inline bool GameKitIdentity(const std::filesystem::path& exe_dir, std::string& out) {
  std::ifstream f(LongPath(exe_dir / "gamebuild" / "expected.json"), std::ios::binary);
  if (!f) return false;
  uint64_t h = 0xcbf29ce484222325ull;
  char buf[4096];
  while (f.read(buf, sizeof(buf)) || f.gcount() > 0) {
    for (std::streamsize i = 0; i < f.gcount(); ++i) {
      h ^= static_cast<unsigned char>(buf[i]);
      h *= 0x100000001b3ull;
    }
  }
  if (f.bad()) return false;
  char hex[17];
  std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(h));
  out = hex;
  return true;
}

// The stamp this version would have in this form, from the DLLs in bin\ (and, form 2, the kit) as they are now. False
// when one of them is missing.
inline bool GameCodeStampText(const std::filesystem::path& exe_dir, const std::string& version, std::string& out,
                              int form = kGameCodeStampForm) {
  out = "fm4ever_version=" + version + "\n";
  if (form >= 2) {
    std::string kit;
    if (!GameKitIdentity(exe_dir, kit)) return false;
    out += "kit=" + kit + "\n";
  }
  for (const GameModule& m : kGameModules) {
    std::error_code ec;
    const uint64_t size = std::filesystem::file_size(LongPath(GameCodeFolder(exe_dir) / m.dll), ec);
    if (ec) return false;
    out += std::string(m.dll) + "=" + std::to_string(size) + "\n";
  }
  return true;
}

// A missing stamp, a stamp of another version, form or kit and DLLs of other sizes all answer false. A stamp an older,
// flat layout left beside the exe is never read. FM4ever.exe calls it with its own version and form.
inline bool GameCodeStampMatches(const std::filesystem::path& exe_dir, const std::string& version,
                                 int form = kGameCodeStampForm) {
  std::string want;
  if (!GameCodeStampText(exe_dir, version, want, form)) return false;
  std::ifstream f(LongPath(GameCodeFolder(exe_dir) / kGameCodeStampName), std::ios::binary);
  if (!f) return false;
  const std::string have{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
  return !f.bad() && want == have;
}

}  // namespace fm4setup
