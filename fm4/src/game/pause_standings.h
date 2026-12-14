// The pause menu's standings with more than 12 drivers (ENHANCEMENTS > GRID SIZE): all of
// them in the list, scrolled with the right stick (the keyboard's I / K, the menus' right
// stick) or the mouse wheel while the pause menu keeps its buttons, the game's own scroll
// marker following, opened on the player's own row. 12 drivers or fewer, multi-class and
// split screen: the game's own. Also the pre-race STARTING GRID's rows past its grey
// lines with 15 or 16 cars, and its scroll marker. See pause_standings.cpp.
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace rex::ui {
class Window;
}

namespace fm4::pause_standings {

// The game's window (UI thread, once): the mouse wheel reaches the standings through it.
void Install(rex::ui::Window* window);

// The pre-race STARTING GRID's list (0: none), made (game thread): its two row slots outside its view are cleared
// now and after each refresh of a list (`list`, game thread) while it has more rows than it shows.
void OnGridMade(PPCContext& ctx, uint8_t* base, uint32_t list);
void OnListRefreshed(PPCContext& ctx, uint8_t* base, uint32_t list);
// The STARTING GRID screen has the controller (its input, every frame; game thread): with more rows than it shows,
// its scroll marker is drawn beside the list (app\grid_scroll_bar.h; the follow-up).
void OnGridScreenInput(PPCContext& ctx, uint8_t* base, uint32_t screen);
// A results screen's list (0: none; `which` 0 / 1, its two screens), made (game thread).
void SetResultsList(int which, uint32_t list);
// Whether scroll bar `bar` goes straight to its place (the scrolling standings' and, above 12 rows, the results'
// markers). Game thread.
bool SnapsMarker(const uint8_t* base, uint32_t bar);

}  // namespace fm4::pause_standings
