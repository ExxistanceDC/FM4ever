// The game's display on Linux; see display_sdl.h.
#include "app/display_sdl.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string>

#include <SDL3/SDL.h>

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
