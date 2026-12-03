#include "gpu/vrr_status.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

#include <rex/logging.h>

#ifdef _WIN32
// First, so no header brings in min/max macros.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>

#include <map>

#include "app/user_settings.h"
#endif

namespace fm4::gpu {

namespace {

using Clock = std::chrono::steady_clock;

std::atomic<VrrState> g_state{VrrState::kUnknown};
std::atomic<int64_t> g_asked{0};  // Clock ticks of the last CurrentVrrState call

#ifdef _WIN32

// NVAPI, from NVIDIA's MIT-licensed SDK (github.com/NVIDIA/nvapi, nvapi.h):
// nvapi64.dll exports only nvapi_QueryInterface, which returns each entry point by the ID listed in
// nvapi_interface.h. NvAPI_Disp_GetVRRInfo needs driver 525 or later.
constexpr uint32_t kNvInitialize = 0x0150e828;                  // NvAPI_Initialize()
constexpr uint32_t kNvGetDisplayIdByDisplayName = 0xae457190;  // (const char*, NvU32*)
constexpr uint32_t kNvGetVrrInfo = 0xdf8fda57;                 // NvAPI_Disp_GetVRRInfo(NvU32, *)

// NV_GET_VRR_INFO_V1 (nvapi.h). Its flags are bitfields, the first in the lowest bit.
struct NvVrrInfo {
  uint32_t version;
  uint32_t flags;
  uint32_t reserved[4];
};
constexpr uint32_t kNvVrrInfoVersion = sizeof(NvVrrInfo) | (1u << 16);  // MAKE_NVAPI_VERSION
constexpr uint32_t kVrrEnabled = 1u << 0;    // bIsVRREnabled: "currently active on given display"
constexpr uint32_t kVrrPossible = 1u << 1;   // bIsVRRPossible
constexpr uint32_t kVrrRequested = 1u << 2;  // bIsVRRRequested
constexpr uint32_t kVrrIndicator = 1u << 3;  // bIsVRRIndicatorEnabled (NVIDIA Control Panel)
constexpr uint32_t kVrrDisplayMode = 1u << 4;  // bIsDisplayInVRRMode

using NvQueryInterface = void*(__cdecl*)(uint32_t id);
using NvInitialize = int(__cdecl*)();
using NvGetDisplayIdByDisplayName = int(__cdecl*)(const char* name, uint32_t* display_id);
using NvGetVrrInfo = int(__cdecl*)(uint32_t display_id, NvVrrInfo* info);

class Poller {
 public:
  Poller() : thread_([this](std::stop_token stop) { Run(stop); }) {}

 private:
  void Run(std::stop_token stop) {
    if (!Load()) return;  // stays kUnknown
    std::mutex mutex;
    std::condition_variable_any wake;
    std::unique_lock lock(mutex);
    while (!stop.stop_requested()) {
      // Only while asked (the overlay is on): the driver isn't queried otherwise.
      const Clock::duration since = Clock::now().time_since_epoch() - Clock::duration(g_asked.load());
      if (since < std::chrono::seconds(2)) Poll();
      wake.wait_for(lock, stop, std::chrono::milliseconds(500), [] { return false; });
    }
  }

  bool Load() {
    // The driver installs nvapi64.dll in System32; never load one from elsewhere.
    HMODULE dll = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return false;
    auto query = reinterpret_cast<NvQueryInterface>(GetProcAddress(dll, "nvapi_QueryInterface"));
    if (!query) return false;
    auto initialize = reinterpret_cast<NvInitialize>(query(kNvInitialize));
    get_display_id_ = reinterpret_cast<NvGetDisplayIdByDisplayName>(query(kNvGetDisplayIdByDisplayName));
    get_vrr_info_ = reinterpret_cast<NvGetVrrInfo>(query(kNvGetVrrInfo));
    if (!initialize || !get_display_id_ || !get_vrr_info_ || initialize() != 0) {
      REXLOG_INFO("[vrr] NVAPI has no VRR query: the overlay shows no VRR state");
      return false;
    }
    return true;
  }

  void Poll() {
    const std::wstring wide = fm4::settings::GameDisplayName();
    std::string name(wide.begin(), wide.end());  // \\.\DISPLAYn: ASCII
    if (name != display_name_) {
      display_name_ = name;
      if (get_display_id_(name.c_str(), &display_id_) != 0) display_id_ = 0;
      logged_flags_ = ~0u;
    }
    NvVrrInfo info = {};
    info.version = kNvVrrInfoVersion;
    if (!display_id_ || get_vrr_info_(display_id_, &info) != 0) {
      g_state = VrrState::kUnknown;  // not an NVIDIA display output
      return;
    }
    const VrrState state = info.flags & kVrrEnabled    ? VrrState::kOn
                           : info.flags & kVrrPossible ? VrrState::kOff
                                                       : VrrState::kUnsupported;
    g_state = state;
    std::string context_key;
    const std::string context = Context(wide, &context_key);
    if (info.flags != logged_flags_) {
      logged_flags_ = info.flags;
      REXLOG_INFO("[vrr] {}: {} (NVAPI: active {}, possible {}, requested {}, display in VRR mode {}, "
                  "indicator {})",
                  name,
                  state == VrrState::kOn    ? "VRR on"
                  : state == VrrState::kOff ? "VRR off"
                                            : "no VRR",
                  int(!!(info.flags & kVrrEnabled)), int(!!(info.flags & kVrrPossible)),
                  int(!!(info.flags & kVrrRequested)), int(!!(info.flags & kVrrDisplayMode)),
                  int(!!(info.flags & kVrrIndicator)));
    } else if (context_key == logged_context_key_) {
      return;
    }
    logged_context_key_ = context_key;
    REXLOG_INFO("[vrr]   {}", context);
  }

  // What the driver's VRR request may follow (VRR dropped for seconds to minutes with the
  // game in front): G-SYNC set for full screen only stops once Windows composes the game's frames
  // with something else - another window over the game (an overlay, a popup), the game not in
  // front, its window not covering the display. Logged with each VRR change and whenever it changes
  // (the key: everything but the windows' places). Program names and window classes only, never
  // window titles.
  std::string Context(const std::wstring& display_name, std::string* key) {
    const HWND game = static_cast<HWND>(fm4::settings::GameWindowHandle());
    std::string text;
    const HWND front = GetForegroundWindow();
    if (!front) {
      text = "in front: nothing";
    } else if (front == game) {
      text = "in front: the game";
    } else {
      text = "in front: " + Describe(front);
    }
    *key = text;
    if (!game) {
      text += "; no game window";
      *key = text;
      return text;
    }
    RECT window = {};
    GetWindowRect(game, &window);
    // The windows above the game's in the Z order that overlap it, top-level ones only.
    std::string over;
    int listed = 0, more = 0;
    for (HWND above = GetWindow(game, GW_HWNDPREV); above; above = GetWindow(above, GW_HWNDPREV)) {
      RECT rect, overlap;
      BOOL cloaked = FALSE;
      if (!IsWindowVisible(above) || !GetWindowRect(above, &rect) ||
          !IntersectRect(&overlap, &rect, &window)) {
        continue;
      }
      DwmGetWindowAttribute(above, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
      if (cloaked) continue;  // hidden by DWM (a suspended app's window, another virtual desktop)
      if (listed == 6) {
        ++more;
        continue;
      }
      ++listed;
      const LONG_PTR ex = GetWindowLongPtrW(above, GWL_EXSTYLE);
      const std::string described = Describe(above);
      std::string flags;
      if (ex & WS_EX_TOPMOST) flags += ", topmost";
      if (ex & WS_EX_LAYERED) {
        BYTE alpha = 255;
        DWORD what = 0;
        flags += GetLayeredWindowAttributes(above, nullptr, &alpha, &what) && (what & LWA_ALPHA)
                     ? ", layered, alpha " + std::to_string(alpha)
                     : std::string(", layered");
      }
      if (ex & WS_EX_TRANSPARENT) flags += ", click-through";
      over += (over.empty() ? "" : "; ") + described + " " +
              std::to_string(overlap.right - overlap.left) + "x" +
              std::to_string(overlap.bottom - overlap.top) + flags;
      *key += "|" + described;
    }
    if (more) over += "; " + std::to_string(more) + " more";
    text += "; over the game: " + (over.empty() ? std::string("nothing") : over);
    std::string place;
    MONITORINFO monitor = {};
    monitor.cbSize = sizeof(monitor);
    if (IsIconic(game)) {
      place = "minimized";
    } else if (GetMonitorInfoW(MonitorFromWindow(game, MONITOR_DEFAULTTONEAREST), &monitor) &&
               EqualRect(&monitor.rcMonitor, &window)) {
      place = "covers its display";
    } else {
      place = std::to_string(window.left) + "," + std::to_string(window.top) + " " +
              std::to_string(window.right - window.left) + "x" +
              std::to_string(window.bottom - window.top) + ", display " +
              std::to_string(monitor.rcMonitor.right - monitor.rcMonitor.left) + "x" +
              std::to_string(monitor.rcMonitor.bottom - monitor.rcMonitor.top);
    }
    DEVMODEW mode = {};
    mode.dmSize = sizeof(mode);
    if (EnumDisplaySettingsW(display_name.c_str(), ENUM_CURRENT_SETTINGS, &mode)) {
      place += ", " + std::to_string(mode.dmDisplayFrequency) + " Hz";
    }
    text += "; the game's window: " + place;
    *key += "|" + place;
    return text;
  }

  // "program.exe (window class)"; the program's name by process, kept while that process lives. The
  // end-user build names no other program (the player's log is theirs to post): "FM4ever" or
  // "another program" only.
  std::string Describe(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
#if !FM4EVER_DEV_TOOLS
    return pid == GetCurrentProcessId() ? "FM4ever" : "another program";
#else
    char class_name[128] = {};
    GetClassNameA(hwnd, class_name, int(sizeof(class_name)));
    auto found = programs_.find(pid);
    if (found == programs_.end()) {
      if (programs_.size() > 64) programs_.clear();
      std::string program = "pid " + std::to_string(pid);
      if (pid == GetCurrentProcessId()) {
        program = "FM4ever";
      } else if (HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t path[MAX_PATH];
        DWORD size = MAX_PATH;
        if (QueryFullProcessImageNameW(process, 0, path, &size)) {
          std::wstring file(path, size);
          file = file.substr(file.find_last_of(L"\\/") + 1);
          const int bytes = WideCharToMultiByte(CP_UTF8, 0, file.data(), int(file.size()), nullptr, 0,
                                                nullptr, nullptr);
          program.assign(size_t(bytes), '\0');
          WideCharToMultiByte(CP_UTF8, 0, file.data(), int(file.size()), program.data(), bytes,
                              nullptr, nullptr);
        }
        CloseHandle(process);
      }
      found = programs_.emplace(pid, program).first;
    }
    return found->second + " (" + class_name + ")";
#endif
  }

  NvGetDisplayIdByDisplayName get_display_id_ = nullptr;
  NvGetVrrInfo get_vrr_info_ = nullptr;
  std::string display_name_;
  uint32_t display_id_ = 0;
  uint32_t logged_flags_ = ~0u;
  std::string logged_context_key_;
  std::map<DWORD, std::string> programs_;
  std::jthread thread_;  // last: starts once the members above exist; joined first
};

#endif

}  // namespace

VrrState CurrentVrrState() {
  g_asked = Clock::now().time_since_epoch().count();
#ifdef _WIN32
  static Poller poller;  // started on first use; stopped and joined at exit
#endif
  return g_state;
}

}  // namespace fm4::gpu
