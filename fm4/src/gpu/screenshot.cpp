#include "gpu/screenshot.h"
#include "app/dev_tools.h"

#if defined(_WIN32)
// WIC (the PNG encoder); first, so no header brings in min/max macros.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#else
// Elsewhere (the Linux build): SDL3's PNG writer, and localtime_s.
#include <SDL3/SDL.h>

#include "app/win32_shim.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/system/interfaces/graphics.h>
#include <rex/ui/keybinds.h>

#include "app/install_paths.h"
#include "live/shadow_renderer.h"
#include "app/path_text.h"

REXCVAR_DEFINE_STRING(fm4_screenshot_dir, "screenshots", "FM4",
                      "Folder for screenshots (the bind_screenshot key, F12): one PNG per press, "
                      "named FM4 <date> <time>.png; relative to the working directory");
FM4_DEV_CVAR_INT32(fm4_screenshot_every, 0, "FM4",
                   "Test aid: also take a screenshot every this many seconds (0: only on the key), "
                   "e.g. to look through a long scripted run afterwards");

namespace fm4::gpu {

namespace {

using Clock = std::chrono::steady_clock;
#if defined(_WIN32)
using Microsoft::WRL::ComPtr;
#endif

// Set by the key (UI thread), taken at the next swap (GPU thread). A held key repeats: presses
// closer than this to the last one taken are ignored.
std::atomic<bool> g_requested{false};
constexpr std::chrono::milliseconds kRepeatGap{500};

// Screenshots still being encoded; presses beyond this while the disk is slow are dropped.
std::atomic<int> g_in_flight{0};
constexpr int kMaxInFlight = 4;

// The port's pages drawn into screenshots (AddScreenshotOverlay), in the order added.
std::mutex g_overlay_mutex;
std::vector<ScreenshotOverlay> g_overlays;

void TellOverlay() {
  std::vector<ScreenshotOverlay> overlays;
  {
    std::lock_guard lock(g_overlay_mutex);
    overlays = g_overlays;
  }
  for (const ScreenshotOverlay& overlay : overlays) {
    if (overlay.requested) overlay.requested();
  }
}

// The page's `swapped`, set once at the start (Initialize) and called every frame: read without the
// lock's cost once set.
std::atomic<bool> g_overlay_swapped{false};
std::function<void()> g_swapped;

void TellOverlaySwap() {
  if (g_overlay_swapped.load(std::memory_order_acquire) && g_swapped) g_swapped();
}

#if defined(_WIN32)
// WIC's PNG encoder (zlib, adaptive row filters): 8-bit B, G, R rows. COM is initialized on the
// calling thread. The rows go in strips, `progress` told the share written after each; the file is
// byte for byte the one a single WritePixels call writes (checked on a 3840x2160 BigShot, strips of
// 1 to 1000 rows).
bool WritePng(const std::filesystem::path& path, uint32_t width, uint32_t height,
              const std::vector<uint8_t>& bgr, const PictureProgress& progress) {
  ComPtr<IWICImagingFactory> factory;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&factory)))) {
    return false;
  }
  ComPtr<IWICStream> stream;
  if (FAILED(factory->CreateStream(&stream)) ||
      FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) {
    return false;
  }
  ComPtr<IWICBitmapEncoder> encoder;
  if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
      FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) {
    return false;
  }
  ComPtr<IWICBitmapFrameEncode> frame;
  ComPtr<IPropertyBag2> options;
  if (FAILED(encoder->CreateNewFrame(&frame, &options)) || FAILED(frame->Initialize(options.Get())) ||
      FAILED(frame->SetSize(width, height))) {
    return false;
  }
  // The encoder may answer with the format it would rather have; PNG takes 24-bit BGR as is.
  WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
  if (FAILED(frame->SetPixelFormat(&format)) || format != GUID_WICPixelFormat24bppBGR) return false;
  const UINT stride = width * 3;
  const uint32_t strip = progress ? std::max<uint32_t>(1, (height + 31) / 32) : height;
  for (uint32_t y = 0; y < height; y += strip) {
    const uint32_t rows = std::min(strip, height - y);
    if (FAILED(frame->WritePixels(rows, stride, rows * stride,
                                  const_cast<BYTE*>(bgr.data()) + size_t(y) * stride))) {
      return false;
    }
    if (progress) progress(double(y + rows) / height);
  }
  return SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
}
#else
// SDL3's PNG encoder (stb_image_write's, through miniz): 8-bit B, G, R rows. It compresses the
// whole picture in one call, so `progress` is never told.
bool WritePng(const std::filesystem::path& path, uint32_t width, uint32_t height,
              const std::vector<uint8_t>& bgr, const PictureProgress&) {
  SDL_Surface* surface = SDL_CreateSurfaceFrom(int(width), int(height), SDL_PIXELFORMAT_BGR24,
                                               const_cast<uint8_t*>(bgr.data()), int(width * 3));
  if (!surface) return false;
  const bool ok = SDL_SavePNG(surface, fm4::PathText(path).c_str());
  SDL_DestroySurface(surface);
  return ok;
}
#endif

// 8-bit B, G, R rows as the PNG `path`, its folder made if needed; written under another name and
// renamed, so a PNG of that name is always complete. The calling thread waits for it.
bool WritePngFile(const std::filesystem::path& path, uint32_t width, uint32_t height,
                  const std::vector<uint8_t>& bgr, const PictureProgress& progress = {}) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::filesystem::path partial = path;
  partial += ".part";
#if defined(_WIN32)
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  bool ok = WritePng(partial, width, height, bgr, progress);
  if (SUCCEEDED(com)) CoUninitialize();
#else
  bool ok = WritePng(partial, width, height, bgr, progress);
#endif
  if (ok) {
    std::filesystem::rename(partial, path, ec);
    ok = !ec;
  }
  if (!ok) std::filesystem::remove(partial, ec);
  return ok;
}

// "FM4 YYYY-MM-DD HH-MM-SS.png", or "... (2).png" and on for more in the same second; `prefix`
// in place of "FM4" for other kinds of picture ("FM4 BigShot").
std::filesystem::path NewPath(std::string_view prefix = "FM4") {
  static std::mutex mutex;
  static std::string last_stamp;
  static int last_number = 1;
  std::lock_guard lock(mutex);
  // A relative folder is the install's data folder's (%LOCALAPPDATA%\FM4ever, or the portable
  // folder), not the working folder or the game folder.
  std::filesystem::path dir = fm4::install_paths::PlayerFilesDir(REXCVAR_GET(fm4_screenshot_dir));
  if (dir.empty()) dir = fm4::install_paths::PlayerFilesDir("screenshots");  // (an empty setting: the default folder)
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  localtime_s(&local, &now);
  char time_text[32];
  std::strftime(time_text, sizeof(time_text), "%Y-%m-%d %H-%M-%S", &local);
  const std::string stamp = fmt::format("{} {}", prefix, time_text);
  int number = stamp == last_stamp ? last_number + 1 : 1;
  std::error_code ec;
  for (;; ++number) {
    const std::filesystem::path path =
        dir / (number == 1 ? fmt::format("{}.png", stamp) : fmt::format("{} ({}).png", stamp, number));
    if (!std::filesystem::exists(path, ec)) {
      last_stamp = stamp;
      last_number = number;
      return std::filesystem::absolute(path, ec);
    }
  }
}

// Answers the key at the swaps (GPU thread).
class ScreenshotObserver : public rex::system::IGpuObserver {
 public:
  ScreenshotObserver(renderer::live::ShadowRenderer* shadow, CapturePresented capture)
      : shadow_(shadow), capture_(std::move(capture)) {}

  void OnSwap(const rex::system::GpuSwapInfo&) override {
    TellOverlaySwap();
    // Xenos presents: the presenter has had the frame of the swap the key was taken at since then.
    if (capture_pending_) {
      capture_pending_ = false;
      uint32_t width = 0, height = 0;
      std::vector<uint8_t> rgb;
      if (capture_ && capture_(&width, &height, &rgb) && width && height) {
        SaveScreenshot(width, height, std::move(rgb));
      } else {
        REXLOG_WARN("[screenshot] the presented image could not be read");
      }
    }
    if (const int every = REXCVAR_GET(fm4_screenshot_every); every > 0) {
      const Clock::time_point now = Clock::now();
      if (next_timed_ == Clock::time_point{}) next_timed_ = now + std::chrono::seconds(every);
      if (now >= next_timed_) {
        next_timed_ = now + std::chrono::seconds(every);
        g_requested.store(true, std::memory_order_relaxed);
      }
    }
    if (!g_requested.exchange(false, std::memory_order_relaxed)) return;
    TellOverlay();
    if (shadow_ && shadow_->Presenting()) {
      shadow_->RequestScreenshot();
    } else {
      capture_pending_ = true;
    }
  }

 private:
  renderer::live::ShadowRenderer* shadow_;
  CapturePresented capture_;
  bool capture_pending_ = false;
  Clock::time_point next_timed_{};  // fm4_screenshot_every
};

}  // namespace

void InstallScreenshots(rex::system::IGraphicsSystem* graphics,
                        renderer::live::ShadowRenderer* shadow, CapturePresented capture) {
  if (!graphics) return;
  // Called by the graphics system until it is destroyed: lives until static destruction.
  static std::unique_ptr<ScreenshotObserver> observer;
  observer = std::make_unique<ScreenshotObserver>(shadow, std::move(capture));
  if (!graphics->AddObserver(observer.get())) {
    REXLOG_ERROR("[screenshot] the GPU plugin does not support observers; no screenshots");
    return;
  }
  // The SDK's key binds (F3 debug overlay, F4 settings, F7 achievements): a cvar in the config,
  // keys of the game window only (UI thread).
  rex::ui::RegisterBind("bind_screenshot", "F12", "Save a screenshot (PNG, fm4_screenshot_dir)", [] {
    static Clock::time_point last{};
    const Clock::time_point now = Clock::now();
    if (now - last < kRepeatGap) return;
    last = now;
    g_requested.store(true, std::memory_order_relaxed);
  });
}

void RequestScreenshot() { g_requested.store(true, std::memory_order_relaxed); }

void SaveScreenshot(uint32_t width, uint32_t height, std::vector<uint8_t> rgb) {
  if (g_in_flight.fetch_add(1) >= kMaxInFlight) {
    g_in_flight.fetch_sub(1);
    REXLOG_WARN("[screenshot] {} screenshots are still being written; this one is dropped",
                kMaxInFlight);
    return;
  }
  const std::filesystem::path path = NewPath();
  std::vector<ScreenshotOverlay> overlays;
  {
    std::lock_guard lock(g_overlay_mutex);
    overlays = g_overlays;
  }
  std::thread([width, height, rgb = std::move(rgb), path, overlays = std::move(overlays)]() mutable {
    const Clock::time_point start = Clock::now();
    for (const ScreenshotOverlay& overlay : overlays) {
      if (overlay.composite) overlay.composite(width, height, &rgb);
    }
    for (size_t i = 0; i + 2 < rgb.size(); i += 3) std::swap(rgb[i], rgb[i + 2]);  // B, G, R
    if (WritePngFile(path, width, height, rgb)) {
      const auto ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
      REXLOG_INFO("[screenshot] {}x{} -> {} ({} ms)", width, height, fm4::PathText(path), ms);
    } else {
      REXLOG_ERROR("[screenshot] could not write {}", fm4::PathText(path));
    }
    g_in_flight.fetch_sub(1);
  }).detach();
}

std::filesystem::path WritePicture(std::string_view prefix, uint32_t width, uint32_t height,
                                   const std::vector<uint8_t>& bgr, const PictureProgress& progress) {
  if (!width || !height || bgr.size() < size_t(width) * height * 3) return {};
  const std::filesystem::path path = NewPath(prefix);
  return WritePngFile(path, width, height, bgr, progress) ? path : std::filesystem::path();
}

void AddScreenshotOverlay(ScreenshotOverlay overlay) {
  std::lock_guard lock(g_overlay_mutex);
  if (overlay.swapped && !g_overlay_swapped.load(std::memory_order_acquire)) {
    g_swapped = overlay.swapped;  // once: the GPU thread reads it unlocked from then on
    g_overlay_swapped.store(true, std::memory_order_release);
  }
  g_overlays.push_back(std::move(overlay));
}

}  // namespace fm4::gpu
