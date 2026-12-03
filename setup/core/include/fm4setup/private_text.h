// FM4ever and FM4ever Setup: log text without the user's name. Testers post their logs
// publicly, and a path under the user's folder carries the account name. Header-only, so the game
// (its log file, through the SDK's log filter) and setup (its logs beside the saves) shorten the same
// way:
//  - Windows: the folders %LOCALAPPDATA%, %APPDATA% and %USERPROFILE% by those names (either slash, any
//    case), so a path still opens when pasted into Explorer; under Wine / Proton also the Linux home
//    (/home/<name>, and Z:\home\<name> as Windows programs see it) as ~.
//  - Linux: $HOME as ~.
//  - The account name before 's (a device named after its owner, "<name>'s AirPods") as <user>.
// Only the text written changes, never a path the programs use.
#pragma once

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ostream>
#include <streambuf>
#include <string>
#include <string_view>
#include <vector>

namespace fm4setup {

namespace private_text_detail {

struct Rule {
  std::string from;
  std::string to;
  bool name = false;  // the account name (before 's), not a folder
};

inline char Lower(char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }

// A letter, digit or other character of a name (UTF-8 bytes of other alphabets count).
inline bool NameChar(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
         static_cast<unsigned char>(c) >= 0x80;
}

inline bool MatchAt(std::string_view text, size_t at, std::string_view what) {
  if (text.size() - at < what.size()) return false;
  for (size_t i = 0; i < what.size(); ++i) {
    if (Lower(text[at + i]) != Lower(what[i])) return false;
  }
  return true;
}

inline void AddFolder(std::vector<Rule>& rules, std::string folder, const std::string& to) {
  while (folder.size() > 1 && (folder.back() == '\\' || folder.back() == '/')) folder.pop_back();
  // A drive or the file system's root alone would take every path with it.
  if (folder.size() < 4) return;
  rules.push_back({folder, to});
  std::string other = folder;
  std::replace(other.begin(), other.end(), '\\', '/');
  if (other != folder) rules.push_back({other, to});
}

inline void AddName(std::vector<Rule>& rules, const std::string& name) {
  if (name.size() >= 2) rules.push_back({name, "<user>", true});
}

#ifdef _WIN32
inline std::wstring Env(const wchar_t* name) {
  wchar_t* v = nullptr;
  size_t length = 0;
  if (_wdupenv_s(&v, &length, name) != 0 || !v) return {};
  std::wstring value(v);
  std::free(v);
  return value;
}

// The UTF-8 form, and the ANSI code page's when it differs (std::filesystem::path::string() gives
// that one on Windows).
inline std::vector<std::string> Forms(const std::wstring& wide) {
  std::vector<std::string> forms;
  if (wide.empty()) return forms;
  const std::filesystem::path p(wide);
  const std::u8string u8 = p.u8string();
  forms.emplace_back(u8.begin(), u8.end());
  try {
    std::string ansi = p.string();
    if (ansi != forms.front()) forms.push_back(std::move(ansi));
  } catch (...) {
  }
  return forms;
}
#endif

inline std::vector<Rule> MakeRules() {
  std::vector<Rule> rules;
#ifdef _WIN32
  for (const auto& [var, to] : {std::pair<const wchar_t*, const char*>{L"LOCALAPPDATA", "%LOCALAPPDATA%"},
                                {L"APPDATA", "%APPDATA%"},
                                {L"USERPROFILE", "%USERPROFILE%"}}) {
    for (const std::string& form : Forms(Env(var))) AddFolder(rules, form, to);
  }
  // Wine / Proton pass the Linux environment through: HOME is the Linux home.
  if (const std::wstring home = Env(L"HOME"); home.size() > 1 && home[0] == L'/') {
    for (const std::string& form : Forms(home)) {
      AddFolder(rules, form, "~");
      std::string drive = "Z:" + form;
      std::replace(drive.begin(), drive.end(), '/', '\\');
      AddFolder(rules, drive, "~");
    }
  }
  for (const std::string& form : Forms(Env(L"USERNAME"))) AddName(rules, form);
  for (const std::string& form : Forms(std::filesystem::path(Env(L"USERPROFILE")).filename().wstring())) {
    AddName(rules, form);
  }
#else
  if (const char* home = std::getenv("HOME"); home && *home) {
    AddFolder(rules, home, "~");
    AddName(rules, std::filesystem::path(home).filename().string());
  }
  if (const char* user = std::getenv("USER"); user && *user) AddName(rules, user);
#endif
  // The longest first: %LOCALAPPDATA% before the %USERPROFILE% it is in.
  std::stable_sort(rules.begin(), rules.end(),
                   [](const Rule& a, const Rule& b) { return a.from.size() > b.from.size(); });
  rules.erase(std::unique(rules.begin(), rules.end(),
                          [](const Rule& a, const Rule& b) { return a.from == b.from && a.name == b.name; }),
              rules.end());
  return rules;
}

}  // namespace private_text_detail

// The rules, read from the environment once.
inline const std::vector<private_text_detail::Rule>& PrivateTextRules() {
  static const std::vector<private_text_detail::Rule> rules = private_text_detail::MakeRules();
  return rules;
}

// `text` with the user's folders and name taken out (above): true with the new text in `out`, false
// when there was nothing to take out (`out` untouched).
inline bool PrivateText(std::string_view text, std::string& out) {
  using namespace private_text_detail;
  const std::vector<Rule>& rules = PrivateTextRules();
  if (rules.empty()) return false;
  std::string result;
  bool changed = false;
  size_t copied = 0;
  for (size_t at = 0; at < text.size();) {
    const Rule* hit = nullptr;
    size_t length = 0;
    for (const Rule& r : rules) {
      if (!MatchAt(text, at, r.from)) continue;
      const size_t end = at + r.from.size();
      if (r.name) {
        // A whole word, then 's (or the typographic ’s).
        if (at > 0 && NameChar(text[at - 1])) continue;
        size_t s = end;
        if (MatchAt(text, s, "'")) {
          s += 1;
        } else if (MatchAt(text, s, "\xE2\x80\x99")) {
          s += 3;
        } else {
          continue;
        }
        if (s >= text.size() || Lower(text[s]) != 's' || (s + 1 < text.size() && NameChar(text[s + 1]))) continue;
      } else if (end < text.size() && NameChar(text[end])) {
        continue;  // another folder whose name starts the same
      }
      hit = &r;
      length = r.from.size();
      break;
    }
    if (!hit) {
      ++at;
      continue;
    }
    result.append(text.substr(copied, at - copied));
    result += hit->to;
    at += length;
    copied = at;
    changed = true;
  }
  if (!changed) return false;
  result.append(text.substr(copied));
  out = std::move(result);
  return true;
}

inline std::string PrivateText(std::string_view text) {
  std::string out;
  return PrivateText(text, out) ? out : std::string(text);
}

// A log file whose lines go through PrivateText as they are written (a line at a time, so a folder is
// never split across two writes). Used as the std::ofstream it replaces.
class PrivateLogFile : public std::ostream {
 public:
  PrivateLogFile(const std::filesystem::path& path, std::ios::openmode mode)
      : std::ostream(&buffer_), file_(path, mode | std::ios::out) {
    if (!file_) setstate(std::ios::badbit);
  }
  ~PrivateLogFile() override { buffer_.pubsync(); }

  bool is_open() const { return file_.is_open(); }
  void close() {
    buffer_.pubsync();
    file_.close();
  }

 private:
  class Buffer : public std::streambuf {
   public:
    explicit Buffer(std::ofstream& file) : file_(file) {}

   protected:
    int_type overflow(int_type c) override {
      if (traits_type::eq_int_type(c, traits_type::eof())) return traits_type::not_eof(c);
      line_ += traits_type::to_char_type(c);
      if (line_.back() == '\n') WriteLine();
      return c;
    }
    std::streamsize xsputn(const char* s, std::streamsize n) override {
      for (std::streamsize i = 0; i < n; ++i) {
        line_ += s[i];
        if (s[i] == '\n') WriteLine();
      }
      return n;
    }
    int sync() override {
      WriteLine();
      file_.flush();
      return file_ ? 0 : -1;
    }

   private:
    void WriteLine() {
      if (line_.empty()) return;
      std::string out;
      if (PrivateText(line_, out)) {
        file_ << out;
      } else {
        file_ << line_;
      }
      line_.clear();
    }
    std::ofstream& file_;
    std::string line_;
  };

  std::ofstream file_;
  Buffer buffer_{file_};
};

}  // namespace fm4setup
