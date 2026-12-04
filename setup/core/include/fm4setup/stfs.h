// FM4ever Setup: Xbox 360 STFS packages (CON / LIVE / PIRS): header facts, the file table,
// block-hash checks and extraction. A C++ port of scripts\data\stfs.py (layout notes there; Free60
// STFS docs / Xenia's stfs_container_device).
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace fm4setup {

inline constexpr uint32_t kContentTypeSavedGame = 0x00000001;
inline constexpr uint32_t kContentTypeMarketplace = 0x00000002;
inline constexpr uint32_t kContentTypeTitleUpdate = 0x000B0000;

// The facts the first 0x1000 bytes of a package give (enough to sort and match a file).
struct PackageInfo {
  std::string magic;               // "CON ", "LIVE", "PIRS"
  uint32_t content_type = 0;       // 0x344
  uint32_t title_id = 0;           // 0x360
  uint32_t media_id = 0;           // 0x354
  uint32_t header_size = 0;        // 0x340
  uint64_t profile_id = 0;         // 0x371 (saves: the owner's XUID)
  std::string content_id;          // 0x32C, 20 bytes as upper-case hex
  std::string display_name;        // English display name (0x411), UTF-8
  std::u16string display_name16;   // the same, UTF-16 (for the content header)
  uint32_t license_mask = 0;       // OR of the bits of the licenses with flags set (0x22C)
};

// Reads the header facts; false if the file is not an STFS package. offset: where the package starts
// in the file (a package inside a disc image).
bool ReadPackageInfo(const std::filesystem::path& path, PackageInfo& out, uint64_t offset = 0);
bool ParsePackageInfo(const uint8_t* header, size_t size, PackageInfo& out);

struct StfsEntry {
  std::string name;
  bool dir = false;
  bool consecutive = false;
  uint32_t start = 0;
  uint16_t parent = 0xFFFF;
  uint32_t size = 0;
};

class StfsPackage {
 public:
  using Progress = std::function<void(uint64_t bytes_done)>;

  // offset: where the package starts in the file (0, or its place inside a disc image).
  bool Open(const std::filesystem::path& path, std::string* error, uint64_t offset = 0);
  const PackageInfo& info() const { return info_; }
  const std::vector<StfsEntry>& entries() const { return entries_; }
  std::string PathOf(size_t index) const;  // '/'-separated
  uint64_t FileBytes() const;              // sum of the files' sizes

  // Every file to dst (folders included), each block checked against its SHA-1 in the hash
  // tables. On a read error or a bad block: false, *error says which file and block. Open refuses a package
  // whose file table names anything NamePartProblem (zip.h) refuses, and nothing is written outside dst.
  bool Extract(const std::filesystem::path& dst, const Progress& progress, std::string* error);
  // Checks every file block; writes nothing.
  bool Verify(const Progress& progress, uint64_t* bad_blocks, std::string* error);

  // a package's own proof of what it holds. The content id (0x32C) is the SHA-1 of the header from 0x344 to
  // the first block (the header size rounded up to 0x1000; checked on every package the project has, 22 of 22): the
  // metadata and the volume descriptor, whose 0x381 is the SHA-1 of the top hash table. With the header size bound to
  // the metadata version (0x348, inside that range: 1 -> 0x971A, 2 -> 0xAD0E, Free60's STFS notes; every package
  // here is 2 / 0xAD0E) nothing a matching content id leaves free can move the data. Only 0x000-0x343 is outside:
  // the magic, the signature, the licences, the content id itself, the header size.
  bool HeaderMatchesContentId(std::string* why);
  // Read-only packages (one hash table per level): from now on every hash table read is checked against its
  // parent's entry, up to the descriptor's top hash, so each block Extract checks against its table is pinned to the
  // header; the file table's blocks (read when opened) are checked now. False with *why when the tree doesn't
  // verify or the package keeps two tables per level (saves). Checked on every package here (scratch prototype).
  bool CheckHashTree(std::string* why);

 private:
  struct HashEntry {
    std::array<uint8_t, 20> sha1;
    uint8_t status;
    uint32_t next;
  };
  uint64_t BackingBlock(uint64_t idx) const;
  uint64_t TableBlock(uint64_t idx, int level) const;
  bool ReadAt(uint64_t offset, void* data, size_t size);
  bool ReadBlock(uint64_t idx, uint8_t* data);
  bool HashOf(uint64_t idx, HashEntry& out);
  bool ReadFileTable(std::string* error);
  int TopLevel() const;
  bool TableHashOk(uint64_t idx, int level, const uint8_t* table);
  template <typename Sink>
  bool ForEachBlock(const StfsEntry& e, Sink&& sink, std::string* error);

  std::filesystem::path path_;
  std::ifstream file_;
  PackageInfo info_;
  std::vector<StfsEntry> entries_;
  uint64_t base_ = 0;  // the package's offset in the file
  uint64_t data_start_ = 0;
  uint32_t tables_ = 1;
  uint8_t vd_flags_ = 0;
  uint32_t ft_block_count_ = 0;
  uint32_t ft_block_ = 0;
  uint32_t total_blocks_ = 0;
  uint64_t cached_table_ = ~0ull;
  std::vector<uint8_t> table_cache_;
  std::string refused_;  // why the file table was refused (a name, a folder inside itself), when it was
  uint32_t metadata_version_ = 0;
  std::array<uint8_t, 20> top_hash_{};
  bool verify_tree_ = false;                                // CheckHashTree
  std::vector<std::pair<uint64_t, std::vector<uint8_t>>> upper_tables_;  // checked level-1 / level-2 tables
  std::string tree_error_;                                  // the hash table that failed, when one did
};

}  // namespace fm4setup
