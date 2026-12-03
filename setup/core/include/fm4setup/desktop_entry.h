// FM4ever Setup (Linux): the app menu's entries, FM4ever and FM4ever Setup, as freedesktop.org desktop
// entries in $XDG_DATA_HOME/applications (~/.local/share/applications), with FM4ever's icon in the hicolor theme.
// Made when setup installs and when the AppImage puts the program in place; removed by Uninstall. Only one install
// has them at a time (fixed file names): the last one set up. Their Path= is the install folder, which is how setup
// and the AppImage tell whose they are. The texts are portable (setup's core tests check them on Windows); writing
// them is for Linux.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace fm4setup {

inline constexpr const char* kGameDesktopFile = "fm4ever.desktop";
inline constexpr const char* kSetupDesktopFile = "fm4ever-setup.desktop";
inline constexpr const char* kIconName = "fm4ever";  // the hicolor theme's fm4ever.png (the game's)
inline constexpr const char* kSetupIconName = "fm4ever-setup";  // setup's, black on white as on Windows
// The icons are named by their full path in Icon=: a desktop shell started before the hicolor
// 256x256 folder existed doesn't look in it until the next log-in (the player's Deck, a blank
// box in KDE's taskbar until Game Mode and back), but loads a full path at once.

// $XDG_DATA_HOME, else ~/.local/share; empty without either.
std::filesystem::path XdgDataHome();

struct MenuEntryFiles {
  std::filesystem::path game, setup, icon, setup_icon;
};
MenuEntryFiles MenuEntryPaths(const std::filesystem::path& data_home);

// An Exec= argument: in double quotes with " ` $ \ escaped, % doubled, then the string escapes every value gets
// (\ as \\). Empty when the path can't be written there (a line break in it).
std::string DesktopExecArg(const std::string& path);
// A string value (Name=, Path=): \ as \\, line breaks refused (empty).
std::string DesktopString(const std::string& s);
// The reverse of DesktopString (\\ \s \n \t \r).
std::string DesktopUnescape(const std::string& s);

// The two entries' texts for an install folder (FM4ever and FM4ever-Setup in it). icon: the icon file's full path
// for Icon= (none: the theme name). Empty when the folder's name can't be written in a desktop entry.
std::string GameDesktopEntry(const std::filesystem::path& install_dir, const std::filesystem::path& icon = {});
std::string SetupDesktopEntry(const std::filesystem::path& install_dir, const std::filesystem::path& icon = {});

// The install folder a desktop entry file points at (its Path=), or empty.
std::filesystem::path DesktopEntryFolder(const std::filesystem::path& desktop_file);

// Writes both entries and the icons (icon_png: the game's 256x256 PNG; setup's is fm4ever-setup.png beside it, the
// game's when it isn't there; none: Icon= names the theme's). False + error.
bool WriteMenuEntries(const std::filesystem::path& install_dir, const std::filesystem::path& icon_png,
                      const std::filesystem::path& data_home, std::string* error);
// The menu files of this install (entries whose Path= is it, and the icon with them), for Uninstall.
std::vector<std::filesystem::path> MenuEntriesFor(const std::filesystem::path& install_dir,
                                                  const std::filesystem::path& data_home);

}  // namespace fm4setup
