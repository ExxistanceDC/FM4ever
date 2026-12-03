// SpirvCache: the SPIR-V the Vulkan backend converted from DXBC, kept on disk beside the pipeline
// store, so a shader is
// converted once per install instead of at every start. It derives from the game's microcode (the
// translator's DXBC of it), so it is never shipped: each install makes its own, and the pipeline
// store's own files stay inputs only (exec\pipeline_store.h).
//
// One append-only file, spirv.fm4spv, in the store's folder:
//   header  "FM4PSPV\0", u32 format, u32 reserved, u64 converter stamp (what the output depends
//           on besides the DXBC: dxbc-spirv's version, the backend's conversion code and the
//           device's float controls, hashed by the caller)
//   records u64 key (vulkan::Device::ShaderFor's: the DXBC and the stage before), u64 check (the
//           DXBC hashed another way), u32 stage (VkShaderStageFlagBits), u32 SPIR-V words, u32
//           bytes of the stage's output map (shaders.h, SerializeOutputs), the words, the map,
//           u64 XXH3 of the record so far
// At open the records are indexed (their heads only) up to the first short one and the file is
// cut there (a process killed mid-write leaves a torn tail); a record whose check fails when it is
// read counts as missing (converted again, appended again). Another header (format or stamp): the
// file is set aside as spirv.fm4spv.stale and starts empty. Opened denying other writers: a second
// process reads it only.
//
// Thread-safe: the precompile workers and the draw thread look up and add at once.
#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace renderer::vulkan {

class SpirvCache {
 public:
  SpirvCache() = default;
  ~SpirvCache();
  SpirvCache(const SpirvCache&) = delete;
  SpirvCache& operator=(const SpirvCache&) = delete;

  // Opens (or creates) the file in `directory` for `stamp`. False when it cannot be opened at all.
  bool Open(const std::filesystem::path& directory, uint64_t stamp);
  // What Open did, for the log.
  const std::string& open_report() const { return open_report_; }
  bool read_only() const { return read_only_; }

  struct Entry {
    uint32_t stage = 0;
    std::vector<uint32_t> spirv;
    std::vector<uint8_t> outputs;
  };
  // The record of `key` whose check matches; false when there is none (or it reads back bad).
  bool Find(uint64_t key, uint64_t check, Entry* out);
  // Appends a record (nothing when read-only, or when `key` is held already with this check).
  void Add(uint64_t key, uint64_t check, uint32_t stage, const std::vector<uint32_t>& spirv,
           const std::vector<uint8_t>& outputs);

  // Since Open: records found, found bad, added; records held; the file's size.
  struct Stats {
    uint64_t hits = 0, bad = 0, added = 0, records = 0, bytes = 0;
  };
  Stats stats();

  static constexpr uint32_t kFormat = 1;
  static constexpr const char* kFile = "spirv.fm4spv";

 private:
  struct Place {
    uint64_t offset = 0;  // the record's first byte
    uint64_t check = 0;
    uint32_t length = 0;  // the record's bytes, its own check included
  };
  std::mutex mutex_;
  std::FILE* file_ = nullptr;
  bool read_only_ = false;
  uint64_t end_ = 0;  // the file's valid size
  std::unordered_map<uint64_t, Place> index_;
  std::string open_report_;
  Stats stats_;
};

}  // namespace renderer::vulkan
