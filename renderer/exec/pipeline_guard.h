// PipelineGuard: remembers the pipelines whose build never finished. A
// driver whose shader compiler crashes on a pipeline takes the process
// with it; a pipeline the store precompiles at every start would then
// end every start the same way, before the player reaches a menu.
//
// Every build (Pipelines::Build: the translation, on Vulkan the DXBC-to-SPIR-V conversion, and the
// driver's compile) is marked in flight in a small file mapped into memory - one slot per build
// running at once: the key written, then the mark; the slot freed when the build returns. Nothing
// goes through a system call: the mapped pages reach the file when the process ends, however it
// ends. At the next start a slot still marked holds a key whose build never returned. Open puts
// those keys on the crash list (pipelines.crashed, in the key file's format) and frees the slots.
//
// Keys on the list are left out of the precompile (the store's and the shipped key list's). A draw
// that needs one builds it itself, marked again, so no draw is ever dropped; when that build
// returns, the key comes off the list and is precompiled again from the next start. A pipeline that
// crashes the driver whenever it is built still ends the game when a draw needs it - but only
// there, not at every start, and the log names it.
//
// A process killed (or ended without its destructors) while a build runs leaves a mark too: that
// key is then built at its first draw instead of beforehand, once, and comes off the list.
//
// Cost: Open maps 8 KB and reads a list that is normally missing; a build adds a slot claim and a
// 104-byte copy. Plain C++ and xxhash, like the store (the unit tests use it without Direct3D).
// Begin and End: any thread. Open, Crashed and Cleared: one thread (the draw thread).
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_set>
#include <vector>

#include "exec/pipeline_key.h"
#include "exec/pipeline_store.h"

namespace renderer::exec {

class PipelineGuard {
 public:
  PipelineGuard() = default;
  ~PipelineGuard();
  PipelineGuard(const PipelineGuard&) = delete;
  PipelineGuard& operator=(const PipelineGuard&) = delete;

  // Opens the guard in `directory` (the pipeline store's folder; the caller holds the store
  // writable, so no other process uses these files). The keys the last process left in flight go
  // on the crash list. False when the in-flight file cannot be mapped: builds are then unguarded,
  // and the crash list, if readable, is still honoured.
  bool Open(const std::filesystem::path& directory, PipelineStore::KeyStamp stamp);
  // What Open did, for the log; and the keys it found in flight (the last process's crashes).
  const std::string& open_report() const { return open_report_; }
  const std::vector<PipelineKey>& found_in_flight() const { return found_; }

  // Whether `key` is on the crash list.
  bool Crashed(const PipelineKey& key) const { return crashed_.count(key) != 0; }
  size_t crashed_count() const { return crashed_.size(); }
  // A key of the crash list was built: off the list (the file is rewritten). False when it was not
  // on it.
  bool Cleared(const PipelineKey& key);

  // A build of `key` starts: its slot (-1: not open, or every slot busy - the build is then not
  // guarded). `precompile`: a precompile worker's build (else a draw's). Any thread.
  int Begin(const PipelineKey& key, bool precompile);
  // The build that Begin returned `slot` for returned. Any thread.
  void End(int slot);

  // Marks a build for its lifetime.
  class Scope {
   public:
    Scope(PipelineGuard* guard, const PipelineKey& key, bool precompile)
        : guard_(guard), slot_(guard ? guard->Begin(key, precompile) : -1) {}
    ~Scope() {
      if (guard_) guard_->End(slot_);
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

   private:
    PipelineGuard* guard_;
    int slot_;
  };

  static constexpr const char* kInFlightFile = "pipelines.inflight";
  static constexpr const char* kCrashFile = "pipelines.crashed";
  static constexpr uint32_t kSlots = 64;
  static constexpr uint32_t kFormat = 1;

  // The in-flight file: a 32-byte header ("FM4PINF\0", u32 format, u32 slot count, u32 slot size,
  // u32 key size, u32 modification version, u32 key derivation version), then the slots.
  struct Slot {
    uint32_t state;   // kFree, kWriting, kInFlight
    uint32_t origin;  // 0 a draw, 1 the precompile
    uint64_t check;   // XXH3 of the key
    PipelineKey key;
    uint8_t reserved[24];
  };
  static_assert(sizeof(Slot) == 128);
  static constexpr uint32_t kFree = 0, kWriting = 1, kInFlight = 2;
  static constexpr size_t kHeaderSize = 32;
  static constexpr size_t kFileSize = kHeaderSize + size_t(kSlots) * sizeof(Slot);

 private:
  bool Map(const std::filesystem::path& path, std::vector<uint8_t>& before);
  void WriteCrashList();
  std::vector<uint8_t> Header() const;
  Slot* slots() const { return reinterpret_cast<Slot*>(view_ + kHeaderSize); }

  std::filesystem::path directory_;
  PipelineStore::KeyStamp stamp_;
  std::string open_report_;
  std::vector<PipelineKey> found_;
  std::vector<PipelineKey> crashed_order_;  // the list in file order
  std::unordered_set<PipelineKey, PipelineKeyHash> crashed_;
  uint8_t* view_ = nullptr;
#ifdef _WIN32
  void* file_ = nullptr;
  void* mapping_ = nullptr;
#else
  int fd_ = -1;
#endif
};

}  // namespace renderer::exec
