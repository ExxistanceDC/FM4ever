// Frame generation in races and replays and the
// latency setting: PC GRAPHICS > FRAME GENERATION (fm4_frame_generation) - NVIDIA DLSS
// frame generation through Streamline (gpu\streamline.h) while UPSCALING is NVIDIA DLSS, AMD FSR
// frame generation (gpu\framegen_fsr.h) while it is AMD FSR - and LOW LATENCY (fm4_low_latency:
// Reflex). A present hook of the SDK's presenter (rex::ui::d3d12::D3D12PresentHook) makes the swap
// chain through Streamline's or AMD's proxy, gives it each frame's inputs (the native renderer's,
// renderer\exec\framegen.h) and the latency markers, and turns generation on in races and replays
// only. Off by default: the Xbox 360's frames, nothing of it made.
#pragma once

#include <cstdint>
#include <string>

namespace renderer::exec {
struct FrameGenInputs;
}
namespace rex::system {
class IGraphicsSystem;
}

namespace fm4::framegen {

// Fm4App::OnPreSetup: Streamline started (gpu\streamline.h) and the presenter's hook set, before the
// graphics system exists.
void Install();
// The latency markers' observer of the GPU thread (the render-submit start at a frame's first draw).
void InstallMarkers(rex::system::IGraphicsSystem* graphics);

// The native renderer's DLSS availability: frame generation follows DLSS upscaling.
void SetDlssAvailable(bool available);

// Whether race and replay frames should carry frame generation's inputs (the renderer, at each
// swap): DLSS frame generation is on the swap chain and the setting is on.
bool InputsWanted();
// A race or replay frame's inputs (GPU thread, at its swap, before its present).
void SetInputs(const renderer::exec::FrameGenInputs& inputs, uint64_t frame_id);

// What the settings page shows. FRAME GENERATION with this upscaler (NVIDIA's with DLSS, AMD's
// with FSR): offered (ON can be chosen) - else `why`, a reason for the player; LOW LATENCY: a
// GeForce with Reflex (the row is hidden elsewhere).
enum class Upscaler { kFsr, kDlss };
bool FrameGenerationOffered(Upscaler upscaler, std::string* why);
bool LowLatencyOffered();
// FRAME GENERATION is ON but could not start on this PC (its swap chain could not be made): the
// game runs without it until the setting or the upscaler changes. Any thread.
bool StartFailed();

// The frames shown a second while frame generation runs (the performance overlay): 0 while it does
// not. Any thread.
double ShownFrameRate();
// The images sent to the display so far (each present, and each generated frame after it) and the
// generated ones among them: the benchmark's window takes the difference. Any thread.
void ImageCounts(uint64_t* images, uint64_t* generated);
}  // namespace fm4::framegen
