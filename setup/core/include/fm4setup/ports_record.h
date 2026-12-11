// FM4ever Setup: which revision of each converted package
// (a ported car, a ported track, an arcade car) setup installed. One file in the saves folder, <user>\fm4_ports.json,
// beside the content store and outside every package: a file added to a package would change its bytes, and
// frozen packs stay byte-identical. Living with the content store, it survives a program-folder reinstall and an
// update, and the uninstaller removes it with the installed packs.
//
// The registries give each port a `rev` (inventory.json's ports and track_ports, arcade_cars.json for the arcade set).
// An installed package whose recorded rev is lower than that is "to update"; a package with no record counts as rev 1
// (ports installed before the record existed). A package's entry is written only after its install succeeded.
//
// The engine sound of a car that gets its own (inventory "own_sound") is recorded too: "own", or "donor"
// when the conversion couldn't make it and the car has its sound donor's FM4 sound. A car with no such entry was
// installed by a setup that didn't record it (before 0.7.2): ComputeState (fm4setup/state.h) then looks in its
// package for its own sound banks, and offers a car without them to update once. A car recorded "donor" isn't offered
// again until its rev rises, so a fault a rebuild can't mend doesn't bring it back each time.
//
// So is whether a car of a game whose title update feeds its conversion (Forza Horizon's: the effective database)
// was converted with that update found: "with" or "without". The update's row is Installed only when every installed
// car of its game was converted with it; one found later applies when they are next converted.
#pragma once

#include <filesystem>
#include <map>
#include <set>
#include <string>

#include "fm4setup/layout.h"

namespace fm4setup {

struct PortsRecord {
  std::map<std::string, int> revs;  // package name (lower case) -> the rev installed
  // package name (lower case) -> its engine sound as installed: true its own, false its sound donor's
  std::map<std::string, bool> own_sound;
  // package name (lower case) -> converted with its game's title update found
  std::map<std::string, bool> title_update;

  // The rev installed: the record's, else 1.
  int Rev(const std::string& package) const;
  // The engine sound recorded: 1 its own, 0 its sound donor's, -1 none recorded.
  int OwnSound(const std::string& package) const;
  // Its game's title update at its conversion: 1 with it, 0 without, -1 none recorded.
  int TitleUpdate(const std::string& package) const;
};

// <user>\fm4_ports.json
std::filesystem::path PortsRecordPath(const Layout& layout);

// The record; a missing or damaged file is an empty record (every package rev 1).
PortsRecord LoadPortsRecord(const std::filesystem::path& path);

// Writes the whole record (a temporary file flushed to the disk, then renamed over the old one).
bool SavePortsRecord(const std::filesystem::path& path, const PortsRecord& record, std::string* error);

// After installs: these packages (name -> rev) merged into the file as it is now, then saved. Safe to call from any
// thread (one at a time).
bool RecordInstalled(const std::filesystem::path& path, const std::map<std::string, int>& installed, std::string* error);
// The same, with the engine sounds of those that get their own (package -> true its own, false its donor's).
bool RecordInstalled(const std::filesystem::path& path, const std::map<std::string, int>& installed,
                     const std::map<std::string, bool>& own_sound, std::string* error);
// The same, with whether each was converted with its game's title update (package -> true with it).
bool RecordInstalled(const std::filesystem::path& path, const std::map<std::string, int>& installed,
                     const std::map<std::string, bool>& own_sound, const std::map<std::string, bool>& title_update,
                     std::string* error);

// After packages were removed: their entries dropped.
bool ForgetInstalled(const std::filesystem::path& path, const std::set<std::string>& packages, std::string* error);

}  // namespace fm4setup
