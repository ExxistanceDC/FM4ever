#include "vulkan/driver_cache.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

#include <fmt/format.h>
#include <xxhash.h>

#include <rex/logging.h>

#include "exec/path_text.h"
#include "exec/scale.h"

namespace renderer::vulkan {

namespace {

constexpr char kMagic[8] = {'F', 'M', '4', 'V', 'K', 'P', 'C', '\0'};
constexpr size_t kHeader = 8 + 4 * 5 + VK_UUID_SIZE + 8 + 8;  // 60
constexpr const char* kPrefix = "vkpipelines";
constexpr const char* kExtension = ".fm4vkpc";
// The largest data read back (a damaged size field must not ask for more).
constexpr uint64_t kMaxData = 4ull << 30;

template <typename T>
void Put(std::vector<uint8_t>& out, const T& value) {
  const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
  out.insert(out.end(), bytes, bytes + sizeof(T));
}

template <typename T>
T Get(const uint8_t* data) {
  T value;
  std::memcpy(&value, data, sizeof(T));
  return value;
}

bool IsCacheFile(const std::filesystem::path& path) {
  const std::string name = PathText(path.filename());
  return name.size() >= std::strlen(kPrefix) + std::strlen(kExtension) && name.rfind(kPrefix, 0) == 0 &&
         path.extension() == kExtension;
}

struct Header {
  uint32_t format = 0, group = 0, vendor = 0, device = 0, driver = 0;
  uint8_t uuid[VK_UUID_SIZE] = {};
  uint64_t bytes = 0, hash = 0;
};

bool ReadHeader(std::FILE* file, Header* out) {
  uint8_t head[kHeader];
  if (std::fread(head, 1, kHeader, file) != kHeader || std::memcmp(head, kMagic, 8) != 0) return false;
  const uint8_t* p = head + 8;
  out->format = Get<uint32_t>(p);
  out->group = Get<uint32_t>(p + 4);
  out->vendor = Get<uint32_t>(p + 8);
  out->device = Get<uint32_t>(p + 12);
  out->driver = Get<uint32_t>(p + 16);
  std::memcpy(out->uuid, p + 20, VK_UUID_SIZE);
  out->bytes = Get<uint64_t>(p + 20 + VK_UUID_SIZE);
  out->hash = Get<uint64_t>(p + 28 + VK_UUID_SIZE);
  return true;
}

double MsSince(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void Touch(const std::filesystem::path& path) {
  std::error_code error;
  std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), error);
}

}  // namespace

DriverCache::~DriverCache() {
  std::lock_guard lock(thread_mutex_);
  if (saver_.joinable()) saver_.join();
}

std::filesystem::path DriverCache::PathOf(uint32_t group) const {
  if (!group) return directory_ / (std::string(kPrefix) + kExtension);
  // A whole raster's name as it always was ("-2x2"); a fractional one's with '_' for the fraction
  // bar ("-3_2x3_2", exec::RasterGroup).
  auto name = [](exec::Ratio r) {
    return r.whole() ? std::to_string(r.p) : fmt::format("{}_{}", r.p, r.q);
  };
  return directory_ / fmt::format("{}-{}x{}{}", kPrefix, name(exec::RasterGroupX(group)),
                                  name(exec::RasterGroupY(group)), kExtension);
}

std::string DriverCache::Open(VkDevice device, VkPhysicalDevice physical, const std::filesystem::path& directory) {
  if (device_ || !device || !vkCreatePipelineCache || !vkGetPipelineCacheData) return {};
  VkPhysicalDeviceProperties properties = {};
  vkGetPhysicalDeviceProperties(physical, &properties);
  vendor_ = properties.vendorID;
  device_id_ = properties.deviceID;
  driver_ = properties.driverVersion;
  std::memcpy(uuid_, properties.pipelineCacheUUID, VK_UUID_SIZE);
  directory_ = directory;
  std::error_code error;
  std::filesystem::create_directories(directory_, error);
  // The files of another device, driver or format go: they can never be used again here.
  uint32_t kept = 0, removed = 0;
  uint64_t kept_bytes = 0;
  for (const auto& item : std::filesystem::directory_iterator(directory_, error)) {
    if (!item.is_regular_file(error) || !IsCacheFile(item.path())) continue;
    Header h;
    bool ours = false;
    if (std::FILE* file = OpenPathFile(item.path(), "rb")) {
      ours = ReadHeader(file, &h) && h.format == kFormat && h.vendor == vendor_ && h.device == device_id_ &&
             h.driver == driver_ && std::memcmp(h.uuid, uuid_, VK_UUID_SIZE) == 0;
      std::fclose(file);
    }
    if (ours) {
      ++kept;
      kept_bytes += item.file_size(error);
    } else if (std::filesystem::remove(item.path(), error)) {
      ++removed;
    }
  }
  device_ = device;
  return fmt::format("driver pipeline caches in {}: {} files ({:.1f} MB){}", PathText(directory_), kept,
                     kept_bytes / 1048576.0,
                     removed ? fmt::format("; {} of another driver, device or format deleted", removed) : "");
}

VkPipelineCache DriverCache::For(uint32_t group) {
  if (!device_) return VK_NULL_HANDLE;
  Group* g = nullptr;
  {
    std::lock_guard lock(mutex_);
    std::unique_ptr<Group>& slot = groups_[group];
    if (!slot) {
      slot = std::make_unique<Group>();
      slot->path = PathOf(group);
    }
    g = slot.get();
  }
  if (const VkPipelineCache cache = g->cache.load(std::memory_order_acquire)) return cache;
  std::lock_guard lock(g->load_mutex);
  if (!g->loaded) {
    Load(group, *g);
    g->loaded = true;
  }
  return g->cache.load(std::memory_order_acquire);
}

void DriverCache::Load(uint32_t group, Group& g) {
  const auto start = std::chrono::steady_clock::now();
  std::vector<uint8_t> data;
  std::string note;
  if (std::FILE* file = OpenPathFile(g.path, "rb")) {
    Header h;
    if (!ReadHeader(file, &h) || h.format != kFormat || h.group != group || h.vendor != vendor_ ||
        h.device != device_id_ || h.driver != driver_ || std::memcmp(h.uuid, uuid_, VK_UUID_SIZE) != 0) {
      note = "of another driver, device or format: not used";
    } else if (h.bytes > kMaxData) {
      note = "damaged (its size): not used";
    } else {
      data.resize(size_t(h.bytes));
      if (std::fread(data.data(), 1, data.size(), file) != data.size() ||
          XXH3_64bits(data.data(), data.size()) != h.hash) {
        data.clear();
        note = "short or damaged: not used";
      }
    }
    std::fclose(file);
  }
  VkPipelineCacheCreateInfo info = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
  info.initialDataSize = data.size();
  info.pInitialData = data.empty() ? nullptr : data.data();
  VkPipelineCache cache = VK_NULL_HANDLE;
  VkResult r = vkCreatePipelineCache(device_, &info, nullptr, &cache);
  if (r != VK_SUCCESS && !data.empty()) {
    // The driver refused the data (it checks its own header too): start empty.
    note = fmt::format("refused by the driver ({}): not used", int(r));
    data.clear();
    info.initialDataSize = 0;
    info.pInitialData = nullptr;
    r = vkCreatePipelineCache(device_, &info, nullptr, &cache);
  }
  if (r != VK_SUCCESS) {
    cache = VK_NULL_HANDLE;
    note = fmt::format("no cache ({}): pipelines built without one", int(r));
  }
  g.saved_bytes = data.size();
  if (!data.empty()) Touch(g.path);
  g.cache.store(cache, std::memory_order_release);
  const std::string line =
      fmt::format("{} {}", PathText(g.path.filename()),
                  !note.empty()  ? note
                  : data.empty() ? std::string("new")
                                 : fmt::format("read, {:.1f} MB in {:.0f} ms", data.size() / 1048576.0, MsSince(start)));
  REXLOG_INFO("[pipelines] driver pipeline cache {}", line);
}

void DriverCache::Save(bool wait) {
  if (!device_) return;
  if (wait) {
    {
      std::lock_guard lock(thread_mutex_);
      if (saver_.joinable()) saver_.join();
    }
    SaveNow();
    return;
  }
  std::lock_guard lock(thread_mutex_);
  if (saving_.exchange(true)) {
    again_.store(true);
    return;
  }
  if (saver_.joinable()) saver_.join();
  saver_ = std::thread([this] {
    do {
      again_.store(false);
      SaveNow();
    } while (again_.load());
    saving_.store(false);
  });
}

void DriverCache::SaveNow() {
  std::lock_guard save_lock(save_mutex_);
  struct Pending {
    uint32_t id;
    Group* group;
    VkPipelineCache cache;
  };
  std::vector<Pending> groups;
  {
    std::lock_guard lock(mutex_);
    for (auto& [id, g] : groups_) {
      if (const VkPipelineCache cache = g->cache.load(std::memory_order_acquire)) groups.push_back({id, g.get(), cache});
    }
  }
  std::string written;
  for (const auto [id, g, cache] : groups) {
    size_t size = 0;
    if (vkGetPipelineCacheData(device_, cache, &size, nullptr) != VK_SUCCESS || size <= g->saved_bytes) continue;
    const auto start = std::chrono::steady_clock::now();
    std::vector<uint8_t> data;
    VkResult r = VK_INCOMPLETE;
    // Pipelines made meanwhile can grow it between the two calls: asked again with room.
    for (int attempt = 0; attempt < 4 && r == VK_INCOMPLETE; ++attempt) {
      data.resize(size + (size >> 4) + 4096);
      size = data.size();
      r = vkGetPipelineCacheData(device_, cache, &size, data.data());
    }
    if (r != VK_SUCCESS || !size) continue;
    data.resize(size);
    std::vector<uint8_t> head(kMagic, kMagic + 8);
    Put(head, kFormat);
    Put(head, id);
    Put(head, vendor_);
    Put(head, device_id_);
    Put(head, driver_);
    head.insert(head.end(), uuid_, uuid_ + VK_UUID_SIZE);
    Put(head, uint64_t(size));
    Put(head, uint64_t(XXH3_64bits(data.data(), size)));
    std::filesystem::path temporary = g->path;
    temporary += ".tmp";
    bool ok = false;
    if (std::FILE* file = OpenPathFile(temporary, "wb")) {
      ok = std::fwrite(head.data(), 1, head.size(), file) == head.size() &&
           std::fwrite(data.data(), 1, size, file) == size;
      ok = std::fclose(file) == 0 && ok;
    }
    std::error_code error;
    if (ok) std::filesystem::rename(temporary, g->path, error);
    if (!ok || error) {
      std::filesystem::remove(temporary, error);
      written += fmt::format("{}{} not written", written.empty() ? "" : "; ", PathText(g->path.filename()));
      continue;
    }
    g->saved_bytes = size;
    written += fmt::format("{}{} written, {:.1f} MB in {:.0f} ms", written.empty() ? "" : "; ",
                           PathText(g->path.filename()), size / 1048576.0, MsSince(start));
  }
  if (written.empty()) return;
  Trim();
  REXLOG_INFO("[pipelines] driver pipeline caches: {}", written);
}

void DriverCache::Trim() {
  // The groups made this session stay; the others' files go oldest first while all exceed kBudget.
  std::vector<std::filesystem::path> in_use;
  {
    std::lock_guard lock(mutex_);
    for (auto& [id, g] : groups_) in_use.push_back(g->path);
  }
  struct File {
    std::filesystem::path path;
    uint64_t bytes;
    std::filesystem::file_time_type time;
  };
  std::vector<File> others;
  uint64_t total = 0;
  std::error_code error;
  for (const auto& item : std::filesystem::directory_iterator(directory_, error)) {
    if (!item.is_regular_file(error) || !IsCacheFile(item.path())) continue;
    const uint64_t bytes = item.file_size(error);
    total += bytes;
    if (std::find(in_use.begin(), in_use.end(), item.path()) == in_use.end()) {
      others.push_back({item.path(), bytes, item.last_write_time(error)});
    }
  }
  std::sort(others.begin(), others.end(), [](const File& a, const File& b) { return a.time < b.time; });
  for (const File& f : others) {
    if (total <= kBudget) break;
    if (std::filesystem::remove(f.path, error)) {
      total -= f.bytes;
      REXLOG_INFO("[pipelines] driver pipeline caches past {} MB: {} deleted (used longest ago)", kBudget >> 20,
                  PathText(f.path.filename()));
    }
  }
}

void DriverCache::Close() {
  if (!device_) return;
  Save(true);
  std::lock_guard lock(mutex_);
  for (auto& [id, g] : groups_) {
    if (const VkPipelineCache cache = g->cache.exchange(VK_NULL_HANDLE)) vkDestroyPipelineCache(device_, cache, nullptr);
  }
  device_ = VK_NULL_HANDLE;
}

}  // namespace renderer::vulkan
