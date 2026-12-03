// FM4ever Setup: reading disc images, title updates, packages and saves straight
// out of .zip files (the player's FM3 discs and add-ons are zipped). PKWARE APPNOTE: the central
// directory (Zip64 too), entries stored (method 0) or deflated (method 8, inflated with miniz,
// setup\thirdparty\miniz). Other methods are named and refused.
//
// A deflated entry has no random access: ZipEntryReader reads it forward, a read behind the
// position starts it again from the beginning (counted in rewinds()). Callers read in ascending
// order (scripts\data\xiso.py does the same): an image's folder tables, then its files by sector.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "fm4setup/sha1.h"
#include "fm4setup/source.h"

namespace fm4setup {

struct ZipEntry {
  std::string name;  // '/'-separated, as stored
  uint16_t method = 0;
  uint16_t flags = 0;
  uint32_t crc32 = 0;
  uint64_t compressed = 0;
  uint64_t size = 0;
  uint64_t local_offset = 0;
  bool backslash = false;       // the stored name had a '\' (name has them as '/')
  uint8_t made_on = 0;          // the high byte of "version made by": 3 is Unix
  uint32_t external_attrs = 0;  // Unix: the mode in the high 16 bits; Windows: file attributes in the low ones
  bool dir() const { return !name.empty() && name.back() == '/'; }
};

// Why a name in a zip may not be written anywhere (empty: it may), for a zip setup unpacks by its names rather
// than choosing where each member goes (the release zip; every other reader here chooses the place itself).
// Refused: absolute paths, drive letters and other colons, backslashes, ".." and "." parts, empty parts, parts
// ending in a dot or space, Windows device names with any extension, 8.3 short names (FM4EVE~1.TOM could reach
// a protected file by another name), characters Windows refuses, anything outside plain ASCII (so names that
// differ only by case can't hide behind Unicode's rules), and names over 255 bytes a part or 1024 in all.
std::string ZipNameProblem(std::string_view name);
// The same for a whole entry: its name as stored, a folder entry, a symbolic link or reparse point, a password,
// a method setup can't read.
std::string ZipEntryProblem(const ZipEntry& e);

// Why one name inside a package or disc image may not become a file or folder name here (empty: it may): empty,
// "." or "..", a slash, backslash or colon (a drive letter), a character below 0x20, a dot or space at the end
// (Windows drops them, so ".. " would be ".."), a Windows device name with any extension. A lighter rule than
// ZipNameProblem's: these names come from Xbox file systems, whose own names must keep passing.
std::string NamePartProblem(std::string_view part);
// Whether `path` lies inside `folder` (not the folder itself), compared as written once both are made plain:
// the last check before a file named by an archive is written.
bool PathStaysInside(const std::filesystem::path& path, const std::filesystem::path& folder);

// The zip's central directory. False if the file is not a zip (or a broken one: error says why).
bool ReadZipDirectory(const std::filesystem::path& zip, std::vector<ZipEntry>& out, std::string* error);

// The same, from any reader of a zip of `size` bytes: reads the end of a release's zip over the network.
// The reads, in order: the last kZipTailBytes (or the whole zip, if smaller), the Zip64 end record if there is one, the
// central directory.
inline constexpr uint64_t kZipTailBytes = 22 + 0xFFFF + 20;
struct ZipDirectoryInfo {
  uint64_t cd_offset = 0, cd_size = 0, count = 0;
};
using ZipReadAt = std::function<bool(uint64_t offset, void* data, size_t size)>;
bool ParseZipDirectory(uint64_t size, const ZipReadAt& read, std::vector<ZipEntry>& out, ZipDirectoryInfo* info, std::string* error);

// The entry's name in readable form: method 0 / 8 can be read, others can't (why, for the player).
bool ZipEntryReadable(const ZipEntry& e, std::string* why);

class ZipEntryReader final : public ByteSource {
 public:
  ZipEntryReader();
  ~ZipEntryReader() override;
  bool Open(const std::filesystem::path& zip, const ZipEntry& entry, std::string* error);
  uint64_t Size() const override { return entry_.size; }
  bool ReadAt(uint64_t offset, void* data, size_t size) override;
  bool Sequential() const override { return entry_.method != 0; }
  void Observe(Observer f) override { observer_ = std::move(f); }

  // SHA-1 of the entry's bytes, kept while it is read from the start without gaps (a forward jump
  // reads through; a rewind starts it again). Finish() completes it (reading it all again if it was
  // turned on part-way and no rewind has happened since).
  void HashAll(bool on) {
    hash_ = on;
    hash_whole_ = on && pos_ == 0;
  }
  // Reads to the end: the stored CRC-32 must match (and the hash is then whole). False + why.
  bool Finish(std::string* error);
  std::string Sha1Hex();  // after Finish, with HashAll(true)
  uint64_t position() const { return pos_; }
  uint32_t rewinds() const { return rewinds_; }
  const ZipEntry& entry() const { return entry_; }
  // Called now and then (every 16 MB) with the bytes read so far, over every pass (a rewind reads
  // the start again): the work done, for a progress bar that never goes back.
  void OnProgress(std::function<void(uint64_t)> f) { progress_ = std::move(f); }

 private:
  bool Restart(std::string* error);
  bool ReadNext(uint8_t* data, size_t size);  // the next bytes, in order
  struct Inflate;
  std::filesystem::path zip_;
  ZipEntry entry_;
  std::ifstream file_;
  uint64_t data_offset_ = 0;
  uint64_t pos_ = 0;           // uncompressed position
  uint64_t in_done_ = 0;       // compressed bytes consumed
  std::unique_ptr<Inflate> z_;
  std::vector<uint8_t> in_;    // compressed input
  size_t in_at_ = 0, in_len_ = 0;
  std::vector<uint8_t> skip_;
  uint32_t crc_ = 0;
  bool hash_ = false;
  bool hash_whole_ = false;  // the hash has seen every byte from the start
  Sha1 sha_;
  uint32_t rewinds_ = 0;
  uint64_t last_progress_ = 0;
  uint64_t read_total_ = 0;
  std::function<void(uint64_t)> progress_;
  Observer observer_;
  bool ended_ = false;         // the inflater reported the stream's end
  bool random_ = false;        // a stored entry read out of order: the CRC needs a fresh pass
};

// Writes an entry to a file, with its SHA-1 (lower-case hex) and the zip's CRC-32 checked.
// progress(bytes done). False + why (the partial file is removed).
bool UnzipEntryTo(const std::filesystem::path& zip, const ZipEntry& entry, const std::filesystem::path& out,
                  std::string* sha1_hex, const std::function<void(uint64_t)>& progress, std::string* error);

// Opens a file, or the entry `member` of the zip file `path` (empty member: the file itself).
std::unique_ptr<ByteSource> OpenSource(const std::filesystem::path& path, const std::string& member,
                                       std::string* error);

}  // namespace fm4setup
