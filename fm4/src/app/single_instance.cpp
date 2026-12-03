// One FM4ever per user data folder; see single_instance.h.
#include "app/single_instance.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <system_error>
#include <thread>

#include <fm4setup/install_layout.h>
#include <rex/logging.h>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#endif

namespace fm4::single_instance {

namespace fs = std::filesystem;

namespace {

constexpr char kLockFileName[] = "fm4ever.lock";
// How long a start waits for a copy that has no window (still starting, or closing).
constexpr auto kWaitForOther = std::chrono::seconds(10);
constexpr auto kPoll = std::chrono::milliseconds(100);

enum class Lock { kHeld, kBusy, kFailed };

#if defined(_WIN32)

using Handle = HANDLE;
const Handle kNoHandle = INVALID_HANDLE_VALUE;
// The locked byte, far past the process id the file holds: Windows' locks are mandatory, so a lock over the text
// would keep the second start from reading it.
constexpr DWORD kLockOffset = 0x40000000;

uint64_t ThisProcess() { return GetCurrentProcessId(); }

// Not inheritable (no security attributes), so a program the game starts never holds the lock after it. No
// FILE_SHARE_DELETE: the file can't be deleted from under a running copy.
Handle Open(const fs::path& path) {
  return CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                     OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
}

void Close(Handle h) { CloseHandle(h); }

Lock TryLock(Handle h) {
  OVERLAPPED at{};
  at.Offset = kLockOffset;
  if (LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at)) return Lock::kHeld;
  const DWORD error = GetLastError();
  return error == ERROR_LOCK_VIOLATION || error == ERROR_SHARING_VIOLATION ? Lock::kBusy : Lock::kFailed;
}

std::string LastError() { return std::to_string(GetLastError()); }

void WriteText(Handle h, const std::string& text) {
  LARGE_INTEGER zero{};
  SetFilePointerEx(h, zero, nullptr, FILE_BEGIN);
  SetEndOfFile(h);
  DWORD written = 0;
  WriteFile(h, text.data(), DWORD(text.size()), &written, nullptr);
}

size_t ReadText(Handle h, char* buffer, size_t size) {
  OVERLAPPED at{};  // from the start, whatever the handle's position
  DWORD read = 0;
  if (!ReadFile(h, buffer, DWORD(size), &read, &at)) return 0;
  return read;
}

struct WindowSearch {
  DWORD process = 0;
  HWND window = nullptr;
};

// The holder's window: visible, top-level and unowned, not a tool window. EnumWindows goes from the top of the
// z-order, so a message box the running copy shows comes before its main window.
BOOL CALLBACK FindWindowOf(HWND hwnd, LPARAM param) {
  auto* search = reinterpret_cast<WindowSearch*>(param);
  DWORD process = 0;
  GetWindowThreadProcessId(hwnd, &process);
  if (process != search->process || !IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER)) return TRUE;
  if (GetWindowLongW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
  search->window = hwnd;
  return FALSE;
}

HWND WindowOf(uint64_t process) {
  WindowSearch search;
  search.process = DWORD(process);
  EnumWindows(FindWindowOf, reinterpret_cast<LPARAM>(&search));
  return search.window;
}

// This process was started by the player (Explorer, Steam, a shortcut), so Windows lets it hand the foreground on.
bool BringForward(HWND window) {
  if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
  return SetForegroundWindow(window) != FALSE;
}

#else  // !_WIN32

using Handle = int;
const Handle kNoHandle = -1;

uint64_t ThisProcess() { return uint64_t(getpid()); }

// O_CLOEXEC: a program the game starts (setup, from the game-code message) doesn't keep the lock once it runs.
Handle Open(const fs::path& path) { return open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644); }

void Close(Handle h) { close(h); }

Lock TryLock(Handle h) {
  if (flock(h, LOCK_EX | LOCK_NB) == 0) return Lock::kHeld;
  return errno == EWOULDBLOCK || errno == EAGAIN ? Lock::kBusy : Lock::kFailed;
}

std::string LastError() { return std::strerror(errno); }

void WriteText(Handle h, const std::string& text) {
  if (ftruncate(h, 0) != 0) return;
  [[maybe_unused]] const ssize_t written = pwrite(h, text.data(), text.size(), 0);
}

size_t ReadText(Handle h, char* buffer, size_t size) {
  const ssize_t read = pread(h, buffer, size, 0);
  return read > 0 ? size_t(read) : 0;
}

#endif

// The holder's process id, the file's text; 0 while the holder hasn't written it yet.
uint64_t ReadHolder(Handle h) {
  char text[32] = {};
  const size_t n = ReadText(h, text, sizeof(text) - 1);
  uint64_t process = 0;
  for (size_t i = 0; i < n && text[i] >= '0' && text[i] <= '9'; ++i) process = process * 10 + uint64_t(text[i] - '0');
  return process;
}

// The lock lives as long as the process: the handle is never closed.
Handle g_held = kNoHandle;

[[noreturn]] void End() {
  rex::FlushLogging();
  std::_Exit(0);
}

}  // namespace

void Claim(const fs::path& user_data_root) {
  std::error_code ec;
  fs::create_directories(user_data_root, ec);
  const fs::path file = fm4setup::LongPath(user_data_root / kLockFileName);
  const std::string shown = fm4setup::DisplayPath(file);
  const Handle h = Open(file);
  if (h == kNoHandle) {
    REXLOG_WARN("fm4: can't open {} ({}): started without the one-copy check", shown, LastError());
    return;
  }
  const auto start = std::chrono::steady_clock::now();
  bool waiting = false;
  for (;;) {
    const Lock lock = TryLock(h);
    if (lock == Lock::kHeld) {
      WriteText(h, std::to_string(ThisProcess()) + "\n");
      g_held = h;
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
      if (waiting) {
        REXLOG_INFO("fm4: the other copy closed after {} ms; this one holds {}", ms.count(), shown);
      } else {
        REXLOG_INFO("fm4: this copy holds {}", shown);
      }
      return;
    }
    if (lock == Lock::kFailed) {
      REXLOG_WARN("fm4: can't lock {} ({}): started without the one-copy check", shown, LastError());
      Close(h);
      return;
    }
    const uint64_t holder = ReadHolder(h);
#if defined(_WIN32)
    if (holder != 0) {
      if (const HWND window = WindowOf(holder)) {
        const bool forward = BringForward(window);
        REXLOG_INFO("fm4: FM4ever is already running with this user data folder (pid {}); {}; this start ends here",
                    holder, forward ? "its window brought to the front" : "Windows kept its window where it was");
        End();
      }
    }
#endif
    if (std::chrono::steady_clock::now() - start >= kWaitForOther) {
#if defined(_WIN32)
      // Its window may be about to open: the foreground is the player's start, handed on.
      if (holder != 0) AllowSetForegroundWindow(DWORD(holder));
#endif
      REXLOG_INFO("fm4: FM4ever is already running with this user data folder (pid {}); this start ends here",
                  holder);
      End();
    }
    if (!waiting) {
      waiting = true;
      REXLOG_INFO("fm4: another FM4ever (pid {}) has this user data folder{}; waiting up to {} s for it to close",
                  holder,
#if defined(_WIN32)
                  " and no window yet",
#else
                  "",
#endif
                  std::chrono::duration_cast<std::chrono::seconds>(kWaitForOther).count());
    }
    std::this_thread::sleep_for(kPoll);
  }
}

}  // namespace fm4::single_instance
