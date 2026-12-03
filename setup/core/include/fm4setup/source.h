// FM4ever Setup: where bytes come from: a plain file, or one entry of a .zip (zip.h). Disc
// images are read through this, so a zipped image is read in place, without unzipping it first.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>

namespace fm4setup {

class ByteSource {
 public:
  virtual ~ByteSource() = default;
  virtual uint64_t Size() const = 0;
  // size bytes at offset; false on a read error or past the end.
  virtual bool ReadAt(uint64_t offset, void* data, size_t size) = 0;
  // True when reading backwards is costly (a compressed zip entry restarts from its beginning), so
  // readers go through it in ascending order.
  virtual bool Sequential() const { return false; }
  // A sequential source shows every byte it goes through, also the ones it skips (offset, data, size),
  // so a reader can keep what it will need later instead of starting over. Null stops it.
  using Observer = std::function<void(uint64_t, const uint8_t*, size_t)>;
  virtual void Observe(Observer f) { (void)f; }
};

class FileSource final : public ByteSource {
 public:
  bool Open(const std::filesystem::path& path);
  uint64_t Size() const override { return size_; }
  bool ReadAt(uint64_t offset, void* data, size_t size) override;

 private:
  std::ifstream file_;
  uint64_t size_ = 0;
};

}  // namespace fm4setup
