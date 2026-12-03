// What a DLSS DLL's version resource says: its file version ("310.9.1", the one both
// the game's UPSCALING label and setup's DLSS line are named from, fm4setup/dlss.h) and the
// strings that tell NVIDIA's upscaler from its other DLLs. Header-only, Windows (version.lib).
#pragma once

#ifdef _WIN32

#include <filesystem>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace fm4setup {

struct DlssFileInfo {
  std::string version;            // "310.9.1": the fixed file version's first three parts; empty: none
  std::string product_name;       // "NVIDIA Deep Learning SuperSampling"
  std::string file_description;   // "NVIDIA DLSS - DVS PRODUCTION", "NVIDIA DLSSv3 - ..."
  std::string original_filename;  // NVIDIA's are a build number ("CL 38868064")
};

namespace dlss_file_detail {
inline std::string Utf8(const wchar_t* s) {
  if (!s || !*s) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
  if (n <= 1) return {};
  std::string out(size_t(n - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), n, nullptr, nullptr);
  return out;
}
}  // namespace dlss_file_detail

// False when the file has no version resource.
inline bool ReadDlssFileInfo(const std::filesystem::path& path, DlssFileInfo* info) {
  *info = {};
  DWORD handle = 0;
  const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
  if (!size) return false;
  std::vector<char> data(size);
  if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return false;
  VS_FIXEDFILEINFO* fixed = nullptr;
  UINT length = 0;
  if (VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&fixed), &length) && fixed &&
      fixed->dwSignature == 0xFEEF04BD) {
    info->version = std::to_string(HIWORD(fixed->dwFileVersionMS)) + "." +
                    std::to_string(LOWORD(fixed->dwFileVersionMS)) + "." +
                    std::to_string(HIWORD(fixed->dwFileVersionLS));
  }
  // The strings in the first language the resource lists (US English, Unicode, if none).
  struct Translation {
    WORD language, code_page;
  };
  Translation* translations = nullptr;
  UINT bytes = 0;
  wchar_t block[64] = L"\\StringFileInfo\\040904b0\\";
  if (VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&translations),
                     &bytes) &&
      translations && bytes >= sizeof(Translation)) {
    swprintf_s(block, L"\\StringFileInfo\\%04x%04x\\", translations[0].language, translations[0].code_page);
  }
  auto string_of = [&](const wchar_t* name) {
    const std::wstring key = std::wstring(block) + name;
    wchar_t* value = nullptr;
    UINT chars = 0;
    if (!VerQueryValueW(data.data(), key.c_str(), reinterpret_cast<void**>(&value), &chars) || !value) {
      return std::string();
    }
    return dlss_file_detail::Utf8(value);
  };
  info->product_name = string_of(L"ProductName");
  info->file_description = string_of(L"FileDescription");
  info->original_filename = string_of(L"OriginalFilename");
  return true;
}

// The file version alone ("310.9.1"); empty when unreadable.
inline std::string DlssFileVersion(const std::filesystem::path& path) {
  DlssFileInfo info;
  ReadDlssFileInfo(path, &info);
  return info.version;
}

}  // namespace fm4setup

#endif  // _WIN32
