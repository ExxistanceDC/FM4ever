// The window's place in the Linux build: window_place.h, with SDL's displays where window_place.cpp
// asks Win32 (the display's own name, its desktop rectangle and usable area). The same keys and the same rules: the
// window goes back to the remembered display, moved with it if the displays were rearranged and kept inside it, or
// opens centred on the primary display when that display is not connected. Moot in the Steam Deck's Game Mode (one
// fullscreen display); a desktop with two monitors gets the Windows behaviour.
#if defined(_WIN32)
#error "window_place_sdl.cpp is for the Linux build (window_place.cpp on Windows)"
#endif

#include "app/window_place.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

#include <SDL3/SDL.h>
#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ui/window.h>
#include <rex/ui/windowed_app_context.h>

#include "app/display_sdl.h"
#include "app/user_settings.h"

REXCVAR_DEFINE_STRING(fm4_window_monitor, "", "FM4",
                      "The monitor the window was on, by its own name (as the system names it, e.g. "
                      "DELL U3425WE): kept in fm4.user.toml with the window's place (window_position, "
                      "window_width / window_height, window_maximized). At start the window goes back to it "
                      "- fullscreen too - or, if it is not connected, opens centered on the primary monitor");
REXCVAR_DEFINE_STRING(fm4_window_monitor_rect, "", "FM4",
                      "That monitor's desktop rectangle then, as X,Y,WIDTH,HEIGHT: if the monitors "
                      "have been rearranged since, the window moves with its monitor");

namespace fm4::window_place {

namespace {

constexpr const char* kKeys[] = {"window_position",    "window_width",
                                 "window_height",      "window_maximized",
                                 "fm4_window_monitor", "fm4_window_monitor_rect"};

// A save waits for the changes to stop this long.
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

struct Rect {
  int x = 0, y = 0, w = 0, h = 0;
};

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

std::string RectText(const Rect& r) { return fmt::format("{},{},{},{}", r.x, r.y, r.w, r.h); }

bool ParseRect(std::string_view text, Rect* rect) {
  int v[4];
  if (!ParseInts(text, v, 4) || v[2] <= 0 || v[3] <= 0) return false;
  *rect = {v[0], v[1], v[2], v[3]};
  return true;
}

Rect Bounds(const display_sdl::Display& d) { return {d.x, d.y, d.w, d.h}; }

// The remembered display among those connected now: by its name, and of two with that name the one still at the
// remembered rectangle.
const display_sdl::Display* FindRemembered(const std::vector<display_sdl::Display>& displays) {
  const std::string name = Flag("fm4_window_monitor");
  if (name.empty()) return nullptr;
  Rect saved;
  const bool has_rect = ParseRect(Flag("fm4_window_monitor_rect"), &saved);
  const display_sdl::Display* found = nullptr;
  for (const display_sdl::Display& d : displays) {
    if (d.name != name) continue;
    const Rect b = Bounds(d);
    if (!found || (has_rect && b.x == saved.x && b.y == saved.y && b.w == saved.w && b.h == saved.h)) found = &d;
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

std::wstring Wide(const std::string& utf8) {
  std::wstring out;
  for (size_t i = 0; i < utf8.size();) {
    const unsigned char c = static_cast<unsigned char>(utf8[i]);
    const int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
    if (n == 0 || i + size_t(n) > utf8.size()) {
      out.push_back(L'\xFFFD');
      ++i;
      continue;
    }
    uint32_t cp = n == 1 ? c : c & (0x7F >> n);
    for (int k = 1; k < n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(utf8[i + size_t(k)]) & 0x3F);
    out.push_back(static_cast<wchar_t>(cp));
    i += size_t(n);
  }
  return out;
}

}  // namespace

std::span<const char* const> Keys() { return kKeys; }

void Restore() {
  if (!Enabled()) return;
  const std::string name = Flag("fm4_window_monitor");
  if (name.empty()) return;  // nothing remembered yet
  if (!SDL_WasInit(SDL_INIT_VIDEO)) return;  // the window opens where the saved position says
  const std::vector<display_sdl::Display> displays = display_sdl::All();
  const display_sdl::Display* d = FindRemembered(displays);
  if (!d) {
    std::string connected;
    for (const display_sdl::Display& c : displays) connected += (connected.empty() ? "" : ", ") + c.name;
    REXLOG_WARN("[window] the monitor the window was on, {}, is not connected (now: {}): it opens "
                "centered on the primary monitor at fm4.toml's size",
                name, connected);
    Set("window_position", "");
    Set("window_width", fm4::settings::ConfigDefault("window_width"));
    Set("window_height", fm4::settings::ConfigDefault("window_height"));
    return;
  }
  // The window's size on that display, in desktop pixels.
  uint32_t logical_width = 0, logical_height = 0;
  rex::ui::Window::ResolveConfiguredLogicalSize(logical_width, logical_height);
  const int width = int(std::lround(float(logical_width) * d->content_scale));
  const int height = int(std::lround(float(logical_height) * d->content_scale));
  const Rect work = {d->usable_x, d->usable_y, d->usable_w, d->usable_h};
  int x = 0, y = 0;
  int position[2];
  if (ParseInts(Flag("window_position"), position, 2)) {
    x = position[0];
    y = position[1];
    Rect saved;
    if (ParseRect(Flag("fm4_window_monitor_rect"), &saved)) {
      x += d->x - saved.x;
      y += d->y - saved.y;
    }
    x = std::clamp(x, work.x, std::max(work.x, work.x + work.w - width));
    y = std::clamp(y, work.y, std::max(work.y, work.y + work.h - height));
  } else {
    x = work.x + std::max(0, work.w - width) / 2;
    y = work.y + std::max(0, work.h - height) / 2;
  }
  Set("window_position", fmt::format("{},{}", x, y));
  REXLOG_INFO("[window] opens on {} ({}) at {},{}, {}x{}{}{}", name, RectText(Bounds(*d)), x, y, width, height,
              Flag("window_maximized") == "true" ? ", maximized" : "",
              Flag("fullscreen") == "true" ? "; fullscreen there" : "");
}

void Initialize(rex::ui::WindowedAppContext* context, rex::ui::Window* window) {
  g_context = context;
  g_window = window;
}

void Changed() {
  display_sdl::RequestRefresh(0.0);  // the window may be on another display now (DISPLAY RESOLUTION, the refresh)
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
  if (!Enabled() || !g_window || !SDL_WasInit(SDL_INIT_VIDEO)) return;
  display_sdl::Refresh();
  const display_sdl::Display d = display_sdl::Current();
  if (!d.id || d.name.empty()) return;
  // Exclusive fullscreen changes the display's mode, and with it the desktop's layout, for a while.
  const bool mode_changed = Flag("fullscreen") == "true" && Flag("fullscreen_exclusive") == "true";
  if (mode_changed && Flag("fm4_window_monitor") == d.name) return;
  Set("fm4_window_monitor", d.name);
  Set("fm4_window_monitor_rect", RectText(Bounds(d)));
}

std::wstring RememberedDisplay() {
  if (!Enabled() || !SDL_WasInit(SDL_INIT_VIDEO)) return {};
  const std::vector<display_sdl::Display> displays = display_sdl::All();
  const display_sdl::Display* d = FindRemembered(displays);
  return d ? Wide(d->name) : std::wstring();
}

}  // namespace fm4::window_place
