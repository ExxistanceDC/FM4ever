// Unit test of the paint room's room table (game\paint_room_rooms.h): built only when asked for:
//   cmake --build out\fm4 --target fm4_paint_room_rooms_test
//   out\fm4\fm4_paint_room_rooms_test.exe        (exit code 0 = every case passed)
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "game/paint_room_rooms.h"

using namespace fm4::paint_room;

namespace {

int g_failed = 0;

void Expect(const char* what, bool got, bool want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got %d, want %d\n", what, got, want);
}

bool Same(const char* a, const char* b) { return (!a && !b) || (a && b && std::strcmp(a, b) == 0); }




constexpr uint32_t kStudio = 1u << kPhotoStudio;


}  // namespace

int main() {
  // Saved picks 0-7 keep their meaning (the table as built, the Photo Studio added).
  const Room before[] = {{"THE SPOTLIGHT", "Homespace13"},      {"THE HANGAR", "Homespace03"},
                         {"THE WAREHOUSE", "Homespace20"},      {"TOPGEAR TEST TRACK", "Homespace02"},
                         {"TOPGEAR STUDIO", "Homespace04"},     {"MOUNTAIN PASS", "Homespace07"},
                         {"MY HOMESPACE", nullptr},             {"THE PHOTO STUDIO", "HomeSpace06", "4d53091054720002"}};
  for (int i = 0; i < 8; ++i) {
    Expect(before[i].label, Same(kRooms[i].label, before[i].label) && Same(kRooms[i].folder, before[i].folder) &&
                                Same(kRooms[i].package, before[i].package),
           true);
  }

  // The player's build (the ninth room held for 1.0.0): the Photo Studio the eighth and last room.
  Expect("count 8", kRoomCount == 8, true);
  Expect("photo studio index", kPhotoStudio == 7, true);
  Expect("package", Same(kPhotoStudioPackage, "4d53091054720002"), true);
  for (int r = 0; r < 7; ++r) Expect("FM4's rooms have no package", Packaged(r), false);
  Expect("studio packaged", Packaged(kPhotoStudio), true);
  Expect("default 0xFF", kAllRooms == 0xFF, true);
  Expect("studio installed", OfferedRoom(7, kAllRooms, kStudio), true);
  Expect("studio not installed", OfferedRoom(7, kAllRooms, 0), false);
  Expect("a saved ninth room is not offered", OfferedRoom(8, -1, 0xFFFFFFFFu), false);
  auto Order = [](const char* what, int32_t mask, uint32_t installed, const int* want, int n) {
    const Rows r = OfferedRows(mask, installed);
    bool ok = r.count == n;
    for (int i = 0; ok && i < n; ++i) ok = r.room[i] == want[i];
    Expect(what, ok, true);
  };
  const int all[] = {0, 1, 2, 3, 4, 5, 7, 6};
  Order("all, the studio installed", kAllRooms, kStudio, all, 8);
  const int none[] = {0, 1, 2, 3, 4, 5, 6};
  Order("all, the studio not installed", kAllRooms, 0, none, 7);
  bool every = true;
  for (int32_t mask = 0; every && mask < (1 << kRoomCount); ++mask) {
    for (const uint32_t installed : {0u, kStudio}) {
      const Rows r = OfferedRows(mask, installed);
      bool ok = r.count >= 1 && r.room[0] == 0;
      for (int i = 0; ok && i < r.count; ++i) {
        ok = (r.room[i] != kMyHomespace || i == r.count - 1) && OfferedRoom(r.room[i], mask, installed) &&
             kRooms[r.room[i]].label != nullptr;
      }
      if (!ok) every = false;
    }
  }
  Expect("every mask: my homespace last, every row a room with a label", every, true);


















































































  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all cases passed\n");
  return 0;
}
