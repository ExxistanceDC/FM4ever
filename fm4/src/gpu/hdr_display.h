// HDR output: the display the game shows on, as HDR output needs
// it, and the HDR settings (PC DISPLAY > HDR; fm4_hdr, fm4_hdr_paper_white, fm4_hdr_peak).
#pragma once

#include <cstdint>
#include <string>

namespace renderer::exec {
struct HdrOutput;
}

namespace fm4::gpu {

struct HdrDisplay {
  bool known = false;  // queried at least once
  // Windows HDR ("Use HDR" in Display settings) is on for this display: its DXGI output's colour
  // space is BT.2020 PQ. Only then can the game show HDR. On Linux: the Vulkan surface offers an
  // HDR10 swap chain (hdr_supported the same; no luminance reported).
  bool hdr_on = false;
  // The display can do HDR at all (Windows' advanced colour), on or not.
  bool hdr_supported = false;
  // What the display reports (EDID; DXGI_OUTPUT_DESC1), in nits.
  float min_nits = 0.0f, max_nits = 0.0f, max_full_frame_nits = 0.0f;
  uint32_t bits_per_color = 0;
  // Windows' SDR content brightness for this display (the level SDR white is shown at with HDR
  // on), in nits; 0 = unknown.
  float sdr_white_nits = 0.0f;
  std::wstring device;  // \\.\DISPLAYn
  std::string monitor;  // its name
};

// The last query of the display the game window is on (any thread). Queried at StartHdrDisplay and
// then every 2 seconds by a thread of its own, which logs every change ([hdr]).
HdrDisplay CurrentHdrDisplay();
void StartHdrDisplay();

// The native renderer presents through the SDK's Vulkan presenter (gpu\shadow_capture.cpp, as it
// starts; always on Linux). That presenter switches its swap chain to HDR10 (SDK patch 0131)
// only where its surface offers HDR10 - else an HDR10 signal would be shown as SDR, washed out -
// so there HDR also needs the surface's answer, which the renderer's thread passes on from the
// presenter at each frame (NoteVulkanSurfaceHdr10: -1 not known yet, 0 no, 1 yes; logged when it
// changes). The Direct3D 12 presenter switches its swap chain to HDR10 and back by itself.
//
// The surface's answer is found when a swap chain is made, and again when the window moves to
// another display or the displays change (the SDK's window events, Presenter::
// RequestSurfaceHdr10Recheck; nothing per frame). On Windows the display query below also asks for
// that when it sees Windows HDR or the window's display change (TakeVulkanSurfaceRecheck, taken by
// the renderer's thread, which passes it on to the presenter).
void SetHdrPresenterVulkan(bool vulkan);
bool HdrPresenterVulkan();
void NoteVulkanSurfaceHdr10(int offered);
bool TakeVulkanSurfaceRecheck();

// Whether PC DISPLAY > HDR can be on (an HDR display with HDR on: Windows HDR, presented by Direct3D
// 12 or by Vulkan where its surface offers HDR10; on Linux the surface's answer alone), and what the
// renderer draws the next frame with: fm4_hdr on such a display, at fm4_hdr_paper_white (0: Windows'
// SDR content brightness, 200 where none is reported) and fm4_hdr_peak (0: the display's own, 1000
// where none is reported) - any thread.
bool HdrAvailable();
renderer::exec::HdrOutput HdrOutputNow();

// What the settings' AUTO (0) means on this display now, in nits (PC DISPLAY's PEAK BRIGHTNESS and
// HDR BRIGHTNESS show it): the peak it reports (1000 if it reports none, or a value outside
// 300-10000), and Windows' SDR content brightness for it (200 if unknown). With
// fm4_debug_hdr_force on a display without Windows HDR: 1000 and 200.
float HdrAutoPeakNits();
float HdrAutoPaperWhiteNits();

}  // namespace fm4::gpu
