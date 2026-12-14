// Unit test of the track LOD walk's check (game\track_lod_guard_rules.h): built only when asked
// for, then run:
//   cmake --build out\fm4 --target fm4_track_lod_guard_test
//   out\fm4\fm4_track_lod_guard_test.exe          (exit code 0 = every case passed)
#include <cstdint>
#include <cstdio>

#include "game/track_lod_guard_rules.h"

using namespace fm4::track_lod_guard;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    ++g_failed;
  }
}

// A model with `slots` slot ids and vectors of `entries` 48-byte entries and `words` u32s (0 = empty).
Model Make(uint32_t slots, uint32_t entries, uint32_t words) {
  Model m;
  m.ids_begin = 0x40001000;
  m.ids_end = m.ids_begin + 4 * slots;
  if (entries) {
    m.entries_begin = 0xA4186910;
    m.entries_end = m.entries_begin + kEntryBytes * entries;
  }
  if (words) {
    m.words_begin = 0xA4190000;
    m.words_end = m.words_begin + 4 * words;
  }
  return m;
}

}  // namespace

int main() {
  // Done loading: the model's slot 3 (sub_82965B20).
  Check(DoneLoading(6, 4), "state 6 (failed) counts as done");
  Check(DoneLoading(6, 0), "state 6 whatever the target");
  Check(DoneLoading(4, 4), "state 4 with target 4 is done");
  Check(!DoneLoading(4, 0), "state 4 with another target is not done");
  Check(!DoneLoading(2, 4), "state 2 is not done");
  Check(!DoneLoading(0, 0), "state 0 is not done");

  // A bound model: both vectors sized to the slot count (the bind) or larger (an earlier, bigger model).
  Check(!WalkUnsafe(Make(5, 5, 5)), "bound model walked");
  Check(!WalkUnsafe(Make(5, 8, 7)), "vectors larger than the slot count are safe");
  // No slots: the walk writes nothing.
  Check(!WalkUnsafe(Make(0, 0, 0)), "no slots, empty vectors: nothing to write");
  Model negative = Make(0, 0, 0);
  negative.ids_end = negative.ids_begin - 8;
  Check(!WalkUnsafe(negative), "a negative slot range loops zero times, as the game's srawi / ble");
  Check(SlotCount(negative) == 0, "negative range: no slots");

  // The Deck's crash: the u32 vector empty (begin 0), the entries there.
  Check(WalkUnsafe(Make(3, 3, 0)), "empty u32 vector skipped (the 0.7.7 Deck crash)");
  // Never bound: both empty.
  Check(WalkUnsafe(Make(3, 0, 0)), "never-bound model skipped");
  Check(WalkUnsafe(Make(3, 0, 3)), "empty entry vector skipped");
  // A failed allocation leaves begin 0 with a size (sub_82964B48).
  Model failed = Make(4, 4, 0);
  failed.words_end = 16;
  Check(WalkUnsafe(failed), "begin 0 with a size skipped");
  // Sized for an earlier, smaller model: the walk would run past the end.
  Check(WalkUnsafe(Make(6, 4, 6)), "entries short of the slot count skipped");
  Check(WalkUnsafe(Make(6, 6, 5)), "u32s short of the slot count skipped");
  Check(SlotCount(Make(6, 0, 0)) == 6, "slot count");

  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all cases passed\n");
  return 0;
}
