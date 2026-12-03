// FM4ever Setup: SHA-256 (FIPS 180-4), for checking the game code built on the player's PC
// against the hashes of the tested build.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

namespace fm4setup {

using Sha256Digest = std::array<uint8_t, 32>;

class Sha256 {
 public:
  Sha256() { Reset(); }
  void Reset();
  void Update(const void* data, size_t size);
  Sha256Digest Final();

 private:
  void Block(const uint8_t* p);
  uint32_t h_[8];
  uint8_t buf_[64];
  size_t buf_len_;
  uint64_t total_;
};

// The file's SHA-256 as lower-case hex; empty if it can't be read.
std::string Sha256File(const std::filesystem::path& path);

}  // namespace fm4setup
