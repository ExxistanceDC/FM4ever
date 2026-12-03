// FM4ever Setup: The Photo Studio, a homespace of FM4ever's own, put together on the player's PC from its kit
// (the room's own finished pieces, shipped in convert\bundle\data\mods\homespaces\kit\studio) and ranges of the
// player's Disc 1 files, then checked file by file against the kit's SHA-256s before anything is installed. The kit
// and its manifest are made by a development tool, whose Python assembler gives the same bytes
// as this. No byte of an FM4 file is in the kit.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "fm4setup/layout.h"

namespace fm4setup {

// One range of an output: bytes of a source file (of its zip entry when `entry` is not empty) or of a piece.
struct KitOp {
  bool from_source = false;
  std::string source, entry;  // from_source
  int piece = -1;             // otherwise
  uint64_t offset = 0, length = 0;
};

// One file of the package, or one entry of one of its zips.
struct KitFile {
  enum class Kind { kPiece, kSource, kParts, kSameAs, kZipEntry };
  Kind kind = Kind::kPiece;
  std::string name;           // a zip entry's name
  uint64_t size = 0;
  uint32_t crc32 = 0;         // a zip entry's
  int piece = -1;             // kPiece
  std::string source;         // kSource (a whole source file), kZipEntry (with entry: that zip entry whole)
  std::string entry;
  std::vector<KitOp> parts;   // kParts
  int same_as = -1;           // kSameAs: the zip's entry of this index again
};

struct KitOutput {
  std::string path;           // below the content store's title folder (00000002/<package>/..., Headers/...)
  uint64_t size = 0;          // as installed (a zip: its LZX form)
  std::string sha256;
  bool zip = false;
  std::vector<KitFile> entries;   // a zip's
  uint64_t stored_size = 0;       // a zip: stored (the dev build's bytes)
  std::string stored_sha256;
  KitFile file;                   // not a zip
};

struct KitSource {
  std::string id, path, sha1;     // path: '/'-separated, Disc 1's own case
  uint64_t size = 0;
};

struct KitPiece {
  std::string file, sha256;
  uint64_t size = 0, packed = 0;
  int method = 0;                 // 0 stored, 21 FM4's LZX
  uint32_t crc32 = 0;
};

struct StudioKit {
  std::filesystem::path dir;
  std::string package;
  std::vector<KitSource> sources;
  std::vector<KitPiece> pieces;
  std::vector<KitOutput> outputs;
  uint64_t InstalledBytes() const;
};

// The kit's folder beside setup: <exe>\convert\bundle\data\mods\homespaces\kit\<key>.
std::filesystem::path StudioKitFolder(const std::filesystem::path& exe_dir, const std::string& key = "studio");

// Reads <dir>\manifest.json (format 1). False with the reason in *error.
bool LoadStudioKit(const std::filesystem::path& dir, StudioKit& out, std::string* error);

struct StudioAssembleOptions {
  int jobs = 1;                   // entries packed at once (the same bytes for any number)
  bool stored = false;            // zips stored (the dev build's form) instead of LZX
  bool check_sources = true;      // each Disc 1 file's size and SHA-1 first
  const std::atomic<bool>* cancel = nullptr;
  std::function<void(double, const char*)> progress;  // 0..1, a few words
};

// Every output of the kit under out_root (the manifest's paths), each checked against the manifest's SHA-256 (or the
// stored one); game_root: the extracted Disc 1 (the folder holding Media). False with the reason in *error.
bool AssembleStudio(const StudioKit& kit, const std::filesystem::path& game_root, const std::filesystem::path& out_root,
                    const StudioAssembleOptions& options, std::string* error);

// The package's folder in the content store (and its header).
std::filesystem::path StudioPackageFolder(const Layout& layout, const std::string& package);
std::filesystem::path StudioHeaderPath(const Layout& layout, const std::string& package);
bool StudioInstalled(const Layout& layout, const std::string& package);

// Assembles the kit beside the content store and swaps the package in whole: an installed one stays until the new
// one is complete and checked. The ports record is the caller's (RecordInstalled with the inventory's rev).
bool InstallStudio(const StudioKit& kit, const Layout& layout, const StudioAssembleOptions& options, std::string* error);

// Removes the package folder and its header (nothing else is touched).
bool RemoveStudio(const Layout& layout, const std::string& package, std::string* error);

}  // namespace fm4setup
