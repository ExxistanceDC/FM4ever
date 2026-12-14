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

#include <condition_variable>
#include <stop_token>
#include <thread>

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

#include "game/loop_rate.h"
#include "game/stutter_log.h"
#include "gpu/display_pacing.h"
#include "gpu/vrr_status.h"
REXCVAR_DECLARE(bool, d3d12_present_vsync);  // PC DISPLAY > VSYNC (both presenters)
REXCVAR_DECLARE(int32_t, fm4_frame_rate);    // PC DISPLAY > FRAME RATE (gpu\render_rate.cpp)
#endif
#if FM4_RENDERER_HAS_VULKAN && defined(_WIN32)
#include "app/user_settings.h"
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
REXCVAR_DEFINE_INT32(fm4_debug_vulkan_flips_seconds, 0, "FM4",
                     "Test aid: on Vulkan, every N seconds the refreshes each shown present stayed on screen "
                     "(1 / 2 / 3 / 4+, from VK_KHR_present_wait's waits; presents not told apart counted), the "
                     "[flips] line of Direct3D 12 for Vulkan (0 = off)");
REXCVAR_DEFINE_BOOL(fm4_debug_low_latency_report, false, "FM4",
                    "Test aid: on Vulkan, the driver's latency report (vkGetLatencyTimingsNV) in "
                    "the log every 5 s; with LOW LATENCY OFF the swapchain is made with the low "
                    "latency mode too, its sleep off, so OFF and ON compare");
#endif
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

// The display's vblank grid from the shown presents (gpu\display_pacing.h): where the platform has no
// vblank wait of its own (Linux, the Deck; on Windows the development build's fm4_debug_vblank_from_presents), a
// thread waits for each present to be shown (VK_KHR_present_wait) and gives the time to the grid. The swapchain is
// waited on only under a shared lock its retirement takes alone, in waits of at most 20 ms, so the presenter never
// waits long to retire it.
class PresentWaiter {
 public:
  void Attach(VkDevice device, PFN_vkWaitForPresentKHR wait, VkSwapchainKHR swapchain) {
    std::unique_lock lock(chain_mutex_);
    device_ = device;
    wait_ = wait;
    swapchain_ = swapchain;
    generation_.fetch_add(1, std::memory_order_relaxed);
    if (!thread_.joinable()) thread_ = std::jthread([this](std::stop_token stop) { Run(stop); });
  }
  void Retire(VkSwapchainKHR swapchain) {
    std::unique_lock lock(chain_mutex_);
    if (swapchain == swapchain_) swapchain_ = VK_NULL_HANDLE;
  }
  // A present made with this ID (the presenter's thread).
  void Presented(uint64_t id) {
    {
      std::lock_guard lock(queue_mutex_);
      target_ = id;
    }
    wake_.notify_one();
  }

 private:
  void Run(std::stop_token stop) {
    uint64_t waited = 0, generation = 0;
    while (!stop.stop_requested()) {
      uint64_t id = 0;
      {
        std::unique_lock lock(queue_mutex_);
        wake_.wait_for(lock, stop, std::chrono::milliseconds(100), [&] { return target_ > waited; });
        id = target_;
      }
      std::shared_lock lock(chain_mutex_);
      const uint64_t now_generation = generation_.load(std::memory_order_relaxed);
      if (now_generation != generation) {  // a new swapchain: its IDs start again
        generation = now_generation;
        waited = 0;
        continue;
      }
      if (swapchain_ == VK_NULL_HANDLE || !wait_ || id <= waited) continue;
      const VkResult r = wait_(device_, swapchain_, id, 20'000'000);
      if (r == VK_SUCCESS) {
        const int64_t t = fm4::display_pacing::QpcNow();
        fm4::display_pacing::NotePresentShown(t);
#if FM4EVER_DEV_TOOLS
        Count(t, id, waited);
#endif
        waited = id;
      } else if (r != VK_TIMEOUT) {
        waited = id;  // out of date, lost: the next one
      }
    }
  }

#if FM4EVER_DEV_TOOLS
  // fm4_debug_vulkan_flips_seconds: each shown present's refreshes on screen until the next one shown.
  void Count(int64_t t, uint64_t id, uint64_t last_id) {
    const int32_t seconds = REXCVAR_GET(fm4_debug_vulkan_flips_seconds);
    if (seconds <= 0) return;
    using fm4::display_pacing::QpcMs;
    const double hz = fm4::display_pacing::ExactRefresh();
    const double period = hz > 1.0 ? 1000.0 / hz : 0.0;
    if (last_t_ && last_id && period > 0.0) {
      if (id == last_id + 1) {
        const int64_t held = std::llround(QpcMs(t - last_t_) / period);
        ++held_[std::clamp<int64_t>(held, 0, 4)];
      } else {
        ++apart_;
      }
    }
    last_t_ = t;
    if (!window_) window_ = t;
    if (QpcMs(t - window_) >= seconds * 1000.0) {
      REXLOG_INFO("[flips] Vulkan {:.1f} s: shown presents held 1 / 2 / 3 / 4+ refreshes: {} / {} / {} / {} ({} under "
                  "one); {} not told apart (more than one present between two waits); display {:.3f} Hz; the game "
                  "loop {}",
                  QpcMs(t - window_) / 1000.0, held_[1], held_[2], held_[3], held_[4], held_[0], apart_, hz,
                  fm4::game::GameLoopDisplayPaced() ? "paced by the display" : "on the vblank");
      window_ = t;
      for (uint64_t& h : held_) h = 0;
      apart_ = 0;
    }
  }
  int64_t last_t_ = 0, window_ = 0;
  uint64_t held_[5] = {}, apart_ = 0;
#endif

  std::shared_mutex chain_mutex_;  // device_, wait_, swapchain_
  VkDevice device_ = VK_NULL_HANDLE;
  PFN_vkWaitForPresentKHR wait_ = nullptr;
  VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
  std::atomic<uint64_t> generation_{0};
  std::mutex queue_mutex_;
  std::condition_variable_any wake_;
  uint64_t target_ = 0;  // the newest present's ID (queue_mutex_)
  std::jthread thread_;  // last: joined first
};

class VulkanLatency final : public rex::ui::vulkan::VulkanPresentHook {
 public:
  bool WantsLowLatencyNv() override { return REXCVAR_GET(fm4_vulkan_low_latency); }

  // The vblank grid from the shown presents where it comes from them.
  bool WantsPresentWait() override {
#if FM4EVER_DEV_TOOLS
    if (REXCVAR_GET(fm4_debug_vulkan_flips_seconds) > 0) return true;
#endif
    return fm4::display_pacing::GridFromPresents() && fm4::display_pacing::DisplayGridUsed();
  }

  // OFF: the presenter's plain swapchain (made again when the setting changes).
  bool LowLatencySwapchain() override { return Setting() > 0 || ReportWanted(); }

  void SwapchainCreated(const rex::ui::vulkan::VulkanDevice& device, VkSwapchainKHR swapchain,
                        bool low_latency) override {
    if (device.present_wait()) {
      const PFN_vkGetDeviceProcAddr gdpa = device.vulkan_instance()->functions().vkGetDeviceProcAddr;
      const auto wait = reinterpret_cast<PFN_vkWaitForPresentKHR>(gdpa(device.device(), "vkWaitForPresentKHR"));
      if (wait) {
        waiter_.Attach(device.device(), wait, swapchain);
        waits_.store(true, std::memory_order_release);
        if (!wait_logged_) {
          wait_logged_ = true;
          REXLOG_INFO("[present] Vulkan: each present's showing waited for (VK_KHR_present_wait){}",
                      fm4::display_pacing::GridFromPresents() && fm4::display_pacing::DisplayGridUsed()
                          ? ": the display's vblank grid from them"
                          : "");
        }
      }
    } else if (fm4::display_pacing::GridFromPresents() && !wait_logged_) {
      wait_logged_ = true;
      if (!fm4::display_pacing::DisplayGridUsed()) {
        // Under gamescope the shown presents are no refresh grid.
        REXLOG_INFO("[present] Vulkan: no vblank grid here (the display's vblanks are not known; the times presents "
                    "were shown are not used, fm4_present_grid_from_presents): the game loop stays on the Xbox 360's "
                    "vblank and each frame is presented as drawn (VSYNC ON as in 0.7.6)");
      } else {
        REXLOG_INFO("[present] Vulkan: no VK_KHR_present_wait here: no vblank grid, the game loop stays on the "
                    "vblank (VSYNC ON as before)");
      }
    }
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
    waiter_.Retire(swapchain);
    std::unique_lock lock(mutex_);
    if (swapchain == swapchain_) {
      swapchain_ = VK_NULL_HANDLE;
      active_.store(false, std::memory_order_release);
    }
  }

  std::mutex* SwapchainMutex() override { return &swapchain_mutex_; }

  void BeforePresent(const Present& p) override {
    Pace(p);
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

  void AfterPresent(const Present& p, VkResult result) override {
    // The [stutter] line's presents: the hold before the call and the call's time.
    if (!p.ui_drawers && call_qpc_) {
      using fm4::display_pacing::QpcMs;
      fm4::stutter::NotePresent(QpcMs(hold_ticks_), QpcMs(fm4::display_pacing::QpcNow() - call_qpc_));
    }
    if (p.present_id && waits_.load(std::memory_order_acquire) &&
        (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)) {
      waiter_.Presented(p.present_id);
    }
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
  // The display's cadence on Vulkan (gpu\display_pacing.h), every platform. With VSYNC ON the presenter presents
  // with MAILBOX (FIFO where the surface has no MAILBOX), each frame at the next refresh, so 60 on a 120 Hz
  // display was shown 1 refresh and 3 whenever a present landed near a vblank (Vulkan has no sync interval 2),
  // and the guest vblank's 60.000 Hz against a display at 59.94 / 119.98 Hz gained a frame that was replaced
  // (MAILBOX) or waited in the queue (FIFO). With the refresh a whole multiple N of the frame rate the frame now
  // waits for a mid-refresh slot N refreshes after the last (N >= 2: each frame shown N refreshes), and the game
  // loop follows the display's refreshes. FRAME RATE UNLIMITED, VSYNC OFF, VRR and UI paints as before.
  void Pace(const Present& p) {
    fm4::display_pacing::Pacer::Frame f;
    f.ui = p.ui_drawers;
    f.new_frame = p.new_frame;
    if (!p.ui_drawers && REXCVAR_GET(d3d12_present_vsync) && REXCVAR_GET(fm4_frame_rate) >= 0) {
      const double period_ms = fm4::game::GameLoopFramePeriodMs();
      const double frame_hz = period_ms > 0.0 ? 1000.0 / period_ms : 0.0;
      const double refresh = fm4::display_pacing::ExactRefresh();
      f.n = fm4::display_pacing::CadenceInterval(refresh, frame_hz);
      if (f.n != logged_cadence_) {
        logged_cadence_ = f.n;
        REXLOG_INFO("[present] Vulkan: {} (the display {:.3f} Hz, the game's frame rate {:.2f})",
                    f.n >= 2   ? fmt::format("each frame held for {} refreshes", f.n)
                    : f.n == 1 ? std::string("one refresh a frame")
                               : std::string("the refresh is no whole multiple of the frame rate"),
                    refresh, frame_hz);
      }
    }
    f.vrr = f.n && fm4::gpu::CurrentVrrState() == fm4::gpu::VrrState::kOn;
    hold_ticks_ = pacer_.Before(f).hold;
    call_qpc_ = fm4::display_pacing::QpcNow();
  }
  int64_t hold_ticks_ = 0, call_qpc_ = 0;  // this present's hold and the QPC before its call

  fm4::display_pacing::Pacer pacer_{"Vulkan"};  // the presenter's thread
  uint32_t logged_cadence_ = 0xFFFFFFFFu;
  PresentWaiter waiter_;
  std::atomic<bool> waits_{false};  // the device waits for shown presents
  bool wait_logged_ = false;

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
