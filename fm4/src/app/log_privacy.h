// The log's text without the signed-in profile (on top of fm4setup::PrivateText, which takes out the
// user's folders and account name): players post their logs, and the profile's XUID (also the name
// of its save folder) and gamertag identify them. The XUID keeps its last four hex digits, enough to
// tell two profiles apart in one log; the gamertag goes. Only the text written changes.
// MakeProfile and MaskProfile are header-only for their unit test (log_privacy_test.cpp).
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace fm4::log_privacy {

struct Profile {
  std::string xuid;      // 16 hex digits, upper case; empty = none
  std::string gamertag;  // empty = none
};

namespace detail {
inline char Upper(char c) { return c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c; }
inline bool Hex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
// A character of a word (UTF-8 bytes of other alphabets count).
inline bool WordChar(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
         static_cast<unsigned char>(c) >= 0x80;
}
}  // namespace detail

// The profile from the settings' text (user_xuid, user_gamertag): a XUID that is not 1-16 hex digits
// (an optional 0x first) or is zero, and the default gamertag "User" or one under 3 characters (it
// would take common words with it), are left out.
inline Profile MakeProfile(std::string_view xuid_setting, std::string_view gamertag) {
  Profile p;
  std::string_view x = xuid_setting;
  if (x.size() > 2 && x[0] == '0' && (x[1] == 'x' || x[1] == 'X')) x.remove_prefix(2);
  bool hex = !x.empty() && x.size() <= 16;
  bool zero = true;
  for (char c : x) {
    hex = hex && detail::Hex(c);
    zero = zero && c == '0';
  }
  if (hex && !zero) {
    p.xuid.assign(16 - x.size(), '0');
    for (char c : x) p.xuid += detail::Upper(c);
  }
  if (gamertag.size() >= 3 && gamertag != "User") p.gamertag = std::string(gamertag);
  return p;
}

// `text` with the profile's XUID (any case, a run of exactly those 16 hex digits) as <xuid ..ABCD>
// and its gamertag (a whole word, as written) as <gamertag>: true with the new text in `out`, false
// when there was nothing to take out (`out` untouched).
inline bool MaskProfile(std::string_view text, const Profile& profile, std::string& out) {
  using namespace detail;
  if (profile.xuid.empty() && profile.gamertag.empty()) return false;
  const std::string xuid_mask = profile.xuid.empty() ? std::string() : "<xuid .." + profile.xuid.substr(12) + ">";
  std::string result;
  bool changed = false;
  size_t copied = 0;
  for (size_t at = 0; at < text.size();) {
    size_t length = 0;
    const std::string* to = nullptr;
    static const std::string kGamertag = "<gamertag>";
    if (!profile.xuid.empty() && text.size() - at >= 16 && (at == 0 || !Hex(text[at - 1])) &&
        (at + 16 == text.size() || !Hex(text[at + 16]))) {
      bool same = true;
      for (size_t i = 0; same && i < 16; ++i) same = Upper(text[at + i]) == profile.xuid[i];
      if (same) length = 16, to = &xuid_mask;
    }
    if (!to && !profile.gamertag.empty() && text.size() - at >= profile.gamertag.size() &&
        text.compare(at, profile.gamertag.size(), profile.gamertag) == 0 && (at == 0 || !WordChar(text[at - 1])) &&
        (at + profile.gamertag.size() == text.size() || !WordChar(text[at + profile.gamertag.size()]))) {
      length = profile.gamertag.size(), to = &kGamertag;
    }
    if (!to) {
      ++at;
      continue;
    }
    result.append(text.substr(copied, at - copied));
    result += *to;
    at += length;
    copied = at;
    changed = true;
  }
  if (!changed) return false;
  result.append(text.substr(copied));
  out = std::move(result);
  return true;
}

// The profile the log filter takes out, from the settings as they are now (any thread).
void SetProfileFromSettings();

// The SDK's log filter (rex::SetLogTextFilter): fm4setup::PrivateText, then MaskProfile.
bool Filter(std::string_view text, std::string& out);

}  // namespace fm4::log_privacy
