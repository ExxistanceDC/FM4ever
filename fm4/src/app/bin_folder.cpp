#include "app/bin_folder.h"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <string>
#include <system_error>

#include <fm4setup/install_layout.h>
#include <fmt/format.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/system.h>
#include <rex/system/gpu_plugin.h>

#include "app/gpu_check.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#if FM4_GAME_DLL
#include <delayimp.h>
#endif
#endif

namespace fm4::bin_folder {

namespace fs = std::filesystem;

#if defined(_WIN32)

namespace {

// Zeroed storage and plain Win32: Use() can run before the C++ runtime has finished starting.
bool g_used = false;
bool g_have_bin = false;  // the search is bin\ and System32
wchar_t g_bin[32768];

}  // namespace

void Use() {
  if (g_used) return;
  g_used = true;
  const DWORD length = GetModuleFileNameW(nullptr, g_bin, DWORD(std::size(g_bin)));
  if (length == 0 || length + 4 >= std::size(g_bin)) {
    g_bin[0] = L'\0';
    return;
  }
  DWORD slash = length;
  while (slash > 0 && g_bin[slash - 1] != L'\\') --slash;
  g_bin[slash] = L'\0';
  lstrcatW(g_bin, L"bin");  // fm4setup::kBinFolderName
  const DWORD attributes = GetFileAttributesW(g_bin);
  if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return;
  // The application's folder is left out on purpose (LOAD_LIBRARY_SEARCH_DEFAULT_DIRS would search it first).
  if (!AddDllDirectory(g_bin)) return;
  g_have_bin = SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_USER_DIRS) != 0;
}

void LogWhere() {
  if (!g_have_bin) {
    REXLOG_INFO("fm4: no {}\\ folder beside the exe: DLLs by Windows' own search order", fm4setup::kBinFolderName);
    return;
  }
  std::string game = "-";
  if (HMODULE module = GetModuleHandleW(L"fm4_game.dll")) {
    static wchar_t path[32768];
    const DWORD n = GetModuleFileNameW(module, path, DWORD(std::size(path)));
    if (n > 0 && n < std::size(path)) game = fm4setup::PathToUtf8(fs::path(std::wstring(path, n)));
  }
  REXLOG_INFO("fm4: DLLs by name from {} and System32 only; fm4_game.dll from {}",
              fm4setup::PathToUtf8(fs::path(g_bin)), game);
}

#else

void Use() {}
void LogWhere() {}

#endif

std::unique_ptr<rex::system::IGraphicsSystem> LoadGpuPlugin(std::string_view name) {
#if defined(_WIN32)
  // bin\'s, else the one beside the exe (the file the SDK's own loader would take): either way loaded here, so the
  // start-up graphics check runs between its load (which registers its settings) and its factory.
  const fs::path exe_dir = rex::filesystem::GetExecutableFolder();
  const std::string file = "rexgpu-" + std::string(name) + ".dll";
  fs::path path = fm4setup::BinFolder(exe_dir) / file;
  std::error_code ec;
  if (!fs::is_regular_file(path, ec)) path = exe_dir / file;
  if (!fs::is_regular_file(path, ec)) return nullptr;
  const auto fail = [&](const std::string& why) {
    REXLOG_ERROR("fm4: GPU plugin {}: {}", fm4setup::PathToUtf8(path), why);
    rex::FlushLogging();
    // The SDK's own message for a plugin that doesn't load (rex_app.cpp, SetupPresentation).
    rex::ShowSimpleMessageBox(rex::SimpleMessageBoxType::Error,
                              fmt::format("Failed to load GPU plugin '{}'. See log for details.", name));
    std::exit(1);
  };
  // Never freed: guest threads may still be in its code at shutdown (as the SDK keeps its plugins).
  HMODULE module = LoadLibraryW(path.c_str());
  if (!module) fail(fmt::format("could not be loaded (error {})", GetLastError()));
  const auto abi = reinterpret_cast<rex::system::GpuAbiVersionFn>(
      reinterpret_cast<void*>(GetProcAddress(module, rex::system::kGpuAbiVersionSymbol)));
  const auto create = reinterpret_cast<rex::system::GpuCreateFn>(
      reinterpret_cast<void*>(GetProcAddress(module, rex::system::kGpuCreateSymbol)));
  if (!abi || !create) fail("not a rexglue GPU plugin (its exports are missing)");
  const uint32_t version = abi();
  if (version != rex::system::kGpuPluginAbiVersion) {
    fail(fmt::format("ABI version {}, FM4ever.exe expects {}", version, rex::system::kGpuPluginAbiVersion));
  }
  // The graphics check (app\gpu_check.h): the API this start uses, or the player's message and the end.
  const std::string backend = fm4::gpu_check::Run();
  rex::system::GpuCreateInfo info{};
  info.struct_size = sizeof(info);
  info.backend = backend.c_str();
  rex::system::IGraphicsSystem* graphics = create(rex::system::kGpuPluginAbiVersion, &info);
  if (!graphics) fail("its factory made no graphics system");
  REXLOG_INFO("fm4: GPU plugin {} loaded", fm4setup::PathToUtf8(path));
  return std::unique_ptr<rex::system::IGraphicsSystem>(graphics);
#else
  (void)name;
  return nullptr;
#endif
}

}  // namespace fm4::bin_folder

#if defined(_WIN32) && FM4_GAME_DLL

namespace {

// The delay-load helper is about to load a DLL (fm4_game.dll, during static initialisation: hook_slots.py's
// Connect()). The search goes to bin\ first, and fm4_game.dll is loaded from there by its full path; null lets the
// helper load it by name (bin\ and System32), and the failure hook (game_code_message.cpp) has the rest.
FARPROC WINAPI OnDelayLoadNotify(unsigned notification, PDelayLoadInfo info) {
  if (notification != dliNotePreLoadLibrary || !info || !info->szDll) return nullptr;
  fm4::bin_folder::Use();
  if (!fm4::bin_folder::g_have_bin || lstrcmpiA(info->szDll, "fm4_game.dll") != 0) return nullptr;
  static wchar_t path[32768 + 16];
  lstrcpyW(path, fm4::bin_folder::g_bin);
  lstrcatW(path, L"\\fm4_game.dll");
  return reinterpret_cast<FARPROC>(LoadLibraryExW(path, nullptr, 0));
}

}  // namespace

// Constant-initialised, as the first delay-load happens during static initialisation and this must be set by then.
extern "C" constinit const PfnDliHook __pfnDliNotifyHook2 = OnDelayLoadNotify;

#endif
