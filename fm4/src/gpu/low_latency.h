// PC GRAPHICS > LOW LATENCY (fm4_low_latency): NVIDIA's low latency mode, on
// either graphics API.
// - Direct3D 12 (Windows): Reflex through NVIDIA Streamline (gpu\streamline.h, gpu\framegen.cpp).
// - Vulkan (GRAPHICS API VULKAN on Windows, and the Linux build): the driver's own
//   VK_NV_low_latency2, through a present hook of the SDK's Vulkan presenter
//   (rex::ui::vulkan::VulkanPresentHook, SDK patch 0161): the swapchain made with the low latency
//   mode while the setting is on, the driver's sleep at the start of each game step's work, and
//   the same latency markers the Direct3D 12 path gives Streamline. Off: the swapchain is the
//   presenter's plain one and nothing of it runs.
// Both move only where in a frame the game thread's work starts, never the loop's rate or the
// guest's timing.
#pragma once

#include <cstdint>

namespace fm4::low_latency {

// Fm4App::OnPreSetup, before the graphics device exists: the Vulkan present hook (it asks for the
// extension when the device is made).
void Install();

// The setting: 0 OFF, 1 ON, 2 ON + BOOST.
int Setting();
// The LOW LATENCY row shows: this GPU and driver run NVIDIA's low latency mode on the graphics API
// in use (known once the first swap chain is made).
bool Offered();

// The game thread at the start of a game step's work (game\loop_rate.cpp): the driver's sleep
// while the mode is on, then the simulation's start marker; and its end.
void SimulationStart(uint32_t step);
void SimulationEnd(uint32_t step);
// The render thread takes a game step's frame from the queue to submit its work (Vulkan: the
// render-submit start marker; the Direct3D 12 path marks the GPU thread's first draw instead,
// gpu\framegen.cpp).
void RenderSubmitStart(uint32_t step);

}  // namespace fm4::low_latency
