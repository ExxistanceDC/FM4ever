// The Linux build's answers for what it leaves out (fm4\CMakeLists.txt): what the native
// renderer does only on Windows (the CPU read trace, the VRR readout) and the Windows-only developer tools. Each
// answers "nothing there", so its callers take their no-VRR paths.
#if defined(_WIN32)
#error "linux_stubs.cpp is for the Linux build only"
#endif

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <system_error>
#include <vector>

#include <fm4setup/install_layout.h>
#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>

#include "gpu/cpu_read_trace.h"
#if FM4EVER_DEV_TOOLS
#include "game/state_dump.h"
#include "gpu/thread_profiler.h"
#endif
#include "gpu/vrr_status.h"

// The settings the left-out files (and the SDK's D3D12 presenter) define and others read: the same names and
// defaults as on Windows, so fm4.toml and fm4.user.toml keep their values.
REXCVAR_DEFINE_BOOL(d3d12_present_vsync, true, "UI/D3D12",
                    "PC DISPLAY > VSYNC: ON shows each frame from the display's next refresh, OFF at once (the "
                    "Vulkan presenter reads it by this name)");
// HDR (fm4_hdr, fm4_hdr_peak, fm4_hdr_paper_white) is gpu\hdr_display.cpp's in this build too.

namespace fm4::gpu {

VrrState CurrentVrrState() { return VrrState::kUnknown; }

// gpu\cpu_read_trace.cpp (the Windows exception handler): no trace.
CpuReadTrace* CpuReadTrace::Install(rex::memory::Memory*) {
  REXLOG_WARN("fm4: fm4_renderer_trace_cpu_reads is not in the Linux build");
  return nullptr;
}
void CpuReadTrace::OnWriteback(uint32_t, uint32_t, uint64_t, bool) {}
void CpuReadTrace::OnSwap(uint64_t) {}

#if FM4EVER_DEV_TOOLS
// gpu\thread_profiler.cpp (Windows' DbgHelp): no stack samples.
void StartStackDump(std::string, double, std::vector<std::pair<uint32_t, std::string>>) {}
void StartProcessProfile(double) { REXLOG_WARN("fm4: the thread profile is not in the Linux build"); }
void FinishReportsAtClose() {}
std::string CodeName(uint64_t address) { return fmt::format("0x{:X}", address); }
std::string CodeModuleOffset(uint64_t address) { return fmt::format("0x{:X}", address); }
std::string ThreadName(uint32_t) { return {}; }
struct ThreadProfiler::State {};
ThreadProfiler::ThreadProfiler(uint64_t, double, std::string) {
  REXLOG_WARN("fm4: fm4_profile_gpu_thread_frame is not in the Linux build");
}
ThreadProfiler::~ThreadProfiler() = default;
void ThreadProfiler::OnSwap(const rex::system::GpuSwapInfo&) {}
#endif

}  // namespace fm4::gpu

#if FM4EVER_DEV_TOOLS
// game\state_dump.cpp (FM4_DEBUG_STATE_DUMP) is built on Windows only.
namespace fm4::state_dump {
void OnIteration(const uint8_t*) {}
}  // namespace fm4::state_dump
#endif
