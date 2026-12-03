// The paint room's room: LT ROOM on the paint screens' button bars opens a list of rooms
// (app\room_dialog.cpp); the room around the car changes as the list's cursor moves, A keeps it, B goes
// back to the room shown before. The pick is kept in fm4.user.toml (fm4_paint_room) and applied each
// time the paint room is entered. THE SPOTLIGHT (the default) is the Xbox 360's room and writes nothing.
// A change of room is seen as one crossfade from the old room's last frame to the new room, settled.
// See paint_room.cpp.
#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

namespace fm4::paint_room {

// The content store's packages folder (<user data>\0000000000000000\<title>\00000002), where the Photo Studio's
// package is looked for (it is offered only when installed). Called once at start.
void Initialize(const std::filesystem::path& content_packages);

// The rooms the list offers, in its order (the ones fm4_paint_room_rooms leaves in). Any thread.
struct Entry {
  int room;           // the room's number (fm4_paint_room's value)
  const char* label;  // as the list shows it
};
std::vector<Entry> Offered();

// The room kept now (fm4_paint_room; an offered one, else 0 = THE SPOTLIGHT). Any thread.
int Kept();

// From the list (any thread; carried out by the game's thread at its next paint-screen frame):
// show room `room` now, not kept yet.
void Preview(int room);
// Keep room `room` (shown at once if it is not yet) - fm4_paint_room is set and saved by the caller.
void Keep(int room);
// Back to the room shown before the list opened, the kept pick unchanged.
void Cancel();
// The list has gone (any thread).
void ListClosed();

// The room change seen (renderer\exec\scene_hold.h): the old room's last frame stays on screen
// while the game loads the next room, the menus and the list live over it, until the new room has
// loaded and its picture has stopped changing; then it fades into the new room. Asked by the
// renderer once per frame (command processor thread).
struct HoldRequest {
  bool hold = false;     // keep the held picture over the scene (take one first)
  bool measure = false;  // measure the live scene under it
  float fade_seconds = 0.35f;
  bool prepare = false;  // the paint screens are up: keep the hold's textures ready
};
HoldRequest SceneHold();
// The renderer's report (command processor thread): pictures taken so far, and a measurement's 4 x 4
// cells (R, G, B each; null: none this time).
void OnSceneHold(uint32_t pictures, const float* cells);

}  // namespace fm4::paint_room
