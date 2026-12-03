// The display the game shows on, for HDR output. On Windows: DXGI (IDXGIOutput6::GetDesc1:
// its colour space - BT.2020 PQ when Windows HDR is on - and the luminance it reports) and Windows'
// display configuration (its name, whether it can do HDR, the SDR content brightness), queried by a
// thread every 2 seconds with a new DXGI factory (one keeps what it saw when it was made), so turning
// Windows HDR on or off, or dragging the window to another display, is noticed while the game runs.
// Presenting through Vulkan, HDR also needs the presenter's surface to offer an HDR10
// swap chain (BT.2020 PQ; the SDK's Vulkan presenter says so each time it makes one, and again after
// the window moves to another display or the displays change - its window events, and this file's
// query seeing Windows HDR or the display change, ask it; nothing per frame). On Linux that
// answer is the whole query: gamescope offers HDR10 to the game's window only while its own output is
// HDR (a Steam Deck OLED in Game Mode with HDR on); X11 desktops offer none.
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <dxgi1_6.h>
#include <wrl/client.h>
#endif

#include "gpu/hdr_display.h"
#include "app/dev_tools.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/window_sdl.h>
#include <rex/ui/windowed_app_context.h>

#include "app/user_settings.h"
#include "exec/hdr.h"

REXCVAR_DEFINE_BOOL(fm4_hdr, false, "FM4",
                    "PC DISPLAY > HDR: HDR10 output on an HDR display with HDR on (Windows: Use HDR; "
                    "a Steam Deck OLED: HDR in Game Mode) - the 3D scene's highlights above SDR white, "
                    "the HUD and menus at the paper white. Off, or on a display without HDR: SDR, the "
                    "Xbox 360's image. Applies at once");
REXCVAR_DEFINE_INT32(fm4_hdr_paper_white, 0, "FM4",
                     "PC DISPLAY > HDR BRIGHTNESS: the brightness of SDR white - the HUD, menus and "
                     "the picture below its highlights - in nits. 0 = AUTO, Windows' SDR content "
                     "brightness for the display (Settings > Display > HDR; 200 where none is "
                     "reported). Applies at once")
    .range(0, 1000);
REXCVAR_DEFINE_INT32(fm4_hdr_peak, 0, "FM4",
                     "PC DISPLAY > PEAK BRIGHTNESS: the brightest highlights, in nits. 0 = AUTO, "
                     "what the display reports as its peak (1000 if it reports none). Applies at once")
    .range(0, 10000);
FM4_DEV_CVAR_BOOL(fm4_debug_hdr_force, false, "FM4",
                  "Test aid: HDR output as on an HDR display with HDR on, whatever the display (peak "
                  "1000 and paper white 200 nits unless fm4_hdr_peak / fm4_hdr_paper_white say "
                  "otherwise). Where the presenter cannot make an HDR10 swap chain it shows the HDR10 "
                  "signal as SDR (washed out); present-<N>-hdr.ppm holds it")
    .debug_only();
FM4_DEV_CVAR_INT32(fm4_debug_display_change_after, 0, "FM4",
                   "Test aid: this many seconds after the renderer starts, and again as long "
                   "after that, the window is told a display changed (its handler for an SDL "
                   "display event, as when Windows HDR is switched or a monitor is added): on "
                   "Vulkan the presenter asks its surface again whether it offers HDR10 (logged). "
                   "0 = off")
    .range(0, 600)
    .debug_only();

namespace fm4::gpu {

namespace {

// Presenting through the SDK's Vulkan presenter, and what its surface offers: -1 not known yet (no
// swap chain made), 0 no HDR10, 1 HDR10.
std::atomic<bool> g_presenter_vulkan{false};
std::atomic<int> g_surface_hdr10{-1};
// The display query saw Windows HDR or the window's display change (TakeVulkanSurfaceRecheck).
std::atomic<bool> g_surface_recheck{false};

#if defined(_WIN32)
using Microsoft::WRL::ComPtr;

std::mutex g_mutex;
HdrDisplay g_display;  // under g_mutex

std::string Narrow(const wchar_t* text) {
  std::string out;
  for (; text && *text; ++text) out += *text < 128 ? char(*text) : '?';
  return out;
}

HdrDisplay Query() {
  HdrDisplay d;
  d.known = true;
  d.device = fm4::settings::GameDisplayName();
  ComPtr<IDXGIFactory1> factory;
  if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
    ComPtr<IDXGIAdapter1> adapter;
    bool found = false;
    for (UINT a = 0; !found && factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
      ComPtr<IDXGIOutput> output;
      for (UINT o = 0; !found && adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
        DXGI_OUTPUT_DESC desc;
        ComPtr<IDXGIOutput6> output6;
        if (FAILED(output->GetDesc(&desc)) || d.device != desc.DeviceName ||
            FAILED(output.As(&output6))) {
          continue;
        }
        found = true;
        DXGI_OUTPUT_DESC1 desc1;
        if (SUCCEEDED(output6->GetDesc1(&desc1))) {
          d.hdr_on = desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
          d.min_nits = desc1.MinLuminance;
          d.max_nits = desc1.MaxLuminance;
          d.max_full_frame_nits = desc1.MaxFullFrameLuminance;
          d.bits_per_color = desc1.BitsPerColor;
        }
      }
    }
  }
  // Windows' display configuration: the monitor's name, HDR support and the SDR white level.
  UINT32 path_count = 0, mode_count = 0;
  if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS) {
    return d;
  }
  std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
  std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
  if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count,
                         modes.data(), nullptr) != ERROR_SUCCESS) {
    return d;
  }
  for (UINT32 i = 0; i < path_count; ++i) {
    const DISPLAYCONFIG_PATH_INFO& path = paths[i];
    DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
    source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
    source.header.size = sizeof(source);
    source.header.adapterId = path.sourceInfo.adapterId;
    source.header.id = path.sourceInfo.id;
    if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
        d.device != source.viewGdiDeviceName) {
      continue;
    }
    DISPLAYCONFIG_TARGET_DEVICE_NAME target = {};
    target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    target.header.size = sizeof(target);
    target.header.adapterId = path.targetInfo.adapterId;
    target.header.id = path.targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS) {
      d.monitor = Narrow(target.monitorFriendlyDeviceName);
    }
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO color = {};
    color.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
    color.header.size = sizeof(color);
    color.header.adapterId = path.targetInfo.adapterId;
    color.header.id = path.targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&color.header) == ERROR_SUCCESS) {
      d.hdr_supported = color.advancedColorSupported;
    }
    // SDRWhiteLevel: thousandths of 80 nits.
    DISPLAYCONFIG_SDR_WHITE_LEVEL white = {};
    white.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
    white.header.size = sizeof(white);
    white.header.adapterId = path.targetInfo.adapterId;
    white.header.id = path.targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS && white.SDRWhiteLevel) {
      d.sdr_white_nits = float(white.SDRWhiteLevel) / 1000.0f * 80.0f;
    }
    break;
  }
  return d;
}

bool SameDisplay(const HdrDisplay& a, const HdrDisplay& b) {
  return a.hdr_on == b.hdr_on && a.hdr_supported == b.hdr_supported && a.device == b.device &&
         std::abs(a.max_nits - b.max_nits) < 1.0f &&
         std::abs(a.sdr_white_nits - b.sdr_white_nits) < 1.0f;
}

void Log(const HdrDisplay& d) {
  REXLOG_INFO("[hdr] display {} ({}): Windows HDR {}{}; it reports {:.4f} - {:.0f} nits, {:.0f} "
              "full-frame, {} bits a channel; SDR content brightness {}",
              Narrow(d.device.c_str()), d.monitor.empty() ? std::string("unnamed") : d.monitor,
              d.hdr_on ? "on (BT.2020 PQ)" : "off",
              d.hdr_on ? "" : (d.hdr_supported ? " (the display can do HDR)" : " (no HDR display)"),
              d.min_nits, d.max_nits, d.max_full_frame_nits, d.bits_per_color,
              d.sdr_white_nits > 0.0f ? fmt::format("{:.0f} nits", d.sdr_white_nits)
                                      : std::string("unknown"));
}
#endif

// The presenter can show an HDR10 picture: Direct3D 12's switches its swap chain by itself; Vulkan's
// only where its surface offers HDR10.
bool PresenterTakesHdr10() {
  return !g_presenter_vulkan.load(std::memory_order_relaxed) ||
         g_surface_hdr10.load(std::memory_order_relaxed) == 1;
}

}  // namespace

HdrDisplay CurrentHdrDisplay() {
#if defined(_WIN32)
  std::lock_guard lock(g_mutex);
  return g_display;
#else
  // Linux: what the Vulkan surface offers (no display query of its own: XWayland and X11 report no
  // HDR, gamescope offers HDR10 to the surface while its output is HDR). No luminance is reported, so
  // AUTO is 1000 nits peak (a Steam Deck OLED's HDR peak) and 200 nits paper white.
  HdrDisplay d;
  const int surface = g_surface_hdr10.load(std::memory_order_relaxed);
  d.known = surface >= 0;
  d.hdr_on = d.hdr_supported = surface == 1;
  return d;
#endif
}

void StartHdrDisplay() {
  // The test aid: the window's handler for an SDL display event, on its UI thread (FM4ever's own
  // SDL is not the one the SDK's window runs on, so the event itself cannot be posted from here).
  if (const int32_t after = REXCVAR_GET(fm4_debug_display_change_after); after > 0) {
    std::thread([after] {
      for (int i = 0; i < 2; ++i) {
        std::this_thread::sleep_for(std::chrono::seconds(after));
        rex::Runtime* runtime = REX_KERNEL_STATE() ? REX_KERNEL_STATE()->emulator() : nullptr;
        rex::ui::Window* window = runtime ? runtime->display_window() : nullptr;
        if (!window) continue;
        window->app_context().CallInUIThread([] {
          rex::Runtime* runtime = REX_KERNEL_STATE() ? REX_KERNEL_STATE()->emulator() : nullptr;
          // The SDK's windows are SDL windows on every platform.
          auto* window = static_cast<rex::ui::WindowSDL*>(runtime ? runtime->display_window() : nullptr);
          if (!window) return;
          REXLOG_INFO("[hdr] test aid: the window is told a display changed");
          window->HandleDisplayChange();
        });
      }
    }).detach();
  }
#if defined(_WIN32)
  const HdrDisplay first = Query();
  {
    std::lock_guard lock(g_mutex);
    g_display = first;
  }
  Log(first);
  std::thread([] {
    for (;;) {
      std::this_thread::sleep_for(std::chrono::seconds(2));
      const HdrDisplay now = Query();
      bool changed, hdr_or_display_changed;
      {
        std::lock_guard lock(g_mutex);
        changed = !SameDisplay(now, g_display);
        hdr_or_display_changed = now.hdr_on != g_display.hdr_on || now.device != g_display.device;
        g_display = now;
      }
      if (changed) Log(now);
      // Vulkan: the surface's HDR10 answer is found again (the window's own display-change events
      // ask for that too; this catches a Windows HDR switch the driver showed Vulkan only later).
      if (hdr_or_display_changed && g_presenter_vulkan.load(std::memory_order_relaxed)) {
        g_surface_recheck.store(true, std::memory_order_relaxed);
      }
    }
  }).detach();
#endif
}

void SetHdrPresenterVulkan(bool vulkan) {
  g_presenter_vulkan.store(vulkan, std::memory_order_relaxed);
  if (vulkan) {
    REXLOG_INFO("[hdr] presenting through Vulkan: HDR10 output where its surface offers an HDR10 swap "
                "chain (BT.2020 PQ)");
  }
}

bool HdrPresenterVulkan() { return g_presenter_vulkan.load(std::memory_order_relaxed); }

bool TakeVulkanSurfaceRecheck() {
  return g_surface_recheck.load(std::memory_order_relaxed) &&
         g_surface_recheck.exchange(false, std::memory_order_relaxed);
}

void NoteVulkanSurfaceHdr10(int offered) {
  if (g_surface_hdr10.exchange(offered, std::memory_order_relaxed) == offered || offered < 0) return;
#if defined(_WIN32)
  const char* why = " (Windows HDR is off for this display, or its driver does not offer HDR10 to Vulkan)";
#else
  const char* why = " (on a Steam Deck OLED: Game Mode with HDR on in the display settings)";
#endif
  REXLOG_INFO("[hdr] the Vulkan surface {} an HDR10 swap chain (BT.2020 PQ){}",
              offered ? "offers" : "does not offer", offered ? "" : why);
}

// The test switch shows HDR10 on any presenter (washed out where the swap chain stays SDR).
bool HdrAvailable() {
  return REXCVAR_GET(fm4_debug_hdr_force) || (CurrentHdrDisplay().hdr_on && PresenterTakesHdr10());
}

namespace {

// The display as HDR output sees it: the test switch makes one without HDR an HDR display of 1000
// nits with an SDR content brightness of 200.
HdrDisplay EffectiveDisplay() {
  HdrDisplay d = CurrentHdrDisplay();
  if (REXCVAR_GET(fm4_debug_hdr_force) && !d.hdr_on) {
    d.hdr_on = true;
    d.max_nits = 1000.0f;
    d.sdr_white_nits = 200.0f;
  }
  return d;
}

float AutoPeak(const HdrDisplay& d) {
  return d.max_nits >= 300.0f && d.max_nits <= 10000.0f ? d.max_nits : 1000.0f;
}

float AutoPaperWhite(const HdrDisplay& d) {
  return d.sdr_white_nits > 0.0f ? d.sdr_white_nits : 200.0f;
}

}  // namespace

float HdrAutoPeakNits() { return AutoPeak(EffectiveDisplay()); }
float HdrAutoPaperWhiteNits() { return AutoPaperWhite(EffectiveDisplay()); }

renderer::exec::HdrOutput HdrOutputNow() {
  const HdrDisplay d = EffectiveDisplay();
  renderer::exec::HdrOutput out;
  out.enabled = REXCVAR_GET(fm4_hdr) && d.hdr_on &&
                (REXCVAR_GET(fm4_debug_hdr_force) || PresenterTakesHdr10());
  const int32_t paper_white = REXCVAR_GET(fm4_hdr_paper_white);
  out.paper_white_nits = paper_white > 0 ? float(paper_white) : AutoPaperWhite(d);
  const int32_t peak = REXCVAR_GET(fm4_hdr_peak);
  out.peak_nits = peak > 0 ? float(peak) : AutoPeak(d);
  // Highlights never below SDR white.
  out.peak_nits = std::max(out.peak_nits, out.paper_white_nits);
  return out;
}

}  // namespace fm4::gpu
