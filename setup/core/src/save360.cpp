// FM4ever Setup: the Xbox 360 save import (a port of a development script's import).
#include "fm4setup/save360.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <random>
#include <cstring>
#include <fstream>
#include <set>

#include "fm4setup/stfs.h"

namespace fm4setup {

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kTitle = 0x4D530910;
constexpr const char* kNeeded[] = {"ForzaProfile", "PlayerDatabase"};  // a profile save can't load without

std::string Hex16(uint64_t v) {
  char buf[17];
  std::snprintf(buf, sizeof(buf), "%016llX", static_cast<unsigned long long>(v));
  return buf;
}

fs::path HeaderOf(const Layout& layout, const SaveInfo& save) {
  return layout.paths.user / Hex16(save.xuid) / "4D530910" / "Headers" / "00000001" / PathFromUtf8(save.name + ".header");
}

std::vector<std::string> ReadLines(const fs::path& path) {
  std::vector<std::string> lines;
  std::ifstream f(path, std::ios::binary);
  for (std::string line; std::getline(f, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    lines.push_back(std::move(line));
  }
  return lines;
}

std::string KeyOf(const std::string& line) {
  const size_t start = line.find_first_not_of(" \t");
  const size_t eq = line.find('=');
  if (start == std::string::npos || line[start] == '#' || eq == std::string::npos || eq < start) return {};
  std::string key = line.substr(start, eq - start);
  return key.substr(0, key.find_last_not_of(" \t") + 1);
}

std::string ValueOf(const std::string& line) {
  std::string v = line.substr(line.find('=') + 1);
  const size_t a = v.find_first_not_of(" \t\"");
  const size_t b = v.find_last_not_of(" \t\"");
  return a == std::string::npos ? std::string() : v.substr(a, b - a + 1);
}

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool AllHex(const std::string& s) {
  return std::all_of(s.begin(), s.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
}

// The game's save files are "cmss" containers.
bool IsCmss(const fs::path& file) {
  std::ifstream f(file, std::ios::binary);
  char m[4] = {};
  return f.read(m, 4) && std::memcmp(m, "cmss", 4) == 0;
}

// A Xenia save folder: ForzaProfile and PlayerDatabase in it, both cmss files.
bool IsXeniaSaveDir(const fs::path& dir) {
  std::error_code ec;
  for (const char* n : kNeeded) {
    if (!fs::is_regular_file(dir / n, ec) || !IsCmss(dir / n)) return false;
  }
  return true;
}

// Xenia's content header of a save folder (<title>\Headers\<type>\<name>.header): the runtime's
// 0x148-byte XCONTENT_AGGREGATE_DATA (display name UTF-16BE at 0x08, file name 0x108, XUID 0x138,
// title 0x140). False when there is none.
bool ReadXeniaHeader(const fs::path& dir, uint8_t (&h)[0x148]) {
  const fs::path type = dir.parent_path();
  const fs::path header = type.parent_path() / "Headers" / type.filename() / PathFromUtf8(PathToUtf8(dir.filename()) + ".header");
  std::ifstream f(header, std::ios::binary);
  return f && f.read(reinterpret_cast<char*>(h), sizeof(h));
}

uint64_t Be64(const uint8_t* p) {
  uint64_t v = 0;
  for (int i = 0; i < 8; ++i) v = v << 8 | p[i];
  return v;
}

bool InspectXeniaSave(const fs::path& dir, SaveInfo& out, std::string* error) {
  auto fail = [error](const std::string& why) {
    if (error) *error = why;
    return false;
  };
  std::error_code ec;
  for (const char* n : kNeeded) {
    if (!fs::is_regular_file(dir / n, ec)) return fail(std::string("no ") + n + " inside: not a profile save");
    if (!IsCmss(dir / n)) return fail(std::string(n) + " is not a Forza Motorsport 4 save file");
  }
  // <profile>\<title>\<type>\<save>: the folders' names, where they are Xenia's.
  const fs::path type = dir.parent_path(), title = type.parent_path(), profile = title.parent_path();
  const std::string type_name = PathToUtf8(type.filename()), title_name = PathToUtf8(title.filename());
  if (type_name.size() == 8 && AllHex(type_name) && Lower(type_name) != "00000001") {
    return fail("not a saved game (content type " + type_name + ")");
  }
  if (title_name.size() == 8 && AllHex(title_name) && Lower(title_name) != "4d530910") {
    return fail("not a Forza Motorsport 4 save (title " + title_name + ")");
  }
  uint8_t h[0x148] = {};
  const bool has_header = ReadXeniaHeader(dir, h);
  uint64_t header_xuid = 0;
  std::string shown;
  if (has_header) {
    // Older Xenia wrote the title as FFFFFFFF ("the running title"); another title's is refused.
    const uint32_t t = uint32_t(h[0x140]) << 24 | uint32_t(h[0x141]) << 16 | uint32_t(h[0x142]) << 8 | h[0x143];
    if (t != 0 && t != 0xFFFFFFFFu && t != kTitle) {
      char buf[9];
      std::snprintf(buf, sizeof(buf), "%08X", t);
      return fail(std::string("not a Forza Motorsport 4 save (its header names title ") + buf + ")");
    }
    header_xuid = Be64(h + 0x138);
    for (size_t i = 8; i + 1 < 0x108 && (h[i] || h[i + 1]); i += 2) {
      shown += h[i] == 0 && h[i + 1] < 0x80 ? char(h[i + 1]) : '?';  // a gamertag is ASCII
    }
  }
  out = SaveInfo{};
  out.package = dir;
  out.name = kNeeded[0];
  out.unpacked = true;
  const std::string profile_name = PathToUtf8(profile.filename());
  uint64_t path_xuid = 0;
  if (profile_name.size() == 16 && AllHex(profile_name)) path_xuid = std::stoull(profile_name, nullptr, 16);
  out.xuid = path_xuid ? path_xuid : (header_xuid && header_xuid != ~0ull) ? header_xuid : kDefaultXuid;
  if (ValidGamertag(shown, nullptr)) out.gamertag = shown;
  for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
       !ec && it != end; it.increment(ec)) {
    std::error_code e2;
    if (it->is_regular_file(e2)) out.bytes += it->file_size(e2);
  }
  return true;
}

// The save folder's files (no links) into dst, each size checked.
bool CopySaveFolder(const fs::path& from, const fs::path& dst, std::string* error) {
  std::error_code ec;
  fs::create_directories(dst, ec);
  for (fs::recursive_directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code e2;
    const fs::file_status st = it->symlink_status(e2);
    const fs::path to = dst / it->path().lexically_relative(from);
    if (e2) {
      if (error) *error = "cannot read " + DisplayPath(it->path());
      return false;
    }
    if (fs::is_directory(st)) {
      fs::create_directories(to, e2);
    } else if (fs::is_regular_file(st)) {
      fs::copy_file(it->path(), to, fs::copy_options::overwrite_existing, e2);
      std::error_code e3, e4;
      if (e2 || fs::file_size(to, e3) != fs::file_size(it->path(), e4) || e3 || e4) {
        if (error) *error = "cannot copy " + DisplayPath(it->path()) + (e2 ? ": " + e2.message() : std::string());
        return false;
      }
    }
  }
  if (ec) {
    if (error) *error = "cannot read " + DisplayPath(from) + ": " + ec.message();
    return false;
  }
  return true;
}

}  // namespace

fs::path XeniaSaveFolder(const fs::path& pick) {
  std::error_code ec;
  if (fs::is_directory(pick, ec)) return IsXeniaSaveDir(pick) ? pick : fs::path();
  if (!fs::is_regular_file(pick, ec)) return {};
  const std::string name = PathToUtf8(pick.filename());
  if (name.size() > 7 && Lower(name.substr(name.size() - 7)) == ".header") {
    // <title>\Headers\<type>\<name>.header -> <title>\<type>\<name>
    const fs::path type = pick.parent_path();
    if (Lower(PathToUtf8(type.parent_path().filename())) != "headers") return {};
    const fs::path dir = type.parent_path().parent_path() / type.filename() / PathFromUtf8(name.substr(0, name.size() - 7));
    return IsXeniaSaveDir(dir) ? dir : fs::path();
  }
  // A file of the folder (a 360 save package, also named ForzaProfile, is no cmss file).
  for (const char* n : kNeeded) {
    if (name == n && IsXeniaSaveDir(pick.parent_path())) return pick.parent_path();
  }
  return {};
}

bool InspectSave(const fs::path& package, SaveInfo& out, std::string* error) {
  std::error_code dec;
  if (fs::is_directory(package, dec)) return InspectXeniaSave(package, out, error);
  if (const fs::path dir = XeniaSaveFolder(package); !dir.empty()) return InspectXeniaSave(dir, out, error);
  StfsPackage p;
  std::string e;
  if (!p.Open(package, &e)) {
    if (error) *error = e;
    return false;
  }
  if (p.info().title_id != kTitle || p.info().content_type != kContentTypeSavedGame) {
    if (error) *error = "not a Forza Motorsport 4 saved game";
    return false;
  }
  std::set<std::string> names;
  for (size_t i = 0; i < p.entries().size(); ++i) {
    if (!p.entries()[i].dir) names.insert(p.PathOf(i));
  }
  for (const char* n : kNeeded) {
    if (!names.count(n)) {
      if (error) *error = std::string("no ") + n + " inside: not a profile save";
      return false;
    }
  }
  out = SaveInfo{};
  out.package = package;
  out.name = PathToUtf8(package.filename());
  out.xuid = p.info().profile_id;
  out.gamertag = p.info().display_name;
  out.bytes = p.FileBytes();
  if (out.gamertag.size() > 15) out.gamertag.resize(15);  // the gamertag limit
  return true;
}

fs::path SaveFolder(const Layout& layout, const SaveInfo& save) {
  return layout.paths.user / Hex16(save.xuid) / "4D530910" / "00000001" / PathFromUtf8(save.name);
}

bool SaveExists(const Layout& layout, const SaveInfo& save) {
  std::error_code ec;
  return fs::exists(SaveFolder(layout, save), ec) || fs::exists(HeaderOf(layout, save), ec);
}

bool ImportSave(const SaveInfo& save, const Layout& layout, std::string* error) {
  if (SaveExists(layout, save)) {
    if (error) *error = "a save of profile " + Hex16(save.xuid) + " is already there: it is kept as it is";
    return false;
  }
  StfsPackage p;
  std::string e;
  if (!save.unpacked && !p.Open(save.package, &e)) {
    if (error) *error = e;
    return false;
  }
  const fs::path dst = SaveFolder(layout, save);
  fs::path staging = dst;
  staging += ".setup-staging";
  std::error_code ec;
  fs::remove_all(staging, ec);
  if (save.unpacked ? !CopySaveFolder(save.package, staging, &e) : !p.Extract(staging, {}, &e)) {
    fs::remove_all(staging, ec);
    if (error) *error = e;
    return false;
  }
  fs::rename(staging, dst, ec);
  if (ec) {
    fs::remove_all(staging, ec);
    if (error) *error = "cannot move the save into place";
    return false;
  }
  // The runtime's XCONTENT_AGGREGATE_DATA (content_header): device 1, saved game, the
  // gamertag as display name, the file name, XUID 0 (whoever is signed in), the title.
  std::vector<uint8_t> h(0x148, 0);
  h[3] = 1;
  h[7] = 1;
  const std::string shown = save.gamertag.empty() ? "User" : save.gamertag;
  for (size_t i = 0; i < shown.size() && i < 127; ++i) h[8 + i * 2 + 1] = uint8_t(shown[i]);
  std::memcpy(h.data() + 0x108, save.name.data(), std::min<size_t>(save.name.size(), 42));
  for (int i = 0; i < 4; ++i) h[0x140 + i] = uint8_t(kTitle >> (24 - 8 * i));
  const fs::path header = HeaderOf(layout, save);
  fs::create_directories(header.parent_path(), ec);
  std::ofstream(header, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(h.data()), std::streamsize(h.size()));
  if (!fs::exists(header, ec)) {
    if (error) *error = "cannot write " + PathToUtf8(header);
    return false;
  }
  // The game awards Forza Faithful for an imported career at its next start
  // (fm4\src\game\offline_achievements.cpp). A marker that cannot be written costs only that.
  std::ofstream(layout.paths.user / Hex16(save.xuid) / "4D530910" / "FM4ever-imported.txt", std::ios::binary | std::ios::trunc)
      << (save.unpacked ? "Imported from Xenia by FM4ever Setup.\n" : "Imported from the Xbox 360 by FM4ever Setup.\n");
  return true;
}

std::vector<std::pair<uint64_t, std::string>> SavedProfiles(const Layout& layout) {
  std::vector<std::pair<uint64_t, std::string>> out;
  std::error_code ec;
  for (fs::directory_iterator it(layout.paths.user, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = PathToUtf8(it->path().filename());
    if (name.size() != 16 || name == "0000000000000000") continue;
    // The gamertag is the display name of the profile save's header (an import writes it there); the
    // game's other saved games (car setups, photos) carry their own names, not the profile's.
    const fs::path header = it->path() / "4D530910" / "Headers" / "00000001" / "ForzaProfile.header";
    std::string gamertag;
    std::error_code e2;
    {
      std::ifstream f(header, std::ios::binary);
      uint8_t d[0x108] = {};
      if (f.read(reinterpret_cast<char*>(d), sizeof(d))) {
        for (size_t i = 8; i + 1 < sizeof(d) && (d[i] || d[i + 1]); i += 2) gamertag += char(d[i + 1]);
      }
    }
    if (gamertag == "User") gamertag.clear();  // the runtime's placeholder, not a name
    if (!fs::exists(it->path() / "4D530910" / "00000001", e2)) continue;
    uint64_t xuid = 0;
    try {
      xuid = std::stoull(name, nullptr, 16);
    } catch (...) {
      continue;
    }
    out.emplace_back(xuid, gamertag);
  }
  return out;
}

uint64_t ReadPlayProfile(const fs::path& user_toml) {
  for (const std::string& line : ReadLines(user_toml)) {
    if (KeyOf(line) == "user_xuid") {
      try {
        return std::stoull(ValueOf(line), nullptr, 16);
      } catch (...) {
        return 0;
      }
    }
  }
  return 0;
}

std::string ReadPlayGamertag(const fs::path& user_toml) {
  for (const std::string& line : ReadLines(user_toml)) {
    if (KeyOf(line) == "user_gamertag") return ValueOf(line);
  }
  return {};
}

bool SetUserSetting(const fs::path& user_toml, const std::string& key, const std::string& value,
                    std::string* error) {
  std::vector<std::string> lines = ReadLines(user_toml);
  bool done = false;
  for (std::string& line : lines) {
    if (KeyOf(line) == key) {
      if (done) {
        line.clear();
        continue;
      }
      line = key + " = " + value;
      done = true;
    }
  }
  if (!done) lines.push_back(key + " = " + value);
  fs::path temp = user_toml;
  temp += ".tmp";
  {
    std::ofstream f(temp, std::ios::binary | std::ios::trunc);
    for (const std::string& line : lines) f << line << "\n";
    if (!f) {
      if (error) *error = "cannot write " + PathToUtf8(temp);
      return false;
    }
  }
  std::error_code ec;
  fs::rename(temp, user_toml, ec);
  if (ec) {
    if (error) *error = "cannot replace " + PathToUtf8(user_toml) + ": " + ec.message();
    return false;
  }
  return true;
}

bool ValidGamertag(const std::string& name, std::string* why) {
  auto fail = [why](const char* text) {
    if (why) *why = text;
    return false;
  };
  if (name.empty()) return fail("Enter a profile name.");
  if (name.size() > 15) return fail("At most 15 characters.");
  if (!std::isalpha(static_cast<unsigned char>(name[0]))) return fail("It must start with a letter.");
  for (size_t i = 0; i < name.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(name[i]);
    if (c == ' ') {
      if (i + 1 == name.size()) return fail("No space at the end.");
      if (name[i + 1] == ' ') return fail("No two spaces together.");
      continue;
    }
    if (c >= 0x80 || !std::isalnum(c)) return fail("Letters, numbers and spaces only.");
  }
  if (name == "User") return fail("Pick your own name, not \"User\".");
  return true;
}

uint64_t NewXuid() {
  std::random_device rd;
  uint64_t r = (uint64_t(rd()) << 32) ^ uint64_t(rd());
  r &= 0x0000FFFFFFFFFFFFull;
  if (!r) r = 1;
  return 0xE000000000000000ull | r;
}

bool SetPlayProfile(const fs::path& user_toml, uint64_t xuid, const std::string& gamertag, std::string* error) {
  std::error_code ec;
  std::vector<std::string> lines = ReadLines(user_toml);
  if (fs::exists(user_toml, ec)) {
    fs::path bak = user_toml;
    bak += ".bak";
    fs::copy_file(user_toml, bak, fs::copy_options::overwrite_existing, ec);
  }
  std::vector<std::string> out;
  for (const std::string& line : lines) {
    const std::string key = KeyOf(line);
    if (key == "user_xuid" || key == "user_gamertag") continue;
    out.push_back(line);
  }
  if (xuid) {
    // Put into fm4.user.toml by hand, as it were: FM4ever.exe keeps lines its pages don't own
    // (app\user_settings.cpp WriteUserConfig).
    out.push_back("user_xuid = \"" + Hex16(xuid) + "\"");
    std::string tag;
    for (char c : gamertag) {
      if (c != '"' && c != '\\') tag += c;
    }
    if (!tag.empty()) out.push_back("user_gamertag = \"" + tag + "\"");
  }
  fs::path temp = user_toml;
  temp += ".tmp";
  {
    std::ofstream f(temp, std::ios::binary | std::ios::trunc);
    for (const std::string& line : out) f << line << "\n";
    if (!f) {
      if (error) *error = "cannot write " + PathToUtf8(temp);
      return false;
    }
  }
  fs::rename(temp, user_toml, ec);
  if (ec) {
    if (error) *error = "cannot replace " + PathToUtf8(user_toml) + ": " + ec.message();
    return false;
  }
  return true;
}

}  // namespace fm4setup
