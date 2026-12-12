// The game's memory copies into watched physical memory, announced before they run
// (game\copy_announce.cpp). Development counters, off unless switched on
// (gpu\lock_report.cpp, fm4_debug_wait_report); the development build only (the end-user build has
// the announcement and no counters).
#pragma once

#include <cstdint>

namespace fm4::copy_announce {

struct Stats {
  // By routine: 0 = the copy (sub_8275D350), 1 = the short copy (sub_827659B0).
  uint64_t copies[2] = {};     // calls with a destination in a physical view
  uint64_t announced[2] = {};  // of them: a page of the destination was watched (one lock hold)
  uint64_t pages[2] = {};      // the host pages of the announced destinations
  uint64_t ns[2] = {};         // the time of the announcements (the lock hold and the wait for it)
  // fm4_debug_copy_announce = verify: the pages watched before an announcement, those of them no
  // invalidation callback was told of (must be 0), the pages still watched after it (0 unless the
  // renderer watched one again meanwhile; it cannot: the check holds the lock), and the pages told
  // of outside the copy's own pages (must be 0).
  uint64_t verify_watched = 0, verify_missed = 0, verify_left = 0, verify_extra = 0;
};

void Enable();
// The counters since the previous call (or since they were switched on); they start again.
Stats Take();

}  // namespace fm4::copy_announce
