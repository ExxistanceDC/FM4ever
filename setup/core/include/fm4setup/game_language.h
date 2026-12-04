// FM4ever Setup: the game's language, chosen in setup as it was on the Xbox 360's own settings, outside
// the game. FM4 picks its text (string tables, voice-over, fonts) once at start-up from two console settings, the
// language and the country; the SDK answers them from the cvars
// user_language and user_country, which setup writes into fm4.user.toml. A change applies from the game's next start.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

namespace fm4setup {

struct GameLanguage {
  const char* name;   // as setup lists it: Latin letters only (setup's fonts have no CJK glyphs)
  uint32_t language;  // user_language: the console language (1 English ... 12 Russian)
  uint32_t country;   // user_country: the console country
};

// The 16 text languages on FM4's disc, in setup's (alphabetical) order. Each (language, country) pair is one the
// game's resolver turns into that language's folder; Czech, Hungarian and
// Dutch have no console language and are picked by the country alone, with English as the console's language.
inline constexpr GameLanguage kGameLanguages[] = {
    {"Chinese (Traditional)", 8, 101},  // CHT: Taiwan
    {"Czech", 1, 23},                   // CZ: Czech Republic
    {"Dutch", 1, 74},                   // NL: Netherlands
    {"English (UK)", 1, 35},            // GB: Great Britain
    {"English (US)", 1, 103},           // EN: United States (the SDK's defaults: the game as before)
    {"French", 4, 34},                  // FR: France
    {"German", 3, 24},                  // DE: Germany
    {"Hungarian", 1, 42},               // HU: Hungary
    {"Italian", 6, 50},                 // IT: Italy
    {"Japanese", 2, 53},                // JP: Japan
    {"Korean", 7, 56},                  // KO: South Korea
    {"Polish", 11, 82},                 // PL: Poland
    {"Portuguese (Brazil)", 9, 13},     // BR: Brazil (the game's only Portuguese)
    {"Russian", 12, 88},                // RU: Russia
    {"Spanish (Mexico)", 5, 71},        // MX: Mexico
    {"Spanish (Spain)", 5, 31},         // ES: Spain
};
inline constexpr size_t kGameLanguageCount = sizeof(kGameLanguages) / sizeof(kGameLanguages[0]);
inline constexpr size_t kDefaultGameLanguage = 4;  // English (US)
inline constexpr uint32_t kDefaultUserLanguage = 1, kDefaultUserCountry = 103;  // the SDK's cvar defaults

// The pair the game starts with: fm4.toml next to the game, then the player's fm4.user.toml (it wins), as FM4ever.exe
// loads them; a key in neither keeps the SDK's default. Returns the entry of kGameLanguages it is, or -1 when the
// pair is none of them (set by hand).
int ReadGameLanguage(const std::filesystem::path& base_toml, const std::filesystem::path& user_toml,
                     uint32_t* language = nullptr, uint32_t* country = nullptr);

// Writes the entry's user_language and user_country into fm4.user.toml (other lines kept).
bool SetGameLanguage(const std::filesystem::path& user_toml, size_t index, std::string* error);

}  // namespace fm4setup
