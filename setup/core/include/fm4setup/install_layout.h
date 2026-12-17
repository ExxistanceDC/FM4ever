// FM4ever Setup and FM4ever.exe: where an install keeps its files. Header-only, so
// the game and the setup app decide the same way.
//
//  - Portable: a portable.txt next to the exe. Everything lives in the exe's folder: game\,
//    update\, user\ (saves and the installed content store), cache\, logs\. Nothing is written
//    outside it.
//  - Normal (no marker): game\ and update\ next to the exe; user\, cache\ and logs\ in
//    %LOCALAPPDATA%\FM4ever ($XDG_DATA_HOME/FM4ever on Linux), so they survive replacing the game
//    folder.
//  - The packs (the content store every profile shares) live in the user folder unless fm4_content_root names a
//    packs folder of their own (fm4setup/packs_move.h): next to the game files, or a folder on another drive.
//  - A path setting in fm4.toml / fm4.user.toml wins over these; a relative one is resolved
//    against the exe's folder, not the working directory (the dev tree's absolute paths, written
//    by scripts\run\Write-RuntimeConfig.ps1, keep working unchanged).
#pragma once

#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace fm4setup {

inline constexpr const char* kPortableMarker = "portable.txt";
inline constexpr const char* kDataFolderName = "FM4ever";
// The packs folder's setting: fm4.user.toml's fm4_content_root, which Setup writes when the player moves
// the packs and the game reads (fm4\src\app\install_paths.h ContentRoot). Empty or missing: the user folder.
inline constexpr const char* kContentRootKey = "fm4_content_root";

// The program folder's bin\: everything of the program that needs no place beside the exes. The game code
// (fm4_game.dll, the facade DLLs, gamecode.stamp), the GPU plugin (rexgpu-xenos.dll), FSR's and Streamline's DLLs,
// inventory.json and the pipeline key list. Beside the exes stay what Windows loads with them before any of
// FM4ever's code runs (rexruntime.dll, the VC++ runtime), the settings and the notices. FM4ever.exe sets the DLL
// search to bin\ and System32 at its start (fm4\src\app\bin_folder.h), so a copy an older, flat layout left at
// the top of the folder never loads ahead of bin\'s.
inline constexpr const char* kBinFolderName = "bin";

inline std::filesystem::path BinFolder(const std::filesystem::path& exe_dir) { return exe_dir / kBinFolderName; }

// Where the game code setup builds lives (fm4_game.dll and the facades, gamecode.stamp).
// Windows: bin\. Linux: beside FM4ever, in one folder with the runtime, where FM4ever's run path
// ($ORIGIN) finds fm4_game.so and the runtime looks for a facade's <name>.so (SDK patch 107).
inline std::filesystem::path GameCodeFolder(const std::filesystem::path& exe_dir) {
#ifdef _WIN32
  return BinFolder(exe_dir);
#else
  return exe_dir;
#endif
}

// The two programs' file names in the program folder.
#ifdef _WIN32
inline constexpr const char* kGameExeName = "FM4ever.exe";
inline constexpr const char* kSetupExeName = "FM4ever-Setup.exe";
#else
inline constexpr const char* kGameExeName = "FM4ever";
inline constexpr const char* kSetupExeName = "FM4ever-Setup";
#endif

inline std::filesystem::path PathFromUtf8(std::string_view s) {
  return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

inline std::string PathToUtf8(const std::filesystem::path& p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}

// Windows: the extended-length form of a path (\\?\C:\...), so files deeper than MAX_PATH open (the
// player's FM3 Ultimate Collection disc sits at over 260 characters). Elsewhere the path itself.
inline std::filesystem::path LongPath(const std::filesystem::path& p) {
#ifdef _WIN32
  std::error_code ec;
  const std::wstring s = std::filesystem::absolute(p, ec).wstring();
  if (s.rfind(L"\\\\?\\", 0) == 0) return s;
  if (s.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + s.substr(2);
  return L"\\\\?\\" + s;
#else
  return p;
#endif
}

// The same path as people write it (no \\?\), for showing.
inline std::string DisplayPath(const std::filesystem::path& p) {
  std::string s = PathToUtf8(p);
  if (s.rfind("\\\\?\\UNC\\", 0) == 0) return "\\\\" + s.substr(8);
  if (s.rfind("\\\\?\\", 0) == 0) return s.substr(4);
  return s;
}

// %LOCALAPPDATA%\FM4ever (Windows), $XDG_DATA_HOME/FM4ever or ~/.local/share/FM4ever (Linux).
inline std::filesystem::path NormalDataRoot() {
#ifdef _WIN32
#pragma warning(suppress : 4996)
  if (const wchar_t* v = _wgetenv(L"LOCALAPPDATA"); v && *v) {
    return std::filesystem::path(v) / kDataFolderName;
  }
#pragma warning(suppress : 4996)
  if (const wchar_t* v = _wgetenv(L"USERPROFILE"); v && *v) {
    return std::filesystem::path(v) / "AppData" / "Local" / kDataFolderName;
  }
#else
  if (const char* v = std::getenv("XDG_DATA_HOME"); v && *v) {
    return std::filesystem::path(v) / kDataFolderName;
  }
  if (const char* v = std::getenv("HOME"); v && *v) {
    return std::filesystem::path(v) / ".local" / "share" / kDataFolderName;
  }
#endif
  return {};
}

struct InstallPaths {
  bool portable = false;
  std::filesystem::path data_root;  // portable: the exe's folder; normal: NormalDataRoot()
  std::filesystem::path game;       // the extracted Disc 1 (game_data_root)
  std::filesystem::path update;     // the title update's files (update_data_root)
  std::filesystem::path user;       // saves + content store (user_data_root)
  // The packs folder (fm4_content_root): the folder that holds the content store shared by every profile
  // (0000000000000000\: the installed DLC, Disc 2's packs, the ported content) and what is made beside it (the ported
  // cars' paint names, setup's staging). The user folder unless the player moved the packs elsewhere in Setup.
  std::filesystem::path content;
  std::filesystem::path cache;      // cache_root
  std::filesystem::path logs;
  // The player's own nvngx_dlss.dll (fm4setup/dlss.h): FM4ever ships none; setup's DLSS
  // line copies one here, outside what builds and updates replace.
  std::filesystem::path dlss;
};

inline bool IsPortable(const std::filesystem::path& exe_dir) {
  std::error_code ec;
  return std::filesystem::exists(exe_dir / kPortableMarker, ec);
}

inline InstallPaths DefaultInstallPaths(const std::filesystem::path& exe_dir) {
  InstallPaths p;
  p.portable = IsPortable(exe_dir);
  p.data_root = p.portable ? exe_dir : NormalDataRoot();
  if (p.data_root.empty()) p.data_root = exe_dir;  // no user folder at all: stay beside the exe
  p.game = exe_dir / "game";
  p.update = exe_dir / "update";
  p.user = p.data_root / "user";
  p.content = p.user;
  p.cache = p.data_root / "cache";
  p.logs = p.data_root / "logs";
  p.dlss = p.data_root / "dlss";
  return p;
}

// Where FM4ever-Setup writes its fm4ever-setup.log (and rotates the one before to .old): the install's logs folder. A
// --shots run (pictures of the pages; it installs nothing) keeps its log in its own output folder instead, so it never
// replaces the player's log in %LOCALAPPDATA%\FM4ever\logs.
inline std::filesystem::path SetupLogFolder(const std::filesystem::path& exe_dir,
                                            const std::filesystem::path& shots_out = {}) {
  if (!shots_out.empty()) return shots_out;
  return DefaultInstallPaths(exe_dir).logs;
}

// A path setting's value as a path: relative values against the exe's folder.
inline std::filesystem::path ResolveSetting(const std::filesystem::path& exe_dir,
                                            std::string_view value) {
  std::filesystem::path p = PathFromUtf8(value);
  if (p.empty() || p.is_absolute()) return p.lexically_normal();
  return (exe_dir / p).lexically_normal();
}

}  // namespace fm4setup
