// The start-up graphics check: before the SDK makes its graphics device, ask Direct3D 12 and Vulkan whether this
// graphics card and driver can run FM4ever's renderer (app\gpu_check_rules.h), so a card that can't gets a plain
// message rather than a failure deep in the first pipeline.
//
// - The API GRAPHICS API asks for can run: the start goes ahead as before.
// - It can't and the other can: GRAPHICS API "any" (never changed in PC GRAPHICS) switches with a log line; a choice
//   the player made switches with a message saying so. The saved setting is left as it is.
// - Neither can: the message, then the game closes.
// The adapter, driver, feature level, shader model, binding tier and video memory (Vulkan: API version and what is
// missing) go into the log, also into the start-up summary (app\startup_summary.h).
#pragma once

#include <string>
#include <vector>

namespace fm4::gpu_check {

// Runs the check (once; later calls return the first answer). Returns the backend name the GPU plugin's factory is to
// be made with ("d3d12" or "vulkan"; "any" when no check applies), or does not return: the message, then exit(1).
// Before the plugin's factory runs and with its settings registered (gpu_backend is the plugin's own setting).
std::string Run();

// Lets go of the check's Direct3D 12 device, held so the SDK's device is the same one (no second driver start); once
// the SDK has made its own (Fm4App::OnPostSetup), as a held reference would keep a lost device alive.
void ReleaseProbeDevice();

// The check's lines for the start-up summary ("Direct3D 12 check: ...", "Vulkan check: ...", "Graphics check: ..."),
// empty before Run().
std::vector<std::string> SummaryLines();

// The API the start switched to because GRAPHICS API's can't run here ("" when it did not switch).
std::string SwitchedTo();

}  // namespace fm4::gpu_check
