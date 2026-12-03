// The program folder's bin\ (fm4setup::BinFolder): the DLLs and data files FM4ever.exe needs no place beside it for
// (the game code, the GPU plugin, FSR's and Streamline's DLLs, the pipeline key list). Beside the exe stay only what
// Windows loads with it (rexruntime.dll and the VC++ runtime).
#pragma once

#include <memory>
#include <string_view>

namespace rex::system {
class IGraphicsSystem;
}

namespace fm4::bin_folder {

// From here on, a DLL loaded by name (the delay-loaded fm4_game.dll, the facade DLLs the runtime loads, the DLLs
// FSR's loader loads) comes from bin\ or System32, never the exe's own folder: a copy an older, flat layout left
// there can't load ahead of bin\'s. Already-loaded DLLs (rexruntime.dll, the VC++ runtime) still satisfy any DLL
// that imports them. Without a bin\ folder the search is Windows' own, as before. Win32 only and safe to call more
// than once: the first delay-load (a static initialiser, before main()) and Fm4App::Create call it.
void Use();

// For the log, once there is one: where the DLLs come from, and the file fm4_game.dll was loaded from.
void LogWhere();

// rexgpu-<name>.dll from bin\ (else the one beside the exe), as the SDK's LoadGpuPlugin does from the exe's folder;
// null when neither is there (the SDK's own loader then reports it). One that is there and won't load stops the game
// with the SDK's message rather than fall back to another copy. Between the DLL's load and its factory the start-up
// graphics check runs (app\gpu_check.h): its answer is the backend the factory makes. Fm4App::OnPreSetup.
std::unique_ptr<rex::system::IGraphicsSystem> LoadGpuPlugin(std::string_view name);

}  // namespace fm4::bin_folder
