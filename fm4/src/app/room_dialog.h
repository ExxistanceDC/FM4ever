// The paint room's ROOM list: LT on a paint screen
// opens it over the game, in the look of the game's own pop-ups (app\popup_look.h) - a title, the
// rooms, the selected one on the game's red-edged bar, A SELECT and B CANCEL. The room behind it changes as the cursor rests on a row; A keeps it (saved in
// fm4.user.toml as fm4_paint_room), B goes back to the room shown before. The game's pad is blocked while it
// shows. game\paint_room.cpp carries the changes out on the game's thread.
#pragma once

namespace rex::ui {
class WindowedAppContext;
}

namespace fm4::room_dialog {

// ReXApp::OnPostSetup: the app context the list is opened on.
void Initialize(rex::ui::WindowedAppContext* context);

// Opens the list with room `kept` (fm4_paint_room's value) selected (any thread); does nothing while it
// shows. When it cannot open, game\paint_room is told the list has gone.
void Open(int kept);

}  // namespace fm4::room_dialog
