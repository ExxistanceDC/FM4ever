// PC GRAPHICS > LOW LATENCY on either graphics API (gpu\low_latency.h).
// Vulkan: VK_NV_low_latency2 as the Vulkan specification's "Lag Control" section and the
// extension's reference pages describe it (chapters/VK_KHR_surface/wsi.adoc, revision 2+ of the
// extension): the swapchain made with VkSwapchainLatencyCreateInfoNV, vkSetLatencySleepModeNV for
// the mode (low latency, boost, a minimum present interval), vkLatencySleepNV and a wait on its
// timeline semaphore once a frame before the game thread's work, vkSetLatencyMarkerNV around the
// frame's stages with the game's own frame ID (the game step, as the Direct3D 12 path gives
// Streamline; not the present's VkPresentIdKHR, which the presenter counts itself), and
// vkGetLatencyTimingsNV for the test aid's report. The sleep and timings calls hold the mutex the
// presenter holds around its acquire and present (they need the swapchain externally
// synchronised; the reference pages give the marker and mode calls alone an exception), and no
// call is made on a swapchain the presenter has retired.
#include "gpu/low_latency.h"

#if defined(_WIN32)
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <type_traits>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/logging.h>

#if FM4_HAS_STREAMLINE
#include "gpu/streamline.h"
#endif
#if FM4_RENDERER_HAS_VULKAN
#include <rex/ui/vulkan/device.h>
#include <rex/ui/vulkan/instance.h>
#include <rex/ui/vulkan/present_hook.h>
#endif
#if FM4_RENDERER_HAS_VULKAN && defined(_WIN32)
#include "app/user_settings.h"
#include "gpu/vrr_status.h"
#endif

REXCVAR_DEFINE_INT32(fm4_low_latency, 0, "FM4",
                     "PC GRAPHICS > LOW LATENCY: NVIDIA's low latency mode on a GeForce "
                     "(Reflex on Direct3D 12, VK_NV_low_latency2 on Vulkan) - 0 OFF, 1 ON, 2 "
                     "ON + BOOST. Frame generation turns it on while it runs in any case")
    .range(0, 2);
#if FM4_RENDERER_HAS_VULKAN
REXCVAR_DEFINE_BOOL(fm4_vulkan_low_latency, true, "FM4",
                    "NVIDIA's VK_NV_low_latency2 on the Vulkan backend's device where the driver "
                    "has it, for LOW LATENCY. false: never enabled")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_BOOL(fm4_debug_low_latency_report, false, "FM4",
                    "Test aid: on Vulkan, the driver's latency report (vkGetLatencyTimingsNV) in "
                    "the log every 5 s; with LOW LATENCY OFF the swapchain is made with the low "
                    "latency mode too, its sleep off, so OFF and ON compare");
#endif
#endif
#if FM4_RENDERER_HAS_VULKAN && defined(_WIN32)
REXCVAR_DECLARE(bool, d3d12_present_vsync);  // PC DISPLAY > VSYNC (SDK presenter)
#endif

namespace fm4::low_latency {

namespace {

#if FM4_RENDERER_HAS_VULKAN

using Clock = std::chrono::steady_clock;

bool ReportWanted() {
#if FM4EVER_DEV_TOOLS
  return REXCVAR_GET(fm4_debug_low_latency_report);
#else
  return false;
#endif
}

#if defined(_WIN32)
// The refresh rate of the display the game is on (Windows' current mode; 0 when unknown), as
// gpu\framegen.cpp reads it.
double DisplayRefresh() {
  DEVMODEW mode{};
  mode.dmSize = sizeof(mode);
  const std::wstring name = fm4::settings::GameDisplayName();
  if (EnumDisplaySettingsW(name.empty() ? nullptr : name.c_str(), ENUM_CURRENT_SETTINGS, &mode) &&
      mode.dmDisplayFrequency > 1) {
    return double(mode.dmDisplayFrequency);
  }
  return 0.0;
}
#endif

class VulkanLatency final : public rex::ui::vulkan::VulkanPresentHook {
 public:
  bool WantsLowLatencyNv() override { return REXCVAR_GET(fm4_vulkan_low_latency); }

  // OFF: the presenter's plain swapchain (made again when the setting changes).
  bool LowLatencySwapchain() override { return Setting() > 0 || ReportWanted(); }

  void SwapchainCreated(const rex::ui::vulkan::VulkanDevice& device, VkSwapchainKHR swapchain,
                        bool low_latency) override {
    if (!device.low_latency_nv()) return;
    std::unique_lock lock(mutex_);
    if (!LoadLocked(device)) return;
    swapchain_ = low_latency ? swapchain : VK_NULL_HANDLE;
    active_.store(swapchain_ != VK_NULL_HANDLE, std::memory_order_release);
    applied_mode_.store(-1, std::memory_order_relaxed);
    applied_limit_us_ = 0;
    last_marked_ = 0;
    if (!logged_) {
      logged_ = true;
      REXLOG_INFO("[latency] NVIDIA's low latency mode (VK_NV_low_latency2) available on Vulkan");
    }
  }

  // (The sleep's semaphore stays for the device's life: a later swapchain uses it again, and the
  // game ends its process without destroying the device.)
  void SwapchainRetiring(VkSwapchainKHR swapchain) override {
    std::unique_lock lock(mutex_);
    if (swapchain == swapchain_) {
      swapchain_ = VK_NULL_HANDLE;
      active_.store(false, std::memory_order_release);
    }
  }

  std::mutex* SwapchainMutex() override { return &swapchain_mutex_; }

  void BeforePresent(const Present& p) override {
    if (!p.low_latency || !available_.load(std::memory_order_acquire)) return;
    const int mode = Setting();
    const uint32_t limit_us = mode > 0 ? GsyncLimitUs() : 0;
    if (mode != applied_mode_.load(std::memory_order_relaxed) || limit_us != applied_limit_us_) {
      std::shared_lock lock(mutex_);
      if (swapchain_ == p.swapchain) {
        VkLatencySleepModeInfoNV info = {VK_STRUCTURE_TYPE_LATENCY_SLEEP_MODE_INFO_NV};
        info.lowLatencyMode = mode > 0;
        info.lowLatencyBoost = mode == 2;
        info.minimumIntervalUs = limit_us;
        const VkResult r = set_sleep_mode_(device_, swapchain_, &info);
        applied_mode_.store(mode, std::memory_order_release);
        applied_limit_us_ = limit_us;
        REXLOG_INFO("[latency] NVIDIA low latency (Vulkan) {}{}{}",
                    mode == 2 ? "on + boost" : mode == 1 ? "on" : "off (markers only)",
                    limit_us ? fmt::format(", frames presented at most {:.1f} a second", 1e6 / limit_us)
                             : "",
                    r == VK_SUCCESS ? "" : fmt::format(" (failed: VkResult {})", int32_t(r)));
      }
    }
    // The frame's present markers: its first present only (a repaint of the same frame, or a UI
    // paint between frames, is the driver's own unmarked frame).
    present_marked_ = 0;
    if (p.new_frame && p.frame_id &&
        (p.frame_id > last_marked_ || last_marked_ - p.frame_id >= 10000)) {
      last_marked_ = p.frame_id;
      present_marked_ = p.frame_id;
      Mark(VK_LATENCY_MARKER_RENDERSUBMIT_END_NV, p.frame_id);
      Mark(VK_LATENCY_MARKER_PRESENT_START_NV, p.frame_id);
    }
  }

  void AfterPresent(const Present& p, VkResult) override {
    if (!p.low_latency) return;
    if (present_marked_) Mark(VK_LATENCY_MARKER_PRESENT_END_NV, present_marked_);
    if (ReportWanted()) Report();
  }

  // The driver's sleep (game thread), then the simulation's start marker.
  void SimulationStart(uint32_t step) {
    if (!step || !active_.load(std::memory_order_acquire)) return;
    VkSemaphore semaphore = VK_NULL_HANDLE;
    uint64_t value = 0;
    {
      std::shared_lock lock(mutex_);
      if (swapchain_ != VK_NULL_HANDLE && semaphore_ != VK_NULL_HANDLE &&
          applied_mode_.load(std::memory_order_acquire) > 0) {
        std::lock_guard calls(swapchain_mutex_);
        value = ++semaphore_value_;
        VkLatencySleepInfoNV info = {VK_STRUCTURE_TYPE_LATENCY_SLEEP_INFO_NV};
        info.signalSemaphore = semaphore_;
        info.value = value;
        if (latency_sleep_(device_, swapchain_, &info) == VK_SUCCESS) semaphore = semaphore_;
      }
    }
    if (semaphore != VK_NULL_HANDLE) {
      VkSemaphoreWaitInfo wait = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
      wait.semaphoreCount = 1;
      wait.pSemaphores = &semaphore;
      wait.pValues = &value;
      wait_semaphores_(device_, &wait, kWaitTimeout);
    }
    Mark(VK_LATENCY_MARKER_SIMULATION_START_NV, step);
  }

  void Mark(VkLatencyMarkerNV marker, uint64_t id) {
    if (!id || !active_.load(std::memory_order_acquire)) return;
    std::shared_lock lock(mutex_);
    if (swapchain_ == VK_NULL_HANDLE) return;
    VkSetLatencyMarkerInfoNV info = {VK_STRUCTURE_TYPE_SET_LATENCY_MARKER_INFO_NV};
    info.presentID = id;
    info.marker = marker;
    set_marker_(device_, swapchain_, &info);
  }

  bool Available() const { return available_.load(std::memory_order_acquire); }

 private:
  // A wait on the sleep's semaphore at most this long (ns): a frame at 10 a second.
  static constexpr uint64_t kWaitTimeout = 100'000'000;

  // The device's functions and the sleep's semaphore (mutex_ held alone).
  bool LoadLocked(const rex::ui::vulkan::VulkanDevice& device) {
    if (device_ != VK_NULL_HANDLE && device_ != device.device()) return false;  // one device
    if (device_ == VK_NULL_HANDLE) {
      const PFN_vkGetDeviceProcAddr gdpa = device.vulkan_instance()->functions().vkGetDeviceProcAddr;
      const VkDevice d = device.device();
      auto load = [&](const char* name, auto& out) {
        out = reinterpret_cast<std::remove_reference_t<decltype(out)>>(gdpa(d, name));
        return out != nullptr;
      };
      const bool loaded = load("vkSetLatencySleepModeNV", set_sleep_mode_) &&
                          load("vkLatencySleepNV", latency_sleep_) &&
                          load("vkSetLatencyMarkerNV", set_marker_) &&
                          load("vkGetLatencyTimingsNV", get_timings_) &&
                          load("vkWaitSemaphores", wait_semaphores_) &&
                          load("vkCreateSemaphore", create_semaphore_);
      if (!loaded) {
        REXLOG_WARN("[latency] VK_NV_low_latency2 is enabled but its functions are missing: not offered");
        return false;
      }
      device_ = d;
    }
    if (semaphore_ == VK_NULL_HANDLE) {
      VkSemaphoreTypeCreateInfo type = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
      type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
      type.initialValue = 0;
      VkSemaphoreCreateInfo info = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
      info.pNext = &type;
      if (create_semaphore_(device_, &info, nullptr, &semaphore_) != VK_SUCCESS) {
        semaphore_ = VK_NULL_HANDLE;
        REXLOG_WARN("[latency] the low latency mode's semaphore could not be made: not offered");
        return false;
      }
      semaphore_value_ = 0;
    }
    available_.store(true, std::memory_order_release);
    return true;
  }

  // G-SYNC with VSYNC ON while the mode is on: the frames presented held under the refresh by the
  // driver's minimum interval - NVIDIA's G-SYNC limit (224 at 240 Hz, 116 at 120 Hz), as the
  // Direct3D 12 path sets Reflex's (gpu\framegen.cpp). The Vulkan presenter's VSYNC ON presents
  // without waiting for the display where the surface has MAILBOX, so the limit keeps the frames
  // where G-SYNC shows each one whole. Windows only (VRR is known there through NVIDIA's driver);
  // elsewhere no limit.
  uint32_t GsyncLimitUs() {
#if defined(_WIN32)
    const Clock::time_point now = Clock::now();
    if (refresh_read_ == Clock::time_point{} || now - refresh_read_ >= std::chrono::seconds(3)) {
      refresh_read_ = now;
      if (const double hz = DisplayRefresh(); hz > 0.0) refresh_hz_ = hz;
    }
    if (!REXCVAR_GET(d3d12_present_vsync) || refresh_hz_ <= 30.0 ||
        fm4::gpu::CurrentVrrState() != fm4::gpu::VrrState::kOn) {
      return 0;
    }
    const double shown = refresh_hz_ - refresh_hz_ * refresh_hz_ / 3600.0;
    return uint32_t(1e6 / shown + 0.5);
#else
    return 0;
#endif
  }

  // fm4_debug_low_latency_report: the driver's report of the frames since the last one, every 5 s:
  // from the simulation's start to its end, from its end to the render thread's start, and from its
  // start to the present's end (the game's latency up to the display's queue), averaged.
  void Report() {
    const Clock::time_point now = Clock::now();
    if (report_at_ == Clock::time_point{}) report_at_ = sample_at_ = now;
    // The driver keeps the last 64 or so frames: read every quarter second, logged every 5 s.
    if (now - sample_at_ < std::chrono::milliseconds(250)) return;
    sample_at_ = now;
    std::vector<VkLatencyTimingsFrameReportNV> frames;
    {
      std::shared_lock lock(mutex_);
      if (swapchain_ == VK_NULL_HANDLE) return;
      std::lock_guard calls(swapchain_mutex_);
      VkGetLatencyMarkerInfoNV info = {VK_STRUCTURE_TYPE_GET_LATENCY_MARKER_INFO_NV};
      get_timings_(device_, swapchain_, &info);
      if (!info.timingCount) return;
      frames.resize(info.timingCount, {VK_STRUCTURE_TYPE_LATENCY_TIMINGS_FRAME_REPORT_NV});
      info.pTimings = frames.data();
      get_timings_(device_, swapchain_, &info);
      frames.resize(std::min<size_t>(info.timingCount, frames.size()));
    }
    // (The report's GPU times are left out: without VkLatencySubmissionPresentIdNV on the
    // submissions the driver gives the GPU thread's work to later presents than its game step's.)
    for (const VkLatencyTimingsFrameReportNV& f : frames) {
      if (f.presentID <= reported_id_) continue;
      if (!f.simStartTimeUs || !f.simEndTimeUs || !f.presentEndTimeUs ||
          f.presentEndTimeUs < f.simStartTimeUs) {
        continue;
      }
      sum_sim_ += double(f.simEndTimeUs - f.simStartTimeUs) / 1000.0;
      if (f.renderSubmitStartTimeUs >= f.simEndTimeUs) {
        sum_queue_ += double(f.renderSubmitStartTimeUs - f.simEndTimeUs) / 1000.0;
      }
      latencies_.push_back(double(f.presentEndTimeUs - f.simStartTimeUs) / 1000.0);
    }
    for (const VkLatencyTimingsFrameReportNV& f : frames) reported_id_ = std::max(reported_id_, f.presentID);
    if (now - report_at_ < std::chrono::seconds(5) || latencies_.empty()) return;
    report_at_ = now;
    const size_t n = latencies_.size();
    double sum = 0;
    for (double l : latencies_) sum += l;
    std::sort(latencies_.begin(), latencies_.end());
    REXLOG_INFO("[latency] report: {} frames, mode {}; simulation {:.2f} ms, then {:.2f} ms to the "
                "render thread; game step start to present end {:.2f} ms (median {:.2f}, 99th "
                "percentile {:.2f})",
                n, applied_mode_.load(std::memory_order_relaxed), sum_sim_ / n, sum_queue_ / n,
                sum / n, latencies_[n / 2], latencies_[std::min(n - 1, n * 99 / 100)]);
    latencies_.clear();
    sum_sim_ = sum_queue_ = 0;
  }

  // mutex_: the swapchain, the semaphore and the device (held alone to change them, shared to use
  // them). swapchain_mutex_: the calls that need the swapchain externally synchronized - the sleep
  // and the timings here, the presenter's acquire and present (VulkanPresentHook::SwapchainMutex).
  std::shared_mutex mutex_;
  std::mutex swapchain_mutex_;
  VkDevice device_ = VK_NULL_HANDLE;
  VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;  // the low latency one in use, or none
  VkSemaphore semaphore_ = VK_NULL_HANDLE;
  uint64_t semaphore_value_ = 0;
  std::atomic<bool> available_{false};  // the device has it (the row shows)
  std::atomic<bool> active_{false};     // a low latency swapchain in use (the setting on)
  std::atomic<int> applied_mode_{-1};
  bool logged_ = false;
  // The presenter's thread.
  uint32_t applied_limit_us_ = 0;
  uint64_t last_marked_ = 0, present_marked_ = 0;
  double refresh_hz_ = 0.0;
  Clock::time_point refresh_read_, report_at_, sample_at_;
  uint64_t reported_id_ = 0;
  std::vector<double> latencies_;  // the report's frames since its last line
  double sum_sim_ = 0, sum_queue_ = 0;
  PFN_vkSetLatencySleepModeNV set_sleep_mode_ = nullptr;
  PFN_vkLatencySleepNV latency_sleep_ = nullptr;
  PFN_vkSetLatencyMarkerNV set_marker_ = nullptr;
  PFN_vkGetLatencyTimingsNV get_timings_ = nullptr;
  PFN_vkWaitSemaphores wait_semaphores_ = nullptr;
  PFN_vkCreateSemaphore create_semaphore_ = nullptr;
};

VulkanLatency g_vulkan;

#endif  // FM4_RENDERER_HAS_VULKAN

}  // namespace

void Install() {
#if FM4_RENDERER_HAS_VULKAN
  rex::ui::vulkan::SetVulkanPresentHook(&g_vulkan);
#endif
}

int Setting() { return std::clamp(REXCVAR_GET(fm4_low_latency), 0, 2); }

bool Offered() {
#if FM4_HAS_STREAMLINE
  if (fm4::streamline::LowLatencyAvailable()) return true;
#endif
#if FM4_RENDERER_HAS_VULKAN
  if (g_vulkan.Available()) return true;
#endif
  return false;
}

void SimulationStart(uint32_t step) {
#if FM4_HAS_STREAMLINE
  if (step) fm4::streamline::SimulationStart(step);
#endif
#if FM4_RENDERER_HAS_VULKAN
  g_vulkan.SimulationStart(step);
#endif
}

void RenderSubmitStart(uint32_t step) {
#if FM4_RENDERER_HAS_VULKAN
  // A step's first execution only: the render thread executes the step it drew last again when no
  // newer one is queued, and the marker's latest time would then be after the frame's present.
  // (A count far below the last one started again.)
  static uint32_t last = 0;  // the render thread's only
  if (step <= last && last - step < 10000) return;
  last = step;
  g_vulkan.Mark(VK_LATENCY_MARKER_RENDERSUBMIT_START_NV, step);
#else
  (void)step;
#endif
}

void SimulationEnd(uint32_t step) {
#if FM4_HAS_STREAMLINE
  if (step) fm4::streamline::SimulationEnd(step);
#endif
#if FM4_RENDERER_HAS_VULKAN
  g_vulkan.Mark(VK_LATENCY_MARKER_SIMULATION_END_NV, step);
#endif
}

}  // namespace fm4::low_latency
