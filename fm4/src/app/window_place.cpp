// The window's place: see window_place.h.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <shellscalingapi.h>

#include "app/window_place.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ui/window.h>
#include <rex/ui/windowed_app_context.h>

#include "app/user_settings.h"

REXCVAR_DEFINE_STRING(fm4_window_monitor, "", "FM4",
                      "The monitor the window was on, by its own name (from its EDID, e.g. DELL "
                      "U3425WE; else Windows' \\\\.\\DISPLAYn): kept in fm4.user.toml with the "
                      "window's place (window_position, window_width / window_height, "
                      "window_maximized). At start the window goes back to it - fullscreen too - or, "
                      "if it is not connected, opens centered on the primary monitor");
REXCVAR_DEFINE_STRING(fm4_window_monitor_rect, "", "FM4",
                      "That monitor's desktop rectangle then, as X,Y,WIDTH,HEIGHT: if the monitors "
                      "have been rearranged since, the window moves with its monitor");

namespace fm4::window_place {

namespace {

constexpr const char* kKeys[] = {"window_position",    "window_width",
                                 "window_height",      "window_maximized",
                                 "fm4_window_monitor", "fm4_window_monitor_rect"};

// A save waits for the changes to stop this long (a keyboard move, Win+arrow snaps).
constexpr auto kSaveDelay = std::chrono::milliseconds(750);

rex::ui::WindowedAppContext* g_context = nullptr;
rex::ui::Window* g_window = nullptr;

std::mutex g_mutex;
std::condition_variable g_wake;
std::chrono::steady_clock::time_point g_due;  // under g_mutex
bool g_pending = false;                        // under g_mutex
bool g_thread_started = false;                 // under g_mutex
bool g_stopped = false;                        // under g_mutex: the game is closing

std::string Flag(std::string_view name) { return rex::cvar::GetFlagByName(name); }

void Set(std::string_view key, std::string_view value) {
  if (Flag(key) == value) return;
  if (!rex::cvar::SetFlagByName(key, value)) {
    REXLOG_ERROR("[window] {} = {} rejected", key, value);
  } else {
    REXLOG_INFO("[window] {} = {}", key, value);
  }
}

bool Enabled() { return !Flag("fm4_user_config").empty(); }

std::string Utf8(const wchar_t* text) {
  const int length = int(wcslen(text));
  if (!length) return {};
  const int size = WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0, nullptr, nullptr);
  std::string out(size_t(std::max(size, 0)), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text, length, out.data(), size, nullptr, nullptr);
  return out;
}

struct Monitor {
  std::wstring device;  // \\.\DISPLAYn
  std::string name;     // the monitor's own name (EDID), else the device name
  RECT rect = {};       // on the desktop, physical pixels
  RECT work = {};       // without the taskbar
  bool primary = false;
  UINT dpi = USER_DEFAULT_SCREEN_DPI;
};

// Windows' display configuration: \\.\DISPLAYn -> the monitor's own name.
std::map<std::wstring, std::string> MonitorNames() {
  std::map<std::wstring, std::string> names;
  UINT32 path_count = 0, mode_count = 0;
  if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) !=
      ERROR_SUCCESS) {
    return names;
  }
  std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
  std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
  if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count,
                         modes.data(), nullptr) != ERROR_SUCCESS) {
    return names;
  }
  for (UINT32 i = 0; i < path_count; ++i) {
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
    source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source.header.size = sizeof(source);
    source.header.adapterId = paths[i].sourceInfo.adapterId;
    source.header.id = paths[i].sourceInfo.id;
    DISPLAYCONFIG_TARGET_DEVICE_NAME target = {};
    target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    target.header.size = sizeof(target);
    target.header.adapterId = paths[i].targetInfo.adapterId;
    target.header.id = paths[i].targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
        DisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS) {
      continue;
    }
    // A cloned display shows one source on several monitors: the first names it.
    names.emplace(source.viewGdiDeviceName, Utf8(target.monitorFriendlyDeviceName));
  }
  return names;
}

Monitor Describe(HMONITOR handle, const std::map<std::wstring, std::string>& names) {
  Monitor m;
  MONITORINFOEXW info = {};
  info.cbSize = sizeof(info);
  if (!GetMonitorInfoW(handle, &info)) return m;
  m.device = info.szDevice;
  m.rect = info.rcMonitor;
  m.work = info.rcWork;
  m.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
  const auto name = names.find(m.device);
  m.name = name != names.end() && !name->second.empty() ? name->second : Utf8(m.device.c_str());
  UINT dpi_x = 0, dpi_y = 0;
  if (SUCCEEDED(GetDpiForMonitor(handle, MDT_EFFECTIVE_DPI, &dpi_x, &dpi_y)) && dpi_x) {
    m.dpi = dpi_x;
  }
  return m;
}

std::vector<Monitor> Monitors() {
  struct Search {
    std::map<std::wstring, std::string> names;
    std::vector<Monitor> found;
  } search{MonitorNames(), {}};
  EnumDisplayMonitors(
      nullptr, nullptr,
      [](HMONITOR handle, HDC, LPRECT, LPARAM param) -> BOOL {
        auto* s = reinterpret_cast<Search*>(param);
        Monitor m = Describe(handle, s->names);
        if (!m.device.empty()) s->found.push_back(std::move(m));
        return TRUE;
      },
      LPARAM(&search));
  return search.found;
}

bool ParseInts(std::string_view text, int* out, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    const auto result = std::from_chars(text.data(), text.data() + text.size(), out[i]);
    if (result.ec != std::errc()) return false;
    text.remove_prefix(size_t(result.ptr - text.data()));
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    if (i + 1 < count) {
      if (text.empty() || text.front() != ',') return false;
      text.remove_prefix(1);
    }
  }
  return text.empty();
}

std::string RectText(const RECT& r) {
  return fmt::format("{},{},{},{}", r.left, r.top, r.right - r.left, r.bottom - r.top);
}

bool ParseRect(std::string_view text, RECT* rect) {
  int v[4];
  if (!ParseInts(text, v, 4) || v[2] <= 0 || v[3] <= 0) return false;
  *rect = {v[0], v[1], v[0] + v[2], v[1] + v[3]};
  return true;
}

bool SameRect(const RECT& a, const RECT& b) {
  return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

// The remembered monitor among those connected now: by its name, and of two with that name (two
// monitors of one model) the one still at the remembered rectangle.
const Monitor* FindRemembered(const std::vector<Monitor>& monitors) {
  const std::string name = Flag("fm4_window_monitor");
  if (name.empty()) return nullptr;
  RECT saved = {};
  const bool has_rect = ParseRect(Flag("fm4_window_monitor_rect"), &saved);
  const Monitor* found = nullptr;
  for (const Monitor& m : monitors) {
    if (m.name != name) continue;
    if (!found || (has_rect && SameRect(m.rect, saved))) found = &m;
  }
  return found;
}

// UI thread.
void Save() {
  if (!Enabled()) return;
  NoteMonitor();
  fm4::settings::SaveKeys(kKeys);
}

void StartSaveThread() {
  std::thread([] {
    std::unique_lock lock(g_mutex);
    for (;;) {
      g_wake.wait(lock, [] { return g_pending || g_stopped; });
      if (g_stopped) return;
      // Wait for the changes to stop: each one moves the time on.
      while (g_pending && !g_stopped && std::chrono::steady_clock::now() < g_due) {
        g_wake.wait_until(lock, g_due);
      }
      if (g_stopped) return;
      g_pending = false;
      lock.unlock();
      if (g_context) g_context->CallInUIThread(Save);
      lock.lock();
    }
  }).detach();
}

}  // namespace

std::span<const char* const> Keys() { return kKeys; }

void Restore() {
  if (!Enabled()) return;
  const std::string name = Flag("fm4_window_monitor");
  if (name.empty()) return;  // nothing remembered yet
  const std::vector<Monitor> monitors = Monitors();
  const Monitor* m = FindRemembered(monitors);
  if (!m) {
    // Unplugged, or renamed: the default place, which is never off-screen.
    std::string connected;
    for (const Monitor& c : monitors) connected += (connected.empty() ? "" : ", ") + c.name;
    REXLOG_WARN("[window] the monitor the window was on, {}, is not connected (now: {}): it opens "
                "centered on the primary monitor at fm4.toml's size",
                name, connected);
    Set("window_position", "");
    Set("window_width", fm4::settings::ConfigDefault("window_width"));
    Set("window_height", fm4::settings::ConfigDefault("window_height"));
    return;
  }
  // The window's size on that monitor, physical pixels.
  uint32_t logical_width = 0, logical_height = 0;
  rex::ui::Window::ResolveConfiguredLogicalSize(logical_width, logical_height);
  const int width = MulDiv(int(logical_width), int(m->dpi), USER_DEFAULT_SCREEN_DPI);
  const int height = MulDiv(int(logical_height), int(m->dpi), USER_DEFAULT_SCREEN_DPI);
  const RECT& work = m->work;
  int x = 0, y = 0;
  int position[2];
  const bool positioned = ParseInts(Flag("window_position"), position, 2);
  if (positioned) {
    // With its monitor if the monitors have been rearranged (or the primary one changed, which
    // moves the desktop's origin), and inside it - the SDK then brings the frame in too.
    x = position[0];
    y = position[1];
    RECT saved = {};
    if (ParseRect(Flag("fm4_window_monitor_rect"), &saved)) {
      x += m->rect.left - saved.left;
      y += m->rect.top - saved.top;
    }
    x = std::clamp(x, int(work.left), std::max(int(work.left), int(work.right) - width));
    y = std::clamp(y, int(work.top), std::max(int(work.top), int(work.bottom) - height));
  } else {
    // Only the monitor is known (the window has only been fullscreen): centered on it.
    x = work.left + std::max(0, int(work.right - work.left) - width) / 2;
    y = work.top + std::max(0, int(work.bottom - work.top) - height) / 2;
  }
  Set("window_position", fmt::format("{},{}", x, y));
  REXLOG_INFO("[window] opens on {} ({}, {}) at {},{}, {}x{}{}{}", name, Utf8(m->device.c_str()),
              RectText(m->rect), x, y, width, height,
              Flag("window_maximized") == "true" ? ", maximized" : "",
              Flag("fullscreen") == "true" ? "; fullscreen there" : "");
}

void Initialize(rex::ui::WindowedAppContext* context, rex::ui::Window* window) {
  g_context = context;
  g_window = window;
}

void Changed() {
  if (!Enabled() || !g_context) return;
  {
    std::lock_guard lock(g_mutex);
    if (g_stopped) return;
    g_due = std::chrono::steady_clock::now() + kSaveDelay;
    g_pending = true;
    if (!g_thread_started) {
      g_thread_started = true;
      StartSaveThread();
    }
  }
  g_wake.notify_all();
}

void SaveNow() {
  {
    std::lock_guard lock(g_mutex);
    g_pending = false;
    g_stopped = true;
  }
  g_wake.notify_all();
  Save();
}

void NoteMonitor() {
  if (!Enabled() || !g_window) return;
  const HWND hwnd = static_cast<HWND>(g_window->GetNativeWindowHandle());
  if (!hwnd) return;
  // A minimized window's is the one it was on before.
  const Monitor m = Describe(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), MonitorNames());
  if (m.device.empty()) return;
  // Exclusive fullscreen changes the monitor's mode, and with it the desktop's layout, for a while:
  // its rectangle then is not the one the window's place relates to.
  const bool mode_changed = Flag("fullscreen") == "true" && Flag("fullscreen_exclusive") == "true";
  if (mode_changed && Flag("fm4_window_monitor") == m.name) return;
  Set("fm4_window_monitor", m.name);
  Set("fm4_window_monitor_rect", RectText(m.rect));
}

std::wstring RememberedDisplay() {
  if (!Enabled()) return {};
  const std::vector<Monitor> monitors = Monitors();
  const Monitor* m = FindRemembered(monitors);
  return m ? m->device : std::wstring();
}

}  // namespace fm4::window_place
