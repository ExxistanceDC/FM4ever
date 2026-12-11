// FM4ever Setup: the player's music folder in fm4.user.toml; see music_folder.h.
#include "fm4setup/music_folder.h"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>
#endif

#include "fm4setup/save360.h"

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

constexpr const char* kKey = "fm4_custom_music_folder";

void AppendUtf8(std::string* out, uint32_t c) {
  if (c < 0x80) {
    out->push_back(char(c));
  } else if (c < 0x800) {
    out->push_back(char(0xC0 | c >> 6));
    out->push_back(char(0x80 | (c & 0x3F)));
  } else if (c < 0x10000) {
    out->push_back(char(0xE0 | c >> 12));
    out->push_back(char(0x80 | (c >> 6 & 0x3F)));
    out->push_back(char(0x80 | (c & 0x3F)));
  } else {
    out->push_back(char(0xF0 | c >> 18));
    out->push_back(char(0x80 | (c >> 12 & 0x3F)));
    out->push_back(char(0x80 | (c >> 6 & 0x3F)));
    out->push_back(char(0x80 | (c & 0x3F)));
  }
}

// The value text of a top-level `key = ...` line; false when the file has none. The last such line wins.
bool ReadValue(const fs::path& toml, const char* key, std::string* value) {
  std::ifstream f(toml, std::ios::binary);
  bool found = false;
  for (std::string line; std::getline(f, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    size_t at = line.find_first_not_of(" \t");
    if (at == std::string::npos || line[at] == '#' || line[at] == '[') continue;
    const size_t eq = line.find('=', at);
    if (eq == std::string::npos) continue;
    std::string name = line.substr(at, eq - at);
    name.erase(name.find_last_not_of(" \t") + 1);
    if (name != key) continue;
    *value = line.substr(eq + 1);
    found = true;
  }
  return found;
}

#if !defined(_WIN32)
// XDG_MUSIC_DIR from user-dirs.dirs: `XDG_MUSIC_DIR="$HOME/Music"` (the shell form xdg-user-dirs writes).
fs::path XdgMusicFromFile(const fs::path& home) {
  fs::path config;
  if (const char* c = std::getenv("XDG_CONFIG_HOME"); c && *c) {
    config = c;
  } else if (!home.empty()) {
    config = home / ".config";
  }
  if (config.empty()) return {};
  std::ifstream f(config / "user-dirs.dirs", std::ios::binary);
  for (std::string line; std::getline(f, line);) {
    const size_t at = line.find("XDG_MUSIC_DIR=");
    if (at == std::string::npos || line.find_first_not_of(" \t") != at) continue;
    std::string v = line.substr(at + 14);
    if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
    if (v.rfind("$HOME", 0) == 0) {
      if (home.empty()) return {};
      v = home.string() + v.substr(5);
    }
    if (!v.empty() && v.front() == '/') return fs::path(v);
  }
  return {};
}
#endif

}  // namespace

std::string TomlString(std::string_view text) {
  std::string out = "\"";
  for (const char ch : text) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c == '\\' || c == '"') {
      out += '\\';
      out += ch;
    } else if (c < 0x20 || c == 0x7F) {
      char buf[8];
      std::snprintf(buf, sizeof(buf), "\\u%04X", c);
      out += buf;
    } else {
      out += ch;
    }
  }
  out += '"';
  return out;
}

bool ParseTomlString(std::string_view text, std::string* out) {
  size_t at = text.find_first_not_of(" \t");
  if (at == std::string_view::npos) return false;
  const char quote = text[at];
  if (quote != '"' && quote != '\'') return false;
  std::string value;
  for (size_t i = at + 1; i < text.size(); ++i) {
    const char c = text[i];
    if (c == quote) {
      *out = value;
      return true;
    }
    if (quote == '\'' || c != '\\') {
      value += c;
      continue;
    }
    if (++i >= text.size()) return false;
    switch (text[i]) {
      case '\\': value += '\\'; break;
      case '"': value += '"'; break;
      case 'n': value += '\n'; break;
      case 't': value += '\t'; break;
      case 'r': value += '\r'; break;
      case 'b': value += '\b'; break;
      case 'f': value += '\f'; break;
      case 'u':
      case 'U': {
        const size_t n = text[i] == 'u' ? 4 : 8;
        if (i + n >= text.size()) return false;
        uint32_t code = 0;
        for (size_t k = 1; k <= n; ++k) {
          const char h = text[i + k];
          code <<= 4;
          if (h >= '0' && h <= '9') code |= uint32_t(h - '0');
          else if (h >= 'a' && h <= 'f') code |= uint32_t(h - 'a' + 10);
          else if (h >= 'A' && h <= 'F') code |= uint32_t(h - 'A' + 10);
          else return false;
        }
        AppendUtf8(&value, code);
        i += n;
        break;
      }
      default:
        return false;
    }
  }
  return false;  // no closing quote
}

std::string ReadMusicFolder(const fs::path& base_toml, const fs::path& user_toml) {
  std::string folder;
  for (const fs::path& file : {base_toml, user_toml}) {
    if (file.empty()) continue;
    std::string text, value;
    if (ReadValue(file, kKey, &text) && ParseTomlString(text, &value)) folder = value;
  }
  return folder;
}

bool SetMusicFolder(const fs::path& user_toml, const std::string& folder, std::string* error) {
  return SetUserSetting(user_toml, kKey, TomlString(folder), error);
}

fs::path SystemMusicFolder() {
#if defined(_WIN32)
  PWSTR path = nullptr;
  fs::path folder;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Music, KF_FLAG_DEFAULT, nullptr, &path)) && path) folder = path;
  CoTaskMemFree(path);
  return folder;
#else
  if (const char* xdg = std::getenv("XDG_MUSIC_DIR"); xdg && *xdg) return xdg;
  fs::path home;
  if (const char* h = std::getenv("HOME"); h && *h) home = h;
  if (fs::path xdg = XdgMusicFromFile(home); !xdg.empty()) return xdg;
  return home.empty() ? fs::path() : home / "Music";
#endif
}

bool IsSongFile(const fs::path& path) {
  const std::u8string u8 = path.extension().u8string();  // never throws on names Windows can't convert
  std::string ext(u8.begin(), u8.end());
  for (char& c : ext) c = char(std::tolower(static_cast<unsigned char>(c)));
  return ext == ".mp3" || ext == ".flac" || ext == ".ogg" || ext == ".oga" || ext == ".wav";
}

SongCount CountSongs(const fs::path& folder, const std::atomic<bool>* cancel, size_t limit) {
  SongCount count;
  std::error_code ec;
  if (folder.empty() || !fs::is_directory(folder, ec)) return count;
  fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec);
  if (ec) return count;
  count.exists = true;
  for (; !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
    if (cancel && cancel->load(std::memory_order_relaxed)) break;
    std::error_code type_ec;
    if (it->is_regular_file(type_ec) && IsSongFile(it->path())) {
      if (++count.songs >= limit) {
        count.more = true;
        break;
      }
    }
  }
  return count;
}

}  // namespace fm4setup
