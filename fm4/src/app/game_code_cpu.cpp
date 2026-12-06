#include "app/game_code_cpu.h"

#include <cstdint>
#include <cstdlib>

#include <fm4setup/cpu_level.h>
#include <fm4setup/gamebuild.h>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace fm4::game_code_cpu {

void CheckBeforeGameCode() {
#if defined(_WIN32)
  // The build's level is in the DLL's header (setup's link: /version:3.0 for x86-64-v3, none for v2).
  const HMODULE game = GetModuleHandleW(L"fm4_game.dll");
  if (!game) return;
  const auto* image = reinterpret_cast<const uint8_t*>(game);
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) return;
  if (nt->OptionalHeader.MajorImageVersion < fm4setup::kGameDllV3ImageVersion) return;
  if (fm4setup::HostCpuLevel() == fm4setup::CpuLevel::kV3) return;
  MessageBoxW(nullptr,
              L"FM4ever was set up on a PC with a newer processor, and its game code can't run on this one.\n\n"
              L"Open FM4ever-Setup.exe next to the game and install again: it recompiles the game code for this PC "
              L"(a few minutes).",
              L"FM4ever", MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
  std::exit(1);
#endif
}

}  // namespace fm4::game_code_cpu
