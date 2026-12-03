// PipelineStore: the pipelines the game used on this machine, kept on disk so the next start can
// build them before they are needed. It holds
// inputs only - pipeline keys and the microcode of their shaders, as the game supplied them - never
// translator or driver output, so no translator change can make it wrong: at worst a stored key is
// never asked for again.
//
// Two append-only files in one folder, a check (XXH3) after every record:
//   shaders.fm4ucode   header "FM4PUCD\0", u32 format, u32 reserved;
//                      records: u64 hash, u32 dwords, u32 stage (0 vertex, 1 pixel),
//                      u32 ucode[dwords] (host byte order), u64 check of the record before it
//   pipelines.fm4pkey  header "FM4PKEY\0", u32 format, u32 key size (88), u32 modification version,
//                      u32 key derivation version, u64 reserved; records: PipelineKey, u64 check
// Records are read up to the first short or bad one and the file is cut there (a process killed
// mid-write leaves a torn tail); a header of another format or version sets the file aside as
// <name>.stale and it starts empty. The files are opened denying other writers: a second process
// gets the store read-only. New records are written by a thread of the store within a second.
//
// Plain C++ and xxhash (the unit tests use it without Direct3D). Not thread-safe except for the
// writer thread it owns: one thread (the draw thread) calls everything else.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "exec/pipeline_key.h"

namespace renderer::exec {

class PipelineStore {
 public:
  // What stored keys mean besides their own bits: a key file stamped otherwise is set aside.
  struct KeyStamp {
    uint32_t modification_version = 0;  // DxbcShaderTranslator::Modification::kVersion
    uint32_t derivation_version = 0;    // Pipelines::kKeyDerivationVersion
  };
  struct Shader {
    uint64_t hash = 0;
    uint32_t stage = 0;  // 0 vertex, 1 pixel
    std::vector<uint32_t> ucode;  // host byte order
  };

  PipelineStore() = default;
  ~PipelineStore();  // writes what is pending
  PipelineStore(const PipelineStore&) = delete;
  PipelineStore& operator=(const PipelineStore&) = delete;

  // Loads the store in `directory` (created if missing) and starts the writer thread. False when
  // neither file can be opened (the store is then empty and records nothing).
  bool Open(const std::filesystem::path& directory, KeyStamp stamp);
  // What Open did, for the log: counts, cut tails, stale files, read-only.
  const std::string& open_report() const { return open_report_; }
  bool read_only() const { return read_only_; }
  const std::filesystem::path& directory() const { return directory_; }

  // In file order (the order of first sight): what was loaded, then what was added.
  const std::vector<Shader>& shaders() const { return shaders_; }
  const std::vector<PipelineKey>& keys() const { return keys_; }
  bool HasShader(uint64_t hash, uint32_t stage) const {
    return shader_ids_.count(ShaderId{hash, stage}) != 0;
  }
  bool HasKey(const PipelineKey& key) const { return key_set_.count(key) != 0; }

  // Record a shader / a key (a key after its shaders). False when already there. Written to disk
  // by the writer thread (nothing when read-only).
  bool AddShader(uint64_t hash, uint32_t stage, const uint32_t* ucode, uint32_t dwords);
  bool AddKey(const PipelineKey& key);
  // Writes what is pending now (tests; the writer thread does it within a second otherwise).
  void Flush();

  size_t added_shaders() const { return added_shaders_; }
  size_t added_keys() const { return added_keys_; }
  uint64_t ucode_bytes() const { return ucode_bytes_; }  // microcode held, all shaders

  static constexpr uint32_t kFormat = 1;
  static constexpr const char* kShaderFile = "shaders.fm4ucode";
  static constexpr const char* kKeyFile = "pipelines.fm4pkey";

  // Reads a file in the key file's format without holding it: a store's
  // pipelines.fm4pkey or the key list shipped with the program (hashes and state
  // only, merged from stores). The keys in file order, duplicates dropped, up to
  // the first torn or bad record. False when the file is missing, unreadable or of
  // another format or stamp (no keys then); `report` says what was read or why not.
  static bool ReadKeyFile(const std::filesystem::path& path, KeyStamp stamp,
                          std::vector<PipelineKey>& keys, std::string& report);
  // The key file's header for a stamp (tests and tools write files with it).
  static std::vector<uint8_t> KeyFileHeader(KeyStamp stamp);

 private:
  struct ShaderId {
    uint64_t hash;
    uint32_t stage;
    bool operator==(const ShaderId& o) const { return hash == o.hash && stage == o.stage; }
  };
  struct ShaderIdHash {
    size_t operator()(const ShaderId& id) const noexcept {
      return size_t((id.hash ^ id.stage) * 0x9E3779B97F4A7C15ull);
    }
  };
  // Opens (or creates) one file, checks its header, reads its records through `parse` (which
  // returns the bytes of valid records from the start of `data`) and cuts a bad tail.
  std::FILE* OpenFile(const char* name, const std::vector<uint8_t>& header,
                      size_t (PipelineStore::*parse)(const uint8_t* data, size_t size));
  size_t ParseShaders(const uint8_t* data, size_t size);
  size_t ParseKeys(const uint8_t* data, size_t size);
  void WriterMain();
  void WritePending(std::unique_lock<std::mutex>& lock);

  std::filesystem::path directory_;
  KeyStamp stamp_;
  std::string open_report_;
  bool read_only_ = false;
  std::vector<Shader> shaders_;
  std::vector<PipelineKey> keys_;
  std::unordered_set<ShaderId, ShaderIdHash> shader_ids_;
  std::unordered_set<PipelineKey, PipelineKeyHash> key_set_;
  size_t added_shaders_ = 0, added_keys_ = 0;
  uint64_t ucode_bytes_ = 0;

  // Serialized records waiting for the writer thread, and the files (writer thread only, once open).
  std::mutex mutex_;
  std::mutex write_mutex_;  // taken before mutex_, never after
  std::condition_variable wake_;
  std::vector<uint8_t> pending_shaders_, pending_keys_;
  bool stop_ = false;
  std::FILE* shader_file_ = nullptr;
  std::FILE* key_file_ = nullptr;
  std::thread writer_;
};

}  // namespace renderer::exec
