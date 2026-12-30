// Small text files of key=value lines in the user folder (inside the core only; setup_notes.cpp, update_record.cpp).
// Nothing here throws.
#pragma once

#include <exception>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>

namespace fm4setup {

// Calls line(key, value) for each "key=value" line.
template <typename F>
void EachKeyLine(std::string_view text, F&& line) {
  while (!text.empty()) {
    const size_t end = text.find('\n');
    std::string_view row = text.substr(0, end);
    text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
    if (!row.empty() && row.back() == '\r') row.remove_suffix(1);
    const size_t eq = row.find('=');
    if (eq != std::string_view::npos) line(row.substr(0, eq), row.substr(eq + 1));
  }
}

// The file's text; empty when it can't be read or is far larger than these files get.
inline std::string ReadSmallFile(const std::filesystem::path& path) {
  constexpr size_t kMostBytes = 64 * 1024;
  try {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::string text(kMostBytes + 1, '\0');
    in.read(text.data(), std::streamsize(text.size()));
    text.resize(size_t(in.gcount()));
    return text.size() > kMostBytes ? std::string() : text;
  } catch (const std::exception&) {
    return {};
  }
}

// Written whole beside its name, then renamed onto it: a stop half way leaves the old file.
inline bool WriteSmallFile(const std::filesystem::path& path, const std::string& text) {
  try {
    std::filesystem::path part = path;
    part += ".part";
    {
      std::ofstream out(part, std::ios::binary | std::ios::trunc);
      if (!out || !(out << text) || !out.flush()) return false;
    }
    std::error_code ec;
    std::filesystem::rename(part, path, ec);
    if (!ec) return true;
    std::filesystem::remove(part, ec);
    return false;
  } catch (const std::exception&) {
    return false;
  }
}

}  // namespace fm4setup
