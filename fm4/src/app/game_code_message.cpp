#include "app/game_code_message.h"

#include "fm4ever_version.h"  // FM4EVER_VERSION and its parts: what setup is started for

#if !defined(_WIN32)
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include <SDL3/SDL.h>  // the message box
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winver.h>
#if FM4_GAME_DLL
#include <delayimp.h>
#endif
#endif

namespace fm4::game_code_message {

// The gamecode.stamp form this game reads (fm4setup/game_code_stamp.h, kGameCodeStampForm): a setup that writes no
// such stamp would answer "nothing to do" to this message, so it isn't offered.
constexpr unsigned kStampForm = 2;

#if defined(_WIN32)

namespace {


constexpr wchar_t kTitle[] = L"FM4ever";
constexpr wchar_t kNeedsMaking[] =
    L"FM4ever's game code needs to be recompiled for this version.\n\n"
    L"Setup can do that now; it can take a few minutes. The game closes first.";
constexpr wchar_t kNoSetup[] =
    L"FM4ever's game code needs to be recompiled for this version, and FM4ever-Setup.exe isn't next to the game to do it.\n\n"
    L"Unzip the FM4ever download into this folder again, then open FM4ever-Setup.exe.";
constexpr wchar_t kSetupOlder[] =
    L"FM4ever's game code needs to be recompiled for this version, and the FM4ever-Setup.exe next to the game is from an "
    L"older version.\n\n"
    L"Unzip the FM4ever download into this folder again, then open FM4ever-Setup.exe.";
constexpr wchar_t kSetupWontStart[] =
    L"FM4ever-Setup.exe didn't start.\n\n"
    L"Open it yourself from the game's folder. It recompiles the game code for this version; then start the game again.";
constexpr wchar_t kOpenSetup[] = L"Open setup";
constexpr wchar_t kClose[] = L"Close";
// Setup's arguments: the version this game checks for, and why it refused (setup\app\main.cpp).
constexpr wchar_t kForVersion[] = L" --game-code-for=" FM4EVER_VERSION;
constexpr wchar_t kLoadFailed[] = L" --game-code-load";

// The hook below sees the box before it shows. Thread-only, and gone as soon as the box has its names.
HHOOK g_box_hook = nullptr;

// MB_OKCANCEL gives Esc and the window's X to the Cancel button, so that one has to be Close, and Windows puts it on
// the right; the two swap places to read Close, Open setup.
void SwapPlaces(HWND box, HWND a, HWND b) {
  RECT ra{}, rb{};
  GetWindowRect(a, &ra);
  GetWindowRect(b, &rb);
  MapWindowPoints(nullptr, box, reinterpret_cast<POINT*>(&ra), 2);
  MapWindowPoints(nullptr, box, reinterpret_cast<POINT*>(&rb), 2);
  SetWindowPos(a, nullptr, rb.left, rb.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
  SetWindowPos(b, nullptr, ra.left, ra.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

LRESULT CALLBACK NameTheButtons(int code, WPARAM wparam, LPARAM lparam) {
  const LRESULT next = CallNextHookEx(g_box_hook, code, wparam, lparam);
  if (code == HCBT_ACTIVATE) {
    const HWND box = reinterpret_cast<HWND>(wparam);
    const HWND ok = GetDlgItem(box, IDOK);
    const HWND cancel = GetDlgItem(box, IDCANCEL);
    if (ok && cancel) {
      SetWindowTextW(ok, kOpenSetup);
      SetWindowTextW(cancel, kClose);
      SwapPlaces(box, ok, cancel);
    } else if (ok) {
      SetWindowTextW(ok, kClose);
    }
    UnhookWindowsHookEx(g_box_hook);
    g_box_hook = nullptr;
  }
  return next;
}

int Box(const wchar_t* text, UINT flags) {
  g_box_hook = SetWindowsHookExW(WH_CBT, NameTheButtons, nullptr, GetCurrentThreadId());
  const int answer = MessageBoxW(nullptr, text, kTitle, flags | MB_TOPMOST | MB_SETFOREGROUND);
  if (g_box_hook) {
    UnhookWindowsHookEx(g_box_hook);
    g_box_hook = nullptr;
  }
  return answer;
}

// Whether the setup at this path writes the stamp this game reads: its version resource's FM4everGameStamp
// (setup\CMakeLists.txt). 1 yes, 0 a setup without it (older than), -1 not known (no resource read): offered.
// version.dll is loaded here, not linked: only this message needs it.
int SetupKnowsStamp(const wchar_t* path) {
  static unsigned char data[1 << 16];
  const HMODULE dll = LoadLibraryW(L"version.dll");
  if (!dll) return -1;
  using SizeFn = DWORD(WINAPI*)(LPCWSTR, LPDWORD);
  using InfoFn = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD, LPVOID);
  using QueryFn = BOOL(WINAPI*)(LPCVOID, LPCWSTR, LPVOID*, PUINT);
  const auto size_of = reinterpret_cast<SizeFn>(GetProcAddress(dll, "GetFileVersionInfoSizeW"));
  const auto info_of = reinterpret_cast<InfoFn>(GetProcAddress(dll, "GetFileVersionInfoW"));
  const auto query = reinterpret_cast<QueryFn>(GetProcAddress(dll, "VerQueryValueW"));
  if (!size_of || !info_of || !query) return -1;
  DWORD handle = 0;
  const DWORD size = size_of(path, &handle);
  if (!size || size > sizeof(data) || !info_of(path, 0, size, data)) return -1;
  wchar_t* value = nullptr;
  UINT chars = 0;
  if (!query(data, L"\\StringFileInfo\\040904b0\\FM4everGameStamp", reinterpret_cast<LPVOID*>(&value), &chars) ||
      !value || !chars) {
    return 0;
  }
  unsigned form = 0;
  for (const wchar_t* c = value; *c >= L'0' && *c <= L'9'; ++c) form = form * 10 + unsigned(*c - L'0');
  return form >= kStampForm ? 1 : 0;
}

}  // namespace

void ShowAndExit(Reason reason) {
  // The longest path Windows has, with room for the file name and quotes around it. Plain Win32 calls on zeroed
  // storage: this can run before the C++ runtime has finished starting.
  static wchar_t folder[32768];
  static wchar_t setup[32768 + 32];
  static wchar_t command[32768 + 32 + 2 + 64];
  const DWORD length = GetModuleFileNameW(nullptr, folder, DWORD(sizeof(folder) / sizeof(folder[0])));
  bool have_setup = length > 0 && length < sizeof(folder) / sizeof(folder[0]);
  if (have_setup) {
    DWORD slash = length;
    while (slash > 0 && folder[slash - 1] != L'\\') --slash;
    folder[slash] = L'\0';
    lstrcpyW(setup, folder);
    lstrcatW(setup, L"FM4ever-Setup.exe");
    const DWORD attributes = GetFileAttributesW(setup);
    have_setup = attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
  }
  if (!have_setup) {
    Box(kNoSetup, MB_OK | MB_ICONWARNING);
    ExitProcess(1);
  }
  // A setup from earlier writes its own version in the stamp: it would make nothing and say all is well.
  if (SetupKnowsStamp(setup) == 0) {
    Box(kSetupOlder, MB_OK | MB_ICONWARNING);
    ExitProcess(1);
  }
  if (Box(kNeedsMaking, MB_OKCANCEL | MB_ICONINFORMATION | MB_DEFBUTTON2) == IDOK) {
    // Any start of setup settles an unfinished update first; then it acts on these.
    lstrcpyW(command, L"\"");
    lstrcatW(command, setup);
    lstrcatW(command, L"\"");
    lstrcatW(command, kForVersion);
    if (reason == Reason::kLoad) lstrcatW(command, kLoadFailed);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (CreateProcessW(setup, command, nullptr, nullptr, FALSE, 0, nullptr, folder, &startup, &process)) {
      CloseHandle(process.hThread);
      CloseHandle(process.hProcess);
    } else {
      Box(kSetupWontStart, MB_OK | MB_ICONWARNING);
    }
  }
  ExitProcess(1);
}

#else  // !_WIN32

namespace {

// Whether FM4ever-Setup writes the stamp this game reads: "FM4EVER-SETUP-INFO:stamp=<n>;" in its file (setup\app\
// main.cpp). 1 yes, 0 a setup without it (older than), -1 not known (unreadable): offered.
int SetupKnowsStamp(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return -1;
  constexpr std::string_view kInfo = "FM4EVER-SETUP-INFO:stamp=";
  std::vector<char> buf((4u << 20) + 64);
  size_t carried = 0;
  for (;;) {
    f.read(buf.data() + carried, std::streamsize(buf.size() - carried));
    const size_t have = carried + size_t(f.gcount());
    if (have == carried) return 0;
    const std::string_view s(buf.data(), have);
    for (size_t at = s.find(kInfo); at != std::string_view::npos; at = s.find(kInfo, at + 1)) {
      unsigned form = 0;
      size_t d = at + kInfo.size();
      while (d < s.size() && s[d] >= '0' && s[d] <= '9') form = form * 10 + unsigned(s[d++] - '0');
      if (d < s.size() && s[d] == ';' && d > at + kInfo.size()) return form >= kStampForm ? 1 : 0;
    }
    if (!f) return 0;
    carried = std::min<size_t>(64, have);
    std::copy(buf.begin() + std::ptrdiff_t(have - carried), buf.begin() + std::ptrdiff_t(have), buf.begin());
  }
}

}  // namespace

// The Linux build: the same message and choice in an SDL message box (SDL may show one before it is initialised;
// Game Mode on the Steam Deck has no terminal), also on stderr. The wording follows the Windows texts above.
void ShowAndExit(Reason reason) {
  constexpr const char* kNeedsMaking =
      "FM4ever's game code needs to be recompiled for this version.\n\n"
      "Setup can do that now; it can take a few minutes. The game closes first.";
  constexpr const char* kNoSetup =
      "FM4ever's game code needs to be recompiled for this version, and FM4ever-Setup isn't next to the game to do it.\n\n"
      "Unpack the FM4ever download into this folder again, then open FM4ever-Setup.";
  constexpr const char* kSetupOlder =
      "FM4ever's game code needs to be recompiled for this version, and the FM4ever-Setup next to the game is from an older "
      "version.\n\n"
      "Unpack the FM4ever download into this folder again, then open FM4ever-Setup.";
  constexpr const char* kSetupWontStart =
      "FM4ever-Setup didn't start.\n\n"
      "Open it yourself from the game's folder. It recompiles the game code for this version; then start the game again.";
  std::fputs("FM4ever's game code needs to be recompiled for this version: run FM4ever-Setup next to the game.\n", stderr);
  char exe[4096] = {};
  const ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
  std::string folder = n > 0 ? std::string(exe, size_t(n)) : std::string();
  folder = folder.substr(0, folder.find_last_of('/') + 1);
  const std::string setup = folder + "FM4ever-Setup";
  if (folder.empty() || access(setup.c_str(), X_OK) != 0) {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "FM4ever", kNoSetup, nullptr);
    std::_Exit(1);
  }
  if (SetupKnowsStamp(setup) == 0) {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "FM4ever", kSetupOlder, nullptr);
    std::_Exit(1);
  }
  // Close on the left and as Escape's, Open setup on the right and as Enter's, as on Windows.
  const SDL_MessageBoxButtonData buttons[] = {
      {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Close"},
      {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Open setup"},
  };
  SDL_MessageBoxData box{};
  box.flags = SDL_MESSAGEBOX_INFORMATION | SDL_MESSAGEBOX_BUTTONS_LEFT_TO_RIGHT;
  box.title = "FM4ever";
  box.message = kNeedsMaking;
  box.numbuttons = int(std::size(buttons));
  box.buttons = buttons;
  int answer = 0;
  if (!SDL_ShowMessageBox(&box, &answer)) answer = 0;
  if (answer == 1) {
    // Any start of setup settles an unfinished update first; then it acts on these. Its own session, so it
    // outlives this process.
    const std::string version_arg = "--game-code-for=" FM4EVER_VERSION;
    const pid_t child = fork();
    if (child == 0) {
      setsid();
      if (chdir(folder.c_str()) == 0) {
        if (reason == Reason::kLoad) {
          execl(setup.c_str(), setup.c_str(), version_arg.c_str(), "--game-code-load", static_cast<char*>(nullptr));
        } else {
          execl(setup.c_str(), setup.c_str(), version_arg.c_str(), static_cast<char*>(nullptr));
        }
      }
      _exit(127);
    }
    if (child < 0) SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "FM4ever", kSetupWontStart, nullptr);
  }
  std::_Exit(1);
}

#endif

void ShowAndExit() { ShowAndExit(Reason::kLoad); }

}  // namespace fm4::game_code_message

#if defined(_WIN32) && FM4_GAME_DLL

namespace {

// fm4_game.dll or a name in it couldn't be had. Runs before main() (the generated Connect(), a static initialiser,
// resolves every import), so it must not rely on anything being initialised.
// Another delay-loaded DLL is not the game's end: app\update_notice.cpp does without winhttp.dll.
FARPROC WINAPI OnDelayLoadFailure(unsigned notification, PDelayLoadInfo info) {
  if (info && info->szDll && lstrcmpiA(info->szDll, "fm4_game.dll") != 0) return nullptr;
  if (notification == dliFailLoadLib || notification == dliFailGetProc) {
    fm4::game_code_message::ShowAndExit(fm4::game_code_message::Reason::kLoad);
  }
  return nullptr;
}

}  // namespace

// Constant-initialised, as the first delay-load happens during static initialisation and this must be set by then.
extern "C" constinit const PfnDliHook __pfnDliFailureHook2 = OnDelayLoadFailure;

#endif
