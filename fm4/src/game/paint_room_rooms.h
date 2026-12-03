// The paint room's rooms (game\paint_room.cpp): the list's table and which of them it offers.
// Header-only so the unit test (paint_room_rooms_test.cpp) reads the same table.
#pragma once

#include <cstdint>

namespace fm4::paint_room {

struct Room {
  const char* label;
  const char* folder;  // null: the player's homespace
};

// fm4_paint_room's values are the indices: a saved pick keeps its meaning, so rooms are only ever added at the end.
inline constexpr const char* kSpotlightFolder = "Homespace13";
inline constexpr Room kRooms[] = {
    {"THE SPOTLIGHT", kSpotlightFolder},
    {"THE HANGAR", "Homespace03"},
    {"THE WAREHOUSE", "Homespace20"},
    {"TOPGEAR TEST TRACK", "Homespace02"},
    {"TOPGEAR STUDIO", "Homespace04"},
    {"MOUNTAIN PASS", "Homespace07"},
    {"MY HOMESPACE", nullptr},
    // FM4ever's own room, in its own content package: offered only where that package is installed. The
    // folder as the database writes it (Tracks.MediaName), so with the Photo Studio as the career's homespace too
    // the loader finds the same name and nothing reloads at the paint shop's door.
    {"THE PHOTO STUDIO", "HomeSpace06"},
};
inline constexpr int kRoomCount = int(sizeof(kRooms) / sizeof(kRooms[0]));
inline constexpr int kPhotoStudio = 7;
inline constexpr const char* kPhotoStudioPackage = "4d53091054720002";
// The order the list shows the rooms in (indices into kRooms): MY
// HOMESPACE always last, the rooms added later just above it. Display
// only: a row carries its index, which is what fm4_paint_room keeps.
inline constexpr int kMyHomespace = 6;
inline constexpr int kDisplayOrder[] = {0, 1, 2, 3, 4, 5, kPhotoStudio, kMyHomespace};
static_assert(sizeof(kDisplayOrder) / sizeof(kDisplayOrder[0]) == kRoomCount, "every room once in the display order");
// fm4_paint_room_rooms' default: every room.
inline constexpr int32_t kAllRooms = (1 << kRoomCount) - 1;

// Whether the list offers room `room`: The Spotlight always; another when its bit is set in `mask`
// (fm4_paint_room_rooms), and the Photo Studio only with its package installed.
constexpr bool OfferedRoom(int room, int32_t mask, bool photo_studio_installed) {
  if (room == 0) return true;
  if (room < 0 || room >= kRoomCount || !((mask >> room) & 1)) return false;
  return room != kPhotoStudio || photo_studio_installed;
}

// The list's rows top to bottom: the saved index (fm4_paint_room's value) of each offered room, in kDisplayOrder.
struct Rows {
  int room[kRoomCount] = {};
  int count = 0;
};
constexpr Rows OfferedRows(int32_t mask, bool photo_studio_installed) {
  Rows r;
  for (const int room : kDisplayOrder) {
    if (OfferedRoom(room, mask, photo_studio_installed)) r.room[r.count++] = room;
  }
  return r;
}

}  // namespace fm4::paint_room
