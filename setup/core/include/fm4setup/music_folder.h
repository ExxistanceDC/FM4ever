// FM4ever Setup: the folder of the player's own music, which the game's CUSTOM MUSIC plays
// (fm4\src\app\custom_music.cpp). Setup writes it into fm4.user.toml as fm4_custom_music_folder; empty means the
// system's Music folder, which the game uses then too (SystemMusicFolder, the same rule on both sides).
#pragma once

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

namespace fm4setup {

// The folder the player chose (UTF-8): fm4.toml next to the game, then the player's fm4.user.toml (it wins), as
// FM4ever.exe loads them. Empty when neither sets one (the system's Music folder).
std::string ReadMusicFolder(const std::filesystem::path& base_toml, const std::filesystem::path& user_toml);

// Writes fm4_custom_music_folder into fm4.user.toml (other lines kept); `folder` empty = back to the system's Music
// folder.
bool SetMusicFolder(const std::filesystem::path& user_toml, const std::string& folder, std::string* error);

// The system's Music folder: Windows' known folder (FOLDERID_Music); on Linux XDG_MUSIC_DIR, from the environment or
// the user's user-dirs.dirs, else ~/Music. Empty when there is none.
std::filesystem::path SystemMusicFolder();

// The music files the game plays in `folder` and its subfolders (.mp3, .flac, .ogg, .oga, .wav, any case), counted up
// to `limit`. `exists` is false when the folder can't be opened. `cancel` (optional) stops the count early.
struct SongCount {
  bool exists = false;
  size_t songs = 0;
  bool more = false;  // the count stopped at `limit`
};
SongCount CountSongs(const std::filesystem::path& folder, const std::atomic<bool>* cancel = nullptr,
                     size_t limit = 100000);

// A file name the game plays, by its extension.
bool IsSongFile(const std::filesystem::path& path);

// TOML text for a string value (a basic string: \ " and control characters escaped), and back (a basic or literal
// string, a comment after it allowed). The parse is false when `text` holds no string.
std::string TomlString(std::string_view text);
bool ParseTomlString(std::string_view text, std::string* out);

}  // namespace fm4setup
