// Unit test of the paint room's room table (game\paint_room_rooms.h): built only when asked for:
//   cmake --build out\fm4 --target fm4_paint_room_rooms_test
//   out\fm4\fm4_paint_room_rooms_test.exe        (exit code 0 = every case passed)
#include <cstdio>
#include <cstring>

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

}  // namespace

int main() {
  // Saved picks 0-6 keep their meaning (the table as built).
  const Room before[] = {{"THE SPOTLIGHT", "Homespace13"},      {"THE HANGAR", "Homespace03"},
                         {"THE WAREHOUSE", "Homespace20"},      {"TOPGEAR TEST TRACK", "Homespace02"},
                         {"TOPGEAR STUDIO", "Homespace04"},     {"MOUNTAIN PASS", "Homespace07"},
                         {"MY HOMESPACE", nullptr}};
  for (int i = 0; i < 7; ++i) {
    Expect(before[i].label, Same(kRooms[i].label, before[i].label) && Same(kRooms[i].folder, before[i].folder),
           true);
  }
  // The Photo Studio is the eighth, its folder as the database writes it.
  Expect("count 8", kRoomCount == 8, true);
  Expect("photo studio index", kPhotoStudio == 7, true);
  Expect("photo studio label", Same(kRooms[7].label, "THE PHOTO STUDIO"), true);
  Expect("photo studio folder", Same(kRooms[7].folder, "HomeSpace06"), true);
  Expect("package", Same(kPhotoStudioPackage, "4d53091054720002"), true);

  // The default offers every room; the Photo Studio only with its package.
  Expect("default has the studio's bit", (kAllRooms >> 7) & 1, true);
  Expect("default 0xFF", kAllRooms == 0xFF, true);
  for (int r = 0; r < 7; ++r) Expect("default offers 0-6", OfferedRoom(r, kAllRooms, false), true);
  Expect("studio installed", OfferedRoom(7, kAllRooms, true), true);
  Expect("studio not installed", OfferedRoom(7, kAllRooms, false), false);
  // The old default mask (0x7F, before the eighth room) leaves it out.
  Expect("old mask", OfferedRoom(7, 0x7F, true), false);
  // The Spotlight always; others by their bit; out of range never.
  Expect("spotlight with mask 0", OfferedRoom(0, 0, false), true);
  Expect("hangar off", OfferedRoom(1, 0xFD, false), false);
  Expect("hangar on", OfferedRoom(1, 0x02, false), true);
  Expect("-1", OfferedRoom(-1, kAllRooms, true), false);
  Expect("8", OfferedRoom(8, -1, true), false);

  // The list's order: MY HOMESPACE always the last row, the Photo Studio just above it;
  // every row's saved index names the same room as before (the dialog previews and keeps a row's index).
  auto Order = [](const char* what, int32_t mask, bool installed, const int* want, int n) {
    const Rows r = OfferedRows(mask, installed);
    bool ok = r.count == n;
    for (int i = 0; ok && i < n; ++i) ok = r.room[i] == want[i];
    Expect(what, ok, true);
  };
  const int all[] = {0, 1, 2, 3, 4, 5, 7, 6};
  Order("all, installed", kAllRooms, true, all, 8);
  const int no_studio[] = {0, 1, 2, 3, 4, 5, 6};
  Order("all, studio not installed", kAllRooms, false, no_studio, 7);
  const int some[] = {0, 2, 7, 6};
  Order("mask 0xC5, installed", 0xC5, true, some, 4);
  const int no_mine[] = {0, 3, 7};
  Order("mask 0x89 (no my homespace)", 0x89, true, no_mine, 3);
  const int only_spot[] = {0};
  Order("mask 0", 0, true, only_spot, 1);
  // Each row's label is its saved index's room, and MY HOMESPACE (index 6) is last whenever offered.
  for (int32_t mask = 0; mask < 256; ++mask) {
    for (int installed = 0; installed < 2; ++installed) {
      const Rows r = OfferedRows(mask, installed != 0);
      bool ok = r.count >= 1 && r.room[0] == 0;
      for (int i = 0; ok && i < r.count; ++i) {
        ok = (r.room[i] != kMyHomespace || i == r.count - 1) &&
             OfferedRoom(r.room[i], mask, installed != 0);
      }
      int offered = 0;
      for (int room = 0; room < kRoomCount; ++room) offered += OfferedRoom(room, mask, installed != 0);
      if (!ok || offered != r.count) {
        Expect("every mask: my homespace last, every offered room once", false, true);
        mask = 256;
        break;
      }
    }
  }
  Expect("label of row 6 (all)", Same(kRooms[OfferedRows(kAllRooms, true).room[6]].label, "THE PHOTO STUDIO"), true);
  Expect("label of row 7 (all)", Same(kRooms[OfferedRows(kAllRooms, true).room[7]].label, "MY HOMESPACE"), true);

  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all cases passed\n");
  return 0;
}
