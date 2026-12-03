// The achievements a content pack adds: the Porsche Expansion Pack carries the title's
// achievement table with its 10 achievements (250 G) in a spa.bin at its root - 58 achievements, 1250
// G in all - while the executable's own table (and the title update's) holds the 48 of the disc. On
// the Xbox 360 the pack's table took over once the pack was installed. Here, after the module
// launched (the SDK has read the executable's table), the largest table of the title's installed
// content packages replaces it, read from the player's own files; the unlocks the SDK keeps are
// untouched. Without such a pack nothing changes.
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace fm4::dlc_achievements {

// After the module launched (Fm4App::OnPostLaunchModule).
void Apply();

// The table in use when a pack's replaced the executable's (its pictures are there too); null
// otherwise.
std::shared_ptr<const std::vector<uint8_t>> Table();

}  // namespace fm4::dlc_achievements
