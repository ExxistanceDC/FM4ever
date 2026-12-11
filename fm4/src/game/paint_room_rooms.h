// The paint room's rooms (game\paint_room.cpp): the list's table and which of them it offers.
// Header-only so the unit test (paint_room_rooms_test.cpp) reads the same table.
//
// Every homespace of FM4ever's own (scripts\data\homespaces.json, a room with a
// package of its own) is a row here, with its folder and package: the list offers it
// only where that package is installed. Stops when a released room of the registry
// has no row (or another folder or package), so a new room cannot ship without one.
#pragma once

#include <cstdint>

namespace fm4::paint_room {

struct Room {
  const char* label;
  const char* folder;             // null: the player's homespace
  const char* package = nullptr;  // FM4ever's own rooms: their content package; offered only when it is installed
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
    // FM4ever's own rooms, each in its own content package. The folder as the database writes it
    // (Tracks.MediaName), so with the room as the career's homespace too the loader finds the same name and nothing
    // reloads at the paint shop's door.
    {"THE PHOTO STUDIO", "HomeSpace06", "4d53091054720002"},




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
static_assert(kRoomCount <= 31, "a room is a bit of fm4_paint_room_rooms and of the installed set");
// fm4_paint_room_rooms' default: every room.
inline constexpr int32_t kAllRooms = (1 << kRoomCount) - 1;

// Whether room `room` is one of FM4ever's own (it has a package).
constexpr bool Packaged(int room) { return room >= 0 && room < kRoomCount && kRooms[room].package != nullptr; }

// Whether the list offers room `room`: The Spotlight always; another when its bit is set in `mask`
// (fm4_paint_room_rooms), and FM4ever's own rooms only when their bit is set in `installed` (one bit per room index:
// its package installed).
constexpr bool OfferedRoom(int room, int32_t mask, uint32_t installed) {
  if (room == 0) return true;
  if (room < 0 || room >= kRoomCount || !((mask >> room) & 1)) return false;
  return !Packaged(room) || ((installed >> room) & 1u);
}

// The list's rows top to bottom: the saved index (fm4_paint_room's value) of each offered room, in kDisplayOrder.
struct Rows {
  int room[kRoomCount] = {};
  int count = 0;
};
constexpr Rows OfferedRows(int32_t mask, uint32_t installed) {
  Rows r;
  for (const int room : kDisplayOrder) {
    if (OfferedRoom(room, mask, installed)) r.room[r.count++] = room;
  }
  return r;
}

}  // namespace fm4::paint_room
