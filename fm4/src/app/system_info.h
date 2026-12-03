// The PC in plain words, for the log's start-up summary (app\startup_summary.h) and the benchmark's
// saved results (app\benchmark_report.h): the system, the CPU, the memory and a graphics adapter.
// Nothing here names the player or their folders: no user or PC name, no path, no serial number.
#pragma once

#include <cstdint>
#include <string>

namespace fm4::system_info {

// "Windows 11 Pro 24H2 (build 26100.4061)"; under Wine (Proton) also its version and the system it
// runs on: "Wine 9.0 (proton-9.0-4) on Linux 6.5.0-valve22, reporting Windows 10 Pro (build 19045)".
// The Linux build: the distribution and the kernel, "SteamOS; kernel 6.5.0-valve22" (and the model on
// a Steam Deck).
std::string Os();

// "AMD Ryzen 9 7950X3D 16-Core Processor (16 cores, 32 threads)".
std::string Cpu();

// "32 GB".
std::string Ram();

#if defined(_WIN32)
// A DXGI adapter: its name, dedicated video memory and driver.
struct Adapter {
  bool found = false;
  std::string name;
  double video_memory_gb = 0;
  // The driver's Windows version (a.b.c.d), and NVIDIA's own number after it where it is NVIDIA's
  // ("32.0.15.9621 (NVIDIA 596.21)"); empty if unknown.
  std::string driver;
};
// The hardware adapter with the most dedicated video memory (the native renderer's own choice).
Adapter AdapterWithMostMemory();
// The adapter with this LUID (a device's GetAdapterLuid: the one it runs on).
Adapter AdapterByLuid(uint32_t luid_low, int32_t luid_high);
#endif

}  // namespace fm4::system_info
