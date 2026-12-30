// FM4ever Setup: are FM4's own files, as installed, the original ones? Asked after a ported
// car or track didn't convert, about the files its conversion read (scripts\data\fm4reads.py
// lists them while it runs), so; nothing is checked while everything converts.
//
// The original files' sizes and SHA-1s are content\inventory.json's lists: every print of Disc 1, both final title
// updates, Disc 2's packs and the downloads with their other releases. A file that is any of them, in its own place, is
// an original: another edition's is never called changed. A print, update or pack without a list can't be checked, and
// that is said.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "fm4setup/inventory.h"
#include "fm4setup/layout.h"

namespace fm4setup {

enum class Fm4FileFault {
  kMissing,     // one of the original files, not there
  kChanged,     // there, with other contents than any original
  kNotOriginal, // there, and no original has a file of this name
  kUnreadable,  // there, but it can't be read
};

struct Fm4FileProblem {
  const InventorySource* src = nullptr;  // the inventory's fm4.disc1, fm4.tu8 or pack row
  Fm4FileFault fault = Fm4FileFault::kMissing;
  std::string path;  // in the installed Disc 1, update or pack; '/'-separated
};

struct Fm4FileReport {
  std::vector<Fm4FileProblem> problems;         // in inventory order, then by path
  std::vector<const InventorySource*> no_list;  // what couldn't be checked for want of a list
  size_t checked = 0;                           // files looked at
  void Add(const Fm4FileReport& other);  // both, each file and each place once
  std::vector<const InventorySource*> Rows() const;  // of the problems, each once
};

// The files a conversion read, as fm4reads.py lists them: "<place>\t<path>", the place "game", "update" or "store" (a
// path there starts with the package's folder).
using Fm4Reads = std::set<std::string>;
// The lists of `names` (a car's MediaName, a track's key, "shared") under fm4reads.py's folder.
Fm4Reads LoadFm4Reads(const std::filesystem::path& folder, const std::vector<std::string>& names);

class Fm4FileChecker {
 public:
  Fm4FileChecker(const Inventory& inv, const Layout& layout);

  // The files a conversion read, hashed `jobs` at a time. A file looked at before isn't read again. A place that isn't
  // FM4's (a ported car's package) or a pack that isn't installed is passed over: the conversions do without those.
  Fm4FileReport Check(const Fm4Reads& reads, int jobs, const std::atomic<bool>* stop = nullptr);
  // An installed pack whole: every file of it, and what is there besides.
  Fm4FileReport CheckPack(const InventorySource& pack, int jobs, const std::atomic<bool>* stop = nullptr);

 private:
  struct Place {
    const InventorySource* src = nullptr;
    std::filesystem::path folder;
    // the installed print's, update's or pack's own files (with a pack's other releases'), by lower-case path; empty: not
    // known. And every original there is of a path, the other editions' too.
    std::map<std::string, std::vector<PackFile>> own, any;
  };
  enum class Verdict { kFine, kProblem, kNoList };
  struct Result {
    Verdict verdict = Verdict::kFine;
    Fm4FileFault fault = Fm4FileFault::kMissing;
    std::string path;
  };
  const Place* PlaceOf(const std::string& place, std::string& path) const;
  Result Look(const Place& place, const std::string& path) const;
  Fm4FileReport Run(const std::vector<std::pair<const Place*, std::string>>& files, int jobs, const std::atomic<bool>* stop);

  std::vector<const InventorySource*> order_;
  Place game_, update_;
  std::map<std::string, Place> packs_;  // by the package's folder, lower case
  std::mutex mu_;
  std::map<std::pair<const Place*, std::string>, Result> known_;
};

// The player's sentences for a report with problems: what is wrong, per disc, update or pack. "" when there are none.
std::string Fm4FilesText(const Fm4FileReport& report);
// "You'll need ... again. To restore the original files, ...": for these rows (Disc 1, the update, packs) as
// installed. Setup doesn't install over what is installed, so the folder goes first. `after`: what to install once they are back ("the cars").
std::string RestoreFm4Text(const std::vector<const InventorySource*>& rows, const Layout& layout, const std::string& after = {});
// One line per file, for Details and the log.
std::string Fm4FilesDetails(const Fm4FileReport& report);
// The sentence when nothing is wrong that could be seen, but not everything could be checked.
inline constexpr const char* kFm4FilesNoList =
    "Setup doesn't have a list of the original files of your edition of Forza Motorsport 4, so it couldn't check them.";

// After an install: the packages left out of the career races' opponents because their database couldn't be used
// (event_fields.py, "career-left-out"), by folder name, with what is wrong in an FM4 pack of them (also in *found, whose
// rows RestoreFm4Text takes). "" when none.
std::string CareerPacksNotice(const Inventory& inv, const Layout& layout, const std::set<std::string>& packages, int jobs,
                              Fm4FileReport* found);

}  // namespace fm4setup
