// FM4ever Setup: which revision of each converted package
// (a ported car, a ported track, an arcade car) setup installed. One file in the saves folder, <user>\fm4_ports.json,
// beside the content store and outside every package: a file added to a package would change its bytes, and
// frozen packs stay byte-identical. Living with the content store, it survives a program-folder reinstall and an
// update, and the uninstaller removes it with the installed packs.
//
// The registries give each port a `rev` (inventory.json's ports and track_ports, arcade_cars.json for the arcade set).
// An installed package whose recorded rev is lower than that is "to update"; a package with no record counts as rev 1
// (ports installed before the record existed). A package's entry is written only after its install succeeded.
#pragma once

#include <filesystem>
#include <map>
#include <set>
#include <string>

#include "fm4setup/layout.h"

namespace fm4setup {

struct PortsRecord {
  std::map<std::string, int> revs;  // package name (lower case) -> the rev installed

  // The rev installed: the record's, else 1.
  int Rev(const std::string& package) const;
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

// After packages were removed: their entries dropped.
bool ForgetInstalled(const std::filesystem::path& path, const std::set<std::string>& packages, std::string* error);

}  // namespace fm4setup
