// The install's folders as Fm4App::OnFinalizePaths resolved them: the path setting when
// one is set (the dev tree's fm4.toml sets them all), the install's own layout otherwise. FM4ever's code
// reads these, never the raw game_data_root / cache_root settings: those are empty in an install
// FM4Ever Setup made (the benchmark's loading screen had no logo, and
// the pipeline store was off).
#pragma once

#include <filesystem>
#include <string>
#include <system_error>

#include <fm4setup/install_layout.h>
#include <rex/filesystem.h>

namespace fm4::install_paths {

// Where FM4ever's own log-side files go (F10 dumps, crash reports, timing CSVs): the
// log file's folder when log_file is set (the dev tree), else the install's logs\
// (%LOCALAPPDATA%\FM4ever\logs, or the portable folder's). Never the working folder (-
// they had landed in the game folder and outlived an uninstall). `create` false leaves
// a missing folder missing (DIAGNOSTIC LOG OFF writes nothing, not even the folder).
inline std::filesystem::path LogsDir(const std::string& log_file, bool create = true) {
  std::filesystem::path dir = std::filesystem::path(log_file).parent_path();
  if (dir.empty()) dir = fm4setup::DefaultInstallPaths(rex::filesystem::GetExecutableFolder()).logs;
  if (create) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
  }
  return dir;
}

// A folder setting for the player's own files
// (screenshots): absolute as set; relative to the
// install's data folder - %LOCALAPPDATA%\FM4ever in
// a normal install, the exe's folder when portable.
inline std::filesystem::path PlayerFilesDir(const std::string& value) {
  if (value.empty()) return {};
  const std::filesystem::path p = fm4setup::PathFromUtf8(value);
  if (p.is_absolute()) return p.lexically_normal();
  return (fm4setup::DefaultInstallPaths(rex::filesystem::GetExecutableFolder()).data_root / p)
      .lexically_normal();
}

// The user data folder (saves, the content store) from the user_data_root setting's value: the setting when set (a
// relative one against the exe's folder), else the install's layout. Fm4App::OnFinalizePaths and the one-copy check
// (app\single_instance.h) both decide it here.
inline std::filesystem::path UserDataRoot(const std::string& setting) {
  const std::filesystem::path exe_dir = rex::filesystem::GetExecutableFolder();
  return setting.empty() ? fm4setup::DefaultInstallPaths(exe_dir).user : fm4setup::ResolveSetting(exe_dir, setting);
}

inline std::filesystem::path& GameDataRootStorage() {
  static std::filesystem::path root;
  return root;
}
inline std::filesystem::path& CacheRootStorage() {
  static std::filesystem::path root;
  return root;
}

// Set once, by Fm4App::OnFinalizePaths, before the game or the renderer start.
inline void Set(std::filesystem::path game_data_root, std::filesystem::path cache_root) {
  GameDataRootStorage() = std::move(game_data_root);
  CacheRootStorage() = std::move(cache_root);
}

inline const std::filesystem::path& GameDataRoot() { return GameDataRootStorage(); }
inline const std::filesystem::path& CacheRoot() { return CacheRootStorage(); }

}  // namespace fm4::install_paths
