#pragma once
// Paths as text and paths opened as files, for any characters a folder name may hold.
// std::filesystem::path::string() converts through the ANSI code page on Windows and throws
// std::system_error for a character outside it (a user name in another script), and std::fopen
// takes a narrow name; these use UTF-8 for text and the wide name for files instead.

#include <cstdio>
#include <filesystem>
#include <string>

namespace renderer {

// The path in UTF-8, for logs and reports.
inline std::string PathText(const std::filesystem::path& path) {
  const std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}

// std::fopen by the path's own name (wide on Windows). mode is plain ASCII ("wb", "rb", ...).
inline std::FILE* OpenPathFile(const std::filesystem::path& path, const char* mode) {
#ifdef _WIN32
  wchar_t wide[8] = {};
  for (int i = 0; i < 7 && mode[i]; ++i) wide[i] = wchar_t(mode[i]);
  return _wfopen(path.c_str(), wide);
#else
  return std::fopen(path.c_str(), mode);
#endif
}

}  // namespace renderer
