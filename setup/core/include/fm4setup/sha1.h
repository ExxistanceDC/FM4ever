// FM4ever Setup: SHA-1, for the package and disc checks (STFS block hashes, whole-file
// hashes against content\inventory.json).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace fm4setup {

using Sha1Digest = std::array<uint8_t, 20>;

class Sha1 {
 public:
  Sha1() { Reset(); }
  void Reset();
  void Update(const void* data, size_t size);
  Sha1Digest Final();
  static Sha1Digest Of(const void* data, size_t size);

 private:
  void Block(const uint8_t* p);
  uint32_t h_[5];
  uint8_t buf_[64];
  size_t buf_len_;
  uint64_t total_;
};

// Lower-case hex, as the inventory's sha1 fields.
std::string ToHex(const uint8_t* data, size_t size, bool upper = false);
inline std::string ToHex(const Sha1Digest& d, bool upper = false) {
  return ToHex(d.data(), d.size(), upper);
}

}  // namespace fm4setup
