// FM4ever Setup: converting the ported cars on the player's PC.
// The conversion itself is the project's pipeline (scripts\data\hzbatch.py and the scripts it uses), run
// by the Python that ships with setup; this part decides which cars to build, writes the description of
// the player's sources the pipeline's staging step reads (convert_sources.py), and reads its progress
// lines. Portable: no platform calls here (running the processes is the app's, through SDL).
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "fm4setup/inventory.h"
#include "fm4setup/json.h"
#include "fm4setup/layout.h"
#include "fm4setup/state.h"

namespace fm4setup {

// About what a converted car takes in the content store (the dev build's 169 packs: 5.0 GB), and its build folders.
inline constexpr uint64_t kConvertedCarBytes = 32ull << 20;

struct ConvertPlan {
  std::vector<const InventoryPort*> cars;   // to build: default-on, not installed (or installed with a newer
                                            // version), source found and ticked, its FM4 packs installed
  size_t update_cars = 0;                   // of cars, those installed already (an older rev): re-converted
  size_t update_tracks = 0;                 // of tracks, likewise
  std::vector<std::string> sources;         // the inventory sources they come from (and their games' bases)
  std::set<std::string> games;              // fm3 / fh1 / fh2
  uint64_t stage_bytes = 0;                 // estimate: the staged sources and the build's folders
  uint64_t install_bytes = 0;               // estimate: what stays in the content store
  // The ported FM3 tracks to build (scripts\tracks\fm3env.py): not installed, their row
  // found and ticked, every source their build reads found. Their own staging, after the cars.
  std::vector<const InventoryTrack*> tracks;
  uint64_t track_stage_bytes = 0;           // estimate: their staged sources and build folders
  uint64_t track_builds_extra = 0;          // estimate: what their build folders add when they build side by side
  uint64_t track_install_bytes = 0;         // what stays in the content store
};

// unticked: the source rows the player left out.
ConvertPlan PlanConversion(const Inventory& inv, const ContentState& state, const std::set<std::string>& unticked);

// The plan's tracks alone (setup's track step: cars empty, the FM3 sources).
ConvertPlan TracksOnly(const ConvertPlan& plan);

// Where the converter files sit next to the setup app: <exe>\python\ (the Python), <exe>\convert\
// (scripts\data, docs, bundle\). Empty paths when they are missing.
struct ConverterFiles {
  std::filesystem::path python;   // python.exe / bin/python3
  std::filesystem::path root;     // convert\ (its scripts\data\hzbatch.py)
  bool ok() const { return !python.empty() && !root.empty(); }
};
ConverterFiles FindConverter(const std::filesystem::path& exe_dir);

// The JSON convert_sources.py reads: the FM4 install's folders, every found source of the plan's games
// (file, zip entry, inside a disc image), and the cars (and the tracks: their game's sources too).
std::string ConvertSourcesJson(const Inventory& inv, const ContentState& state, const Layout& layout,
                               const ConvertPlan& plan);

// One "@progress {...}" line of the pipeline, parsed: step (prepare / build / built / install / done),
// the car (MediaName), counts, status.
struct ConvertProgress {
  std::string step;
  std::string car;
  std::string what;
  std::string status;
  uint64_t done = 0, total = 0;
};
bool ParseProgressLine(const std::string& line, ConvertProgress& out);

// The cars `hzbatch.py install --only ...` put in, from its progress lines (each car's revision is recorded
// only once its install succeeded). Each "install" line names the car it starts; that car is in once the next one starts
// (the script stops at a failed copy), and the last one once the install ended well.
// It also notes the cars built with their sound donor's engine sound in place of their own (a "built" line with
// "what": "donor engine sound").
class InstallTracker {
 public:
  void OnProgress(const ConvertProgress& p);
  std::vector<std::string> Installed(bool exit_ok) const;
  const std::set<std::string>& DonorSound() const { return donor_sound_; }  // lower-case media names

 private:
  std::vector<std::string> started_;
  std::set<std::string> donor_sound_;
};

// Package -> rev for these cars of the plan (by MediaName), for the record (fm4setup/ports_record.h).
std::map<std::string, int> CarRevisions(const ConvertPlan& plan, const std::vector<std::string>& media);

// Package -> engine sound (true its own, false its sound donor's, as the tracker saw them built) for these cars of the
// plan that get their own (InventoryPort::own_sound), for the record.
std::map<std::string, bool> CarSounds(const ConvertPlan& plan, const std::vector<std::string>& media,
                                      const InstallTracker& tracker);

// Package -> converted with its game's title update (true when that update was found in
// `state`, the state the sources.json was written from: ConvertSourcesJson passes every
// found source of the games converted) for these cars of the plan whose game has an
// update that feeds the conversion (CarsTitleUpdate: Forza Horizon's), for the record.
std::map<std::string, bool> CarTitleUpdates(const Inventory& inv, const ContentState& state, const ConvertPlan& plan,
                                            const std::vector<std::string>& media);

}  // namespace fm4setup
