// Shadow capture: records every executed frame into the native renderer's FramePacket IR while the
// Xenos plugin renders (observe only). Settings: fm4_renderer_capture, fm4_renderer_report_frames,
// fm4_renderer_dump_frame.
#pragma once

#include <cstdint>

namespace rex::memory {
class Memory;
}
namespace rex::system {
class IGraphicsSystem;
}
namespace rex::ui {
class Window;
}

namespace fm4::gpu {

// Registers with the graphics system the frame timing (gpu\frame_timing.h), the native renderer
// (fm4_renderer_shadow / fm4_renderer_present) and the frame recorder if fm4_renderer_capture is
// on; `memory` lets them version the guest memory draws read, `window` takes the capture keys
// that are not plain key binds (Shift+F10). UI thread.
void InstallShadowCapture(rex::system::IGraphicsSystem* graphics, rex::memory::Memory* memory,
                          rex::ui::Window* window);

// The internal resolution in effect, as a multiple of 1280x720's pixels (the scale across times the
// scale down): the one last handed to the native renderer (INTERNAL RESOLUTION, or the display's
// with an upscaler), else the settings'. Any thread.
uint32_t InternalResolutionArea();
// The pixels the frame is drawn at (width times height, a rational scale's exact size). Any thread.
int64_t InternalResolutionPixels();

// Whether the native renderer started and draws what is shown (fm4_renderer_present), rather than the
// SDK's emulated GPU: for the log's start-up summary (app\startup_summary.h). Any thread.
bool NativeRendererPresenting();

// Every resolve written back into guest memory exactly while on, as readback_resolve = full, for
// both the native renderer and the SDK's emulated GPU; off gives the settings' way back. For the
// BigShot capture (game\bigshot.cpp). Any thread.
void ExactWritebacks(bool on);

// The pipeline precompile's keys the settings draw that are not built yet, as of the native
// renderer's last swap, and that swap's count: a race's hand-over waits on its loading
// screen until none are left (game\loop_rate.cpp). {0, 0} while the native renderer does not present.
// Any thread.
struct PendingPipelines {
  uint32_t keys = 0;
  uint32_t swap = 0;
};
PendingPipelines PipelinesPending();
// While on, the precompile workers run at normal priority (the hand-over's hold). Any thread.
void HoldForPipelines(bool on);

// The native renderer's pipeline caches on disk brought up to date (Vulkan's compiled pipelines),
// waiting until written: at the window's close, before the quick exit. Any thread.
void SavePipelineCaches();

// DLSS on the native renderer's Vulkan backend: the player's DLSS folder told to the
// renderer, and NGX's instance and device extensions handed to the SDK's Vulkan backend, which enables
// them when it makes the device the renderer shares. Before the GPU backend starts (OnPreSetup), with
// the config loaded. Nothing in a build without the Vulkan backend.
void PrepareVulkanDlss();

#if FM4EVER_DEV_TOOLS
// Test aids (development build): write the next frame as F10 does (needs fm4_renderer_capture and
// fm4_renderer_dump_on_f10); record a frame sequence as Shift+F10 does (needs fm4_renderer_capture
// and fm4_renderer_sequence_on_key). Any thread.
void RequestFrameDump();
void RequestFrameSequence();
#endif

}  // namespace fm4::gpu
