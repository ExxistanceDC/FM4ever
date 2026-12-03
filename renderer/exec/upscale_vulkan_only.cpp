// The upscaler entry points without Direct3D 12 (exec\upscale.h; the Linux build):
// FSR and DLSS are the Vulkan backend's (vulkan\upscale_fsr.cpp,
// vulkan\upscale_dlss.cpp) where they are built in. On Windows d3d12\upscale_fsr.cpp
// and upscale_dlss.cpp hand Vulkan devices to the same backends.
#include "exec/upscale.h"

#include <climits>
#include <condition_variable>
#include <mutex>
#include <string>

#include <unistd.h>

#include <fm4setup/dlss.h>

namespace renderer::exec {

namespace {

std::mutex g_dlss_mutex;
bool g_location_set = false;
DlssLocation g_location;
// A DlssAvailability about to run on another thread (DlssProbePending): CreateDlssBackend waits.
bool g_probe_pending = false;
std::condition_variable g_probe_done;

std::filesystem::path ExeFolder() {
  char path[PATH_MAX];
  const ssize_t n = readlink("/proc/self/exe", path, sizeof(path));
  if (n <= 0) return {};
  return std::filesystem::path(std::string(path, size_t(n))).parent_path();
}

}  // namespace

std::vector<FsrVersion> FsrVersions(gfx::Device& device) { return VulkanFsrVersions(device); }

std::unique_ptr<UpscaleBackend> CreateFsrBackend(gfx::Device& device, uint64_t version, std::string* why) {
  return CreateVulkanFsrBackend(device, version, why);
}

void SetDlssLocation(const std::filesystem::path& folder, const std::filesystem::path& ngx_logs,
                     bool exe_fallback) {
  std::lock_guard lock(g_dlss_mutex);
  g_location = {folder, ngx_logs, exe_fallback};
  g_location_set = true;
}

DlssLocation CurrentDlssLocation() {
  {
    std::lock_guard lock(g_dlss_mutex);
    if (g_location_set) return g_location;
  }
  // No older builds put a DLSS library beside the Linux program: no fallback there.
  const std::filesystem::path exe = ExeFolder();
  return {fm4setup::DlssFolder(exe), exe / "logs", false};
}

void DlssProbePending() {
  std::lock_guard lock(g_dlss_mutex);
  g_probe_pending = true;
}

DlssInfo DlssAvailability(gfx::Device& device) {
  DlssInfo info = VulkanDlssAvailability(device);
  {
    std::lock_guard lock(g_dlss_mutex);
    g_probe_pending = false;
  }
  g_probe_done.notify_all();
  return info;
}

std::unique_ptr<UpscaleBackend> CreateDlssBackend(gfx::Device& device, std::string* why) {
  {
    std::unique_lock lock(g_dlss_mutex);
    g_probe_done.wait(lock, [] { return !g_probe_pending; });
  }
  return CreateVulkanDlssBackend(device, why);
}

}  // namespace renderer::exec
