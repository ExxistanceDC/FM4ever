// FM4ever Setup: the game's language in fm4.user.toml; see game_language.h.
#include "fm4setup/game_language.h"

#include <charconv>
#include <fstream>

#include "fm4setup/save360.h"

namespace fm4setup {

namespace fs = std::filesystem;

static_assert(kGameLanguages[kDefaultGameLanguage].language == kDefaultUserLanguage &&
                  kGameLanguages[kDefaultGameLanguage].country == kDefaultUserCountry,
              "the default entry is the SDK's defaults");

namespace {

// A top-level `key = <number>` in a TOML file (a comment after it allowed); false when the file has no such line.
// The last line with the key wins, as a TOML reader would refuse a repeat but the game's config files never hold one.
bool ReadNumber(const fs::path& toml, const char* key, uint32_t* out) {
  std::ifstream f(toml, std::ios::binary);
  bool found = false;
  for (std::string line; std::getline(f, line);) {
    size_t at = line.find_first_not_of(" \t");
    if (at == std::string::npos || line[at] == '#' || line[at] == '[') continue;
    const size_t eq = line.find('=', at);
    if (eq == std::string::npos) continue;
    std::string name = line.substr(at, eq - at);
    name.erase(name.find_last_not_of(" \t") + 1);
    if (name != key) continue;
    at = line.find_first_not_of(" \t", eq + 1);
    if (at == std::string::npos) continue;
    uint32_t v = 0;
    const char* first = line.data() + at;
    const auto [end, ec] = std::from_chars(first, line.data() + line.size(), v);
    if (ec != std::errc() || end == first) continue;
    *out = v;
    found = true;
  }
  return found;
}

}  // namespace

int ReadGameLanguage(const fs::path& base_toml, const fs::path& user_toml, uint32_t* language, uint32_t* country) {
  uint32_t lang = kDefaultUserLanguage, ctry = kDefaultUserCountry;
  for (const fs::path& file : {base_toml, user_toml}) {
    if (file.empty()) continue;
    ReadNumber(file, "user_language", &lang);
    ReadNumber(file, "user_country", &ctry);
  }
  if (language) *language = lang;
  if (country) *country = ctry;
  for (size_t i = 0; i < kGameLanguageCount; ++i) {
    if (kGameLanguages[i].language == lang && kGameLanguages[i].country == ctry) return int(i);
  }
  return -1;
}

bool SetGameLanguage(const fs::path& user_toml, size_t index, std::string* error) {
  if (index >= kGameLanguageCount) {
    if (error) *error = "no such language";
    return false;
  }
  const GameLanguage& g = kGameLanguages[index];
  return SetUserSetting(user_toml, "user_language", std::to_string(g.language), error) &&
         SetUserSetting(user_toml, "user_country", std::to_string(g.country), error);
}

}  // namespace fm4setup
