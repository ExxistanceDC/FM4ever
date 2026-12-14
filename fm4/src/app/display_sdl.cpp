// The game's display on Linux; see display_sdl.h.
#include "app/display_sdl.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string>
#include <vector>

#include <SDL3/SDL.h>

#if defined(__linux__)
#include <dlfcn.h>
#include <cstdlib>
#endif

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/ui/image_decode.h>
#include <rex/ui/windowed_app_context.h>

#include "app/window_place.h"

#if __has_include("fm4ever_icon_png.h")
#include "fm4ever_icon_png.h"  // kIconPng: data\art\icon\FM4ever_256.png, embedded by fm4\CMakeLists.txt
#define FM4_HAS_ICON_PNG 1
#else
#define FM4_HAS_ICON_PNG 0
#endif

namespace fm4::display_sdl {
namespace {

rex::ui::WindowedAppContext* g_context = nullptr;
std::mutex g_mutex;
Display g_display;  // under g_mutex
std::atomic<int64_t> g_asked{0};  // steady_clock ticks of the last RequestRefresh that posted one

std::string Utf8(const std::wstring& wide) {
  std::string out;
  for (wchar_t c : wide) {
    const uint32_t cp = uint32_t(c);
    if (cp < 0x80) {
      out += char(cp);
    } else if (cp < 0x800) {
      out += char(0xC0 | (cp >> 6));
      out += char(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      out += char(0xE0 | (cp >> 12));
      out += char(0x80 | ((cp >> 6) & 0x3F));
      out += char(0x80 | (cp & 0x3F));
    } else {
      out += char(0xF0 | (cp >> 18));
      out += char(0x80 | ((cp >> 12) & 0x3F));
      out += char(0x80 | ((cp >> 6) & 0x3F));
      out += char(0x80 | (cp & 0x3F));
    }
  }
  return out;
}

// The game's window: this process's largest shown SDL window.
SDL_Window* GameWindow() {
  int count = 0;
  SDL_Window** windows = SDL_GetWindows(&count);
  SDL_Window* best = nullptr;
  int64_t area = 0;
  for (int i = 0; windows && i < count; ++i) {
    if (SDL_GetWindowFlags(windows[i]) & SDL_WINDOW_HIDDEN) continue;
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(windows[i], &w, &h);
    if (int64_t(w) * h > area) {
      area = int64_t(w) * h;
      best = windows[i];
    }
  }
  SDL_free(windows);
  return best;
}

Display Describe(SDL_DisplayID id) {
  Display d;
  if (!id) return d;
  d.id = id;
  if (const char* name = SDL_GetDisplayName(id)) d.name = name;
  if (const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(id)) {
    d.desktop = {mode->w, mode->h};
    d.refresh_hz = mode->refresh_rate_numerator > 0 && mode->refresh_rate_denominator > 0
                       ? double(mode->refresh_rate_numerator) / double(mode->refresh_rate_denominator)
                       : double(mode->refresh_rate);
  }
  d.content_scale = SDL_GetDisplayContentScale(id);
  if (!(d.content_scale > 0.0f)) d.content_scale = 1.0f;
  SDL_Rect r{};
  if (SDL_GetDisplayBounds(id, &r)) {
    d.x = r.x, d.y = r.y, d.w = r.w, d.h = r.h;
  }
  if (SDL_GetDisplayUsableBounds(id, &r)) {
    d.usable_x = r.x, d.usable_y = r.y, d.usable_w = r.w, d.usable_h = r.h;
  } else {
    d.usable_x = d.x, d.usable_y = d.y, d.usable_w = d.w, d.usable_h = d.h;
  }
  int count = 0;
  SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(id, &count);
  auto add = [&d](Mode m) {
    if (m.width <= 0 || m.height <= 0) return;
    if (std::none_of(d.modes.begin(), d.modes.end(),
                     [&](const Mode& o) { return o.width == m.width && o.height == m.height; })) {
      d.modes.push_back(m);
    }
  };
  for (int i = 0; modes && i < count; ++i) add({modes[i]->w, modes[i]->h});
  SDL_free(modes);
  add(d.desktop);
  std::sort(d.modes.begin(), d.modes.end(), [](const Mode& a, const Mode& b) {
    return a.width * a.height != b.width * b.height ? a.width * a.height > b.width * b.height : a.width > b.width;
  });
  return d;
}

#if defined(__linux__)
// gamescope's own refresh. Under gamescope (the Steam Deck's Game Mode) the game's X server is gamescope's
// Xwayland, whose modes are the panel's top rate (~90 Hz on the OLED Deck); gamescope then runs the panel at the
// rate the player set (60) a few seconds after the game starts, and SDL's desktop mode stays at the first one: Deck
// run read 89.887 Hz all along while GAMESCOPE_DISPLAY_REFRESH_RATE_FEEDBACK and xrandr said 60 / 59.81, so the
// VSYNC ON pacing (gpu\display_pacing.cpp: 60 is no whole fraction of 89.887) stood down the whole run. gamescope
// puts the panel's rate on its X root window as GAMESCOPE_DISPLAY_REFRESH_RATE_FEEDBACK (CARDINAL; Hz, or mHz in
// some versions); read here through libX11 opened at run time (SDL loads it the same way; nothing linked), on the
// game's DISPLAY, then :0 and :1 (gamescope's Xwayland servers). 0: no gamescope, or the atom not there.
class GamescopeRefresh {
 public:
  double Hz() {
    if (!Load()) return 0.0;
    for (Server& s : servers_) {
      if (!s.display) continue;
      unsigned long type = 0, items = 0, after = 0;
      int format = 0;
      unsigned char* data = nullptr;
      const int r = get_(s.display, root_(s.display), s.atom, 0, 1, 0, kCardinal, &type, &format, &items, &after, &data);
      double hz = 0.0;
      if (r == 0 && data && type == kCardinal && format == 32 && items >= 1) {
        const long v = *reinterpret_cast<long*>(data);  // format 32: C longs
        hz = v > 1000 ? double(v) / 1000.0 : double(v);
      }
      if (data) free_(data);
      if (hz >= 20.0 && hz <= 1000.0) return hz;
    }
    return 0.0;
  }

 private:
  static constexpr unsigned long kCardinal = 6;  // XA_CARDINAL
  struct Server {
    void* display = nullptr;
    unsigned long atom = 0;
  };

  bool Load() {
    if (tried_) return !servers_.empty();
    tried_ = true;
    // Only under gamescope: it sets GAMESCOPE_WAYLAND_DISPLAY for the programs it runs.
    if (!std::getenv("GAMESCOPE_WAYLAND_DISPLAY")) return false;
    void* lib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return false;
    using Open = void* (*)(const char*);
    using Intern = unsigned long (*)(void*, const char*, int);
    open_ = reinterpret_cast<Open>(dlsym(lib, "XOpenDisplay"));
    intern_ = reinterpret_cast<Intern>(dlsym(lib, "XInternAtom"));
    root_ = reinterpret_cast<unsigned long (*)(void*)>(dlsym(lib, "XDefaultRootWindow"));
    get_ = reinterpret_cast<Get>(dlsym(lib, "XGetWindowProperty"));
    free_ = reinterpret_cast<int (*)(void*)>(dlsym(lib, "XFree"));
    using Close = int (*)(void*);
    const Close close = reinterpret_cast<Close>(dlsym(lib, "XCloseDisplay"));
    if (!open_ || !intern_ || !root_ || !get_ || !free_ || !close) return false;
    std::string names[3] = {std::getenv("DISPLAY") ? std::getenv("DISPLAY") : "", ":0", ":1"};
    for (int i = 0; i < 3; ++i) {
      if (names[i].empty() || (i > 0 && names[i] == names[0])) continue;
      void* display = open_(names[i].c_str());
      if (!display) continue;
      const unsigned long atom = intern_(display, "GAMESCOPE_DISPLAY_REFRESH_RATE_FEEDBACK", 1);  // only if it exists
      if (!atom) {
        close(display);
        continue;
      }
      servers_.push_back({display, atom});
      REXLOG_INFO("[display] gamescope: the panel's refresh read from its X server {} "
                  "(GAMESCOPE_DISPLAY_REFRESH_RATE_FEEDBACK)",
                  names[i]);
    }
    return !servers_.empty();
  }

  using Get = int (*)(void*, unsigned long, unsigned long, long, long, int, unsigned long, unsigned long*, int*,
                      unsigned long*, unsigned long*, unsigned char**);
  bool tried_ = false;
  std::vector<Server> servers_;  // kept open for the process's life (one X connection each)
  void* (*open_)(const char*) = nullptr;
  unsigned long (*intern_)(void*, const char*, int) = nullptr;
  unsigned long (*root_)(void*) = nullptr;
  Get get_ = nullptr;
  int (*free_)(void*) = nullptr;
};

GamescopeRefresh g_gamescope;  // UI thread (Refresh)
#endif

}  // namespace

void Initialize(rex::ui::WindowedAppContext* context) {
  g_context = context;
  Refresh();
}

std::vector<Display> All() {
  std::vector<Display> out;
  if (!SDL_WasInit(SDL_INIT_VIDEO)) return out;
  int count = 0;
  SDL_DisplayID* ids = SDL_GetDisplays(&count);
  for (int i = 0; ids && i < count; ++i) out.push_back(Describe(ids[i]));
  SDL_free(ids);
  return out;
}

void Refresh() {
  if (!SDL_WasInit(SDL_INIT_VIDEO)) return;
  SDL_DisplayID id = 0;
  if (SDL_Window* window = GameWindow()) id = SDL_GetDisplayForWindow(window);
  if (!id) {
    const std::string remembered = Utf8(fm4::window_place::RememberedDisplay());
    if (!remembered.empty()) {
      for (const Display& d : All()) {
        if (d.name == remembered) id = d.id;
      }
    }
  }
  if (!id) {
    const int monitor = std::atoi(rex::cvar::GetFlagByName("monitor").c_str());
    int count = 0;
    SDL_DisplayID* ids = SDL_GetDisplays(&count);
    if (ids && monitor > 0 && monitor <= count) id = ids[monitor - 1];
    SDL_free(ids);
  }
  if (!id) id = SDL_GetPrimaryDisplay();
  Display d = Describe(id);
#if defined(__linux__)
  // Under gamescope its own refresh, read again at every Refresh (RequestRefresh: every 2 s while the present path
  // asks): the rate it runs the panel at, which changes after the game starts.
  if (const double hz = g_gamescope.Hz(); hz > 0.0) {
    if (std::abs(hz - d.refresh_hz) > 0.001 && std::abs(hz - g_display.refresh_hz) > 0.001) {
      REXLOG_INFO("[display] gamescope runs the panel at {:.3f} Hz (SDL's mode says {:.3f}): the game follows "
                  "gamescope's",
                  hz, d.refresh_hz);
    }
    d.refresh_hz = hz;
  }
#endif
  std::lock_guard lock(g_mutex);
  if (d.id != g_display.id || d.desktop.width != g_display.desktop.width ||
      d.desktop.height != g_display.desktop.height || std::abs(d.refresh_hz - g_display.refresh_hz) > 0.001 ||
      d.modes.size() != g_display.modes.size()) {
    REXLOG_INFO("[display] {}: {}x{} at {:.3f} Hz, {} modes", d.name.empty() ? "(unnamed)" : d.name, d.desktop.width,
                d.desktop.height, d.refresh_hz, d.modes.size());
  }
  g_display = std::move(d);
}

Display Current() {
  std::lock_guard lock(g_mutex);
  return g_display;
}

void RequestRefresh(double seconds) {
  if (!g_context) return;
  const int64_t now = std::chrono::steady_clock::now().time_since_epoch().count();
  const int64_t gap =
      std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(seconds)).count();
  int64_t asked = g_asked.load();
  if (asked && now - asked < gap) return;
  if (!g_asked.compare_exchange_strong(asked, now)) return;
  g_context->CallInUIThread([] { Refresh(); });
}

void SetWindowIcon() {
#if FM4_HAS_ICON_PNG
  SDL_Window* window = GameWindow();
  if (!window) return;
  int w = 0, h = 0;
  std::vector<uint8_t> rgba = rex::ui::DecodeImageRGBA(kIconPng, kIconPngSize, w, h);
  if (rgba.empty() || w <= 0 || h <= 0) return;
  if (SDL_Surface* icon = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, rgba.data(), w * 4)) {
    if (!SDL_SetWindowIcon(window, icon)) REXLOG_WARN("[display] window icon: {}", SDL_GetError());
    SDL_DestroySurface(icon);
  }
#endif
}

}  // namespace fm4::display_sdl
