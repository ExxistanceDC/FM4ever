// FM4ever Setup: Xbox 360 disc images (XDVDFS, "XISO"), plain or Redump-style full
// images. A C++ port of scripts\data\xiso.py's reader (format notes there). An image inside a .zip
// is read in place through a ByteSource (zip.h): the folder tables in ascending order, the files by
// sector, so a deflated image is one forward pass (as xiso.py does it).
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <memory>
#include <vector>

#include "fm4setup/pack_folder.h"
#include "fm4setup/source.h"

namespace fm4setup {

struct XisoEntry {
  std::string path;  // '/'-separated
  uint32_t sector = 0;
  uint32_t size = 0;
  bool dir = false;
};

class XisoImage {
 public:
  bool Open(const std::filesystem::path& image, std::string* error);
  // An image from any source (an entry of a zip); `name` for messages and path().
  bool Open(std::unique_ptr<ByteSource> source, const std::filesystem::path& name, std::string* error);
  ByteSource* source() { return src_.get(); }
  const std::vector<XisoEntry>& entries() const { return entries_; }
  // The entry with this path (case-insensitive), or null.
  const XisoEntry* Find(std::string_view path) const;
  uint64_t OffsetOf(const XisoEntry& e) const { return partition_ + uint64_t(e.sector) * 2048; }
  uint64_t FileBytes() const;
  const std::filesystem::path& path() const { return path_; }

  bool ReadAt(uint64_t offset, void* data, size_t size);
  // Every file and folder to dst. progress(bytes done); cancel is not checked mid-file.
  // With `expect` (the original disc's files, inventory "files"): only those are written, each
  // checked by its SHA-1 as it is copied; *check says which differ or are missing (a disc is verified
  // by its game files, so any dump of the same disc passes). Returns false only on a
  // read / write error; the caller decides on *check.
  bool ExtractAll(const std::filesystem::path& dst, const std::function<void(uint64_t)>& progress,
                  std::string* error, const std::vector<PackFile>* expect = nullptr,
                  PackFolderCheck* check = nullptr);

 private:
  bool ReadTree(std::string* error);
  std::filesystem::path path_;
  std::unique_ptr<ByteSource> src_;
  uint64_t size_ = 0;
  uint64_t partition_ = 0;
  std::vector<XisoEntry> entries_;
};

// XEX2 execution info (optional header 0x00040006): which game, media and version an executable is.
struct XexInfo {
  uint32_t media_id = 0;
  uint32_t version = 0;
  uint32_t base_version = 0;
  uint32_t title_id = 0;
  uint8_t disc_number = 0, disc_count = 0;
  // The game regions of the security info (+0x178, for naming a print setup doesn't know): NTSC-U 0xFF,
  // NTSC-J 0xFF00 (Japan 0x100, China 0x200, the rest of Asia 0xFC00), PAL 0xFF0000 (Australia / New Zealand
  // 0x10000, the rest of Europe 0xFE0000). has_regions false when the header was too short to hold it.
  uint32_t regions = 0;
  bool has_regions = false;
};
bool ParseXexInfo(const uint8_t* data, size_t size, XexInfo& out);
bool ReadXexInfo(const std::filesystem::path& xex, XexInfo& out);
// A title update's patch (.xexp, an XEX2 with a delta patch descriptor, 0x000005FF): the executable versions it
// patches from and to, and its game regions (an extracted update folder named by what it is for: FM4's US
// update 0.0.0.8 -> 0.0.4.8; another print's own update patches that print's version).
struct XexPatchInfo {
  uint32_t source_version = 0, target_version = 0;
  uint32_t regions = 0;
  bool has_regions = false;
};
bool ParseXexPatchInfo(const uint8_t* data, size_t size, XexPatchInfo& out);
bool ReadXexPatchInfo(const std::filesystem::path& xexp, XexPatchInfo& out);
// "Europe, Australia / New Zealand", "Japan", "all regions": the regions as players say them.
std::string XexRegionText(uint32_t regions);
// An executable's version as Xbox 360 tools write it: "0.0.4.8" (major.minor.build.qfe).
std::string XexVersionText(uint32_t version);

// An original-Xbox executable's title id (XBE header, its certificate), from the file's first bytes. Such a disc
// has no default.xex (Forza Motorsport, 4D53006E).
inline constexpr size_t kXbeHeadBytes = 0x2000;
bool ParseXbeTitle(const uint8_t* data, size_t size, uint32_t* title);

// SHA-1 of a whole file with progress (lower-case hex), or empty on a read error / cancel.
std::string HashFile(const std::filesystem::path& file, const std::function<void(uint64_t)>& progress,
                     const std::atomic<bool>* cancel = nullptr);

}  // namespace fm4setup
