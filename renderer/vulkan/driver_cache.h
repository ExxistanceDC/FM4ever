// DriverCache: the driver's compiled pipelines (VkPipelineCache) kept on disk beside the pipeline
// store, so a session builds the pipelines an earlier one compiled in seconds, as the
// Direct3D 12 backend does through the driver's own shader cache. On Windows NVIDIA's Vulkan cache
// (%LOCALAPPDATA%\NVIDIA\GLCache) stops growing at its 1 GB limit, and the game's pipelines do not fit
// in it: without a cache of its own every session compiled the whole precompile list again, on the
// workers, through the race. On Linux it sits on top of Mesa's and NVIDIA's disk caches.
//
// One VkPipelineCache per group, each with a file of its own in the store's folder:
//   group 0          vkpipelines.fm4vkpc        the renderer's own pipelines (passes, copies, ...)
//   group (1<<8)|1   vkpipelines-1x1.fm4vkpc    the game's pipelines, every raster (exec\pipelines.cpp:
//                    one group since format 2, - their shaders no longer differ by raster;
//                    format 1 had a file per raster, deleted at open like any file of another format)
// A file: header "FM4VKPC\0", u32 format, u32 group, u32 vendor ID, u32 device ID, u32 driver
// version, u8[16] the device's pipeline cache UUID, u64 data bytes, u64 XXH3 of the data; then the
// data vkGetPipelineCacheData gave. A file of another device, driver or format, a short one or one
// whose data fails its hash is not used; a file of another device, driver or format is deleted at
// open (a driver update rebuilds it once, no old ones pile up).
// A group's file is read when its first pipeline is made. Saving writes <file>.tmp and renames it over
// the file, and only when the data grew; groups not used this session are left as they are. When the
// files together pass kBudget, the raster files used longest ago (by their time stamp: a file read or
// written is touched) are deleted until they fit.
//
// Thread-safe: pipelines are made with the caches from any thread (Vulkan synchronises a pipeline
// cache internally); saves run on a thread of their own (Save(false)) or the caller's.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "vulkan/vk.h"

namespace renderer::vulkan {

class DriverCache {
 public:
  DriverCache() = default;
  ~DriverCache();  // waits for a save in flight; Close() before the device goes
  DriverCache(const DriverCache&) = delete;
  DriverCache& operator=(const DriverCache&) = delete;

  // Where the files are and the device they are for; deletes the files of another device, driver or
  // format. Returns a line for the log.
  std::string Open(VkDevice device, VkPhysicalDevice physical, const std::filesystem::path& directory);
  bool open() const { return device_ != VK_NULL_HANDLE; }

  // The cache of `group` (read from its file on first use); VK_NULL_HANDLE when not open.
  VkPipelineCache For(uint32_t group);

  // Writes the groups whose data grew since they were read or last written. `wait`: on the
  // caller's thread, after any save in flight; else on a thread of its own (a save already running
  // runs once more after it).
  void Save(bool wait);
  // Saves what is pending (waiting), then destroys the caches. Before vkDestroyDevice.
  void Close();

  static constexpr uint32_t kFormat = 2;
  // The files together (all groups, all rasters) are kept under this.
  static constexpr uint64_t kBudget = 1024ull << 20;

 private:
  struct Group {
    std::mutex load_mutex;  // the file read once, by the first caller (others of this group wait)
    bool loaded = false;
    std::atomic<VkPipelineCache> cache{VK_NULL_HANDLE};
    std::filesystem::path path;
    uint64_t saved_bytes = 0;  // the data's size when read or last written
  };
  std::filesystem::path PathOf(uint32_t group) const;
  void Load(uint32_t id, Group& g);
  void SaveNow();
  void Trim();

  VkDevice device_ = VK_NULL_HANDLE;
  std::filesystem::path directory_;
  uint32_t vendor_ = 0, device_id_ = 0, driver_ = 0;
  uint8_t uuid_[VK_UUID_SIZE] = {};
  std::mutex mutex_;  // groups_
  std::map<uint32_t, std::unique_ptr<Group>> groups_;
  std::mutex save_mutex_;  // one save at a time
  std::mutex thread_mutex_;
  std::thread saver_;
  std::atomic<bool> saving_{false}, again_{false};
};

}  // namespace renderer::vulkan
