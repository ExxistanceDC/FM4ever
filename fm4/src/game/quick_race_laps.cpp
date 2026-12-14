// The number of laps chosen in Quick Race
// and Hot Lap; see quick_race_laps.h.
//
// Guest pieces (default.xex 0.0.4.8,
// own analysis):
//   The game mode: [0x82DC3828] + 0x10 (sub_8251BA08), 5 = ArcadeQuickRace, 6 = ArcadeHotLap (the name table
//                 at 0x82D65770). Both pick their track on the same CTrackSelect.
//   CForzaCommandLineParameters (sub_8237CFD8) + 0x514: a flag under which the track list takes its lap
//                 count from elsewhere (sub_826D1D48, then sub_824C43D8); Quick Race's count is not used
//                 then, so nothing is offered.
//   ForzaUI::CTrackSelect (vtable 0x820277DC, ctor sub_824BCD68):
//     + 0x160     the track list; its part at + 0x6C gives the focused row through its vtable + 0x2C
//                 (as the screen's own X handler reads it, sub_825F6E20 at 0x825F6F04).
//     + 0x164     the list's data source: vtable + 8 (source, row, 0) gives the row; a row's vtable + 0x14
//                 (row, column name) reads an integer column ("id" 0x8200A474, "QuickRaceLapCount"
//                 0x82047670: strings of the game's own).
//     + 0x198     the info panel's LAPS text, a property bound to the scene's text (its set, sub_82360958,
//                 writes the scene element and marks it changed); sub_8299CE08(property, n) sets it to a
//                 number.
//     sub_825EE348 (screen, row)  the focus handler (sub_825F70D8, event 1): fills the info panel; in
//                 mode 5 LAPS is the row's QuickRaceLapCount ("--" for 0), in the other modes "--" (a
//                 string of the Main table, 0x825EE764), and 1 for a track that sub_82486FB0 calls
//                 point-to-point. The row has the QuickRaceLapCount column in every mode (the list's
//                 query, 0x820472E8).
//     sub_825F6E20 (screen, input)  the screen's input (vtable slot 9), every frame it has the controller:
//                 X (0x7E), Y (0x81) and B (0x45) through the screen's matcher (vtable + 0xAC), the rest to
//                 the list (+ 0x160, vtable + 0x30: left / right, LB / RB a page), then the shared tail
//                 sub_8252F1A0, which reads LT (0x72) without consuming it for the Message Center (online
//                 only, as on the paint screens, paint_room.cpp). Taken here with consume first, so LT is
//                 the LAPS dialog's.
//     The help bar: vtable + 0xB0 (sub_82520500) gives it, as on the paint screens; the front end's bar
//                 (100_p_pre_backgroundmain.fbf) has seven places; the track select's own items are A, B and
//                 one more (sub_825EDCC0), so LT fits.
//   sub_82486FB0 (track id)  true for RibbonConfiguration 2, 3, 4 (point-to-point, drag, soccer): the game's
//                 query "SELECT RibbonConfiguration FROM Tracks WHERE id=%d" (0x8201F4FC), read again here the same
//                 way for a one-run track in Quick Race (a point-to-point track gets the GRID row). The
//                 track list's own query (0x820472E8) has no RibbonConfiguration column. Every active
//                 point-to-point track of the disc (ids 72-91) has 16 grid slots (StartGridPositions, 98-108 m
//                 back), the ported stages 16 too.
//   sub_8248DF10 (track id, r4, r5, r6, laps r7, r8, ...)  the quick-race builder (its only caller
//                 sub_824D7D08, modes 1, 2, 5, 0x22, with the count read from Tracks.QuickRaceLapCount):
//                 the request's laps (+ 0x2C4) are 1 for a point-to-point track, else r7 (0 leaves it unset).
//   sub_8248BA28 (track id, r4, laps r5, r6, r7, r9, f1)  the hot-lap builder (sub_824D7D08, modes 6 and
//                 0x21). Its race-start request (frame + 0x50, the quick-race one's layout) takes the end
//                 condition at + 0x240 and its count at + 0x244: 1 and the laps for a point-to-point track
//                 (one run) or when r5 is not 0, else left 0. sub_824D7D08 passes r5 = 0, except under the
//                 command-line flag + 0x514, where a list at [[0x82DC3828] + 0x988] + 0x44 gives a count
//                 per track (a demo's). sub_8248C5B8 makes the end condition from + 0x240: 0
//                 CUnendingEndCondition (Hot Lap on a circuit: laps until the player quits), 1
//                 CNumLapsEndCondition (sub_8247F5C0(laps, point-to-point); vtable 0x8201EDA4: what a race
//                 and a point-to-point Hot Lap end by), 2 CTimeEndCondition, the others for other events.
//                 So a count in r5 ends a circuit's Hot Lap after that many laps the way a point-to-point
//                 Hot Lap ends. Left at 0 (Hot Lap's UNLIMITED, the DEFAULT) it is the 360's endless
//                 session.
//   The LAPS text's "--": the focus handler writes a Main-table string through sub_82360908(screen +
//                 0x198, TRef*) at 0x825EE764-0x825EE794; FM4ever writes "--" back the same way after a number.
#include "game/quick_race_laps.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/host_input.h"
#include "app/laps_dialog.h"
#include "game/grid_size.h"
#include "game/guest_call.h"
#include "game/lt_gate.h"
#include "game/offline_achievements.h"
#include "game/quick_race_laps_choices.h"

REX_EXTERN(__imp__sub_825EE348);
REX_EXTERN(__imp__sub_825F6E20);
REX_EXTERN(__imp__sub_8248DF10);
REX_EXTERN(__imp__sub_8248BA28);
REX_EXTERN(sub_8237CFD8);  // CForzaCommandLineParameters
REX_EXTERN(sub_82486FB0);  // point-to-point / drag / soccer track (track id)
REX_EXTERN(sub_8299CE08);  // a text property set to a number (property, n)
REX_EXTERN(sub_82360908);  // a text property set to a string (property, TRef*)
REX_EXTERN(sub_822D0AC8);  // a menu action read (input, context, action, consume)
REX_EXTERN(sub_8263F978);  // help bar: add an item (bar, kind, TRef* label)
REX_EXTERN(sub_82675388);  // CDynamicListDataSource: erase item (source, index)

namespace {

using fm4::guest::Guest;
using fm4::guest::Load32;

constexpr uint32_t kFrontEnd = 0x82DC3828, kGameMode = 0x10;
constexpr uint32_t kModeQuickRace = 5, kModeHotLap = 6;
constexpr uint32_t kCommandLineFlag = 0x514;
constexpr uint32_t kList = 0x160, kListPart = 0x6C, kListFocus = 0x2C;
constexpr uint32_t kSource = 0x164, kSourceRow = 8, kRowInt = 0x14;
constexpr uint32_t kLapsText = 0x198;
constexpr uint32_t kIdName = 0x8200A474, kLapCountName = 0x82047670;
constexpr uint32_t kMenus = 8, kActionLT = 0x72;
constexpr uint32_t kGetBar = 0xB0;
constexpr uint32_t kBarSource = 0x13C, kBarList = 0x6C, kListRefresh = 0x28;
constexpr uint32_t kSourceBegin = 0x18, kSourceEnd = 0x1C;
constexpr uint32_t kItemSize = 0x38, kItemKind = 8, kItemLabel = 0xC;
constexpr uint32_t kKindLT = 6;
constexpr uint32_t kBarPlaces = 7;

bool Plausible(uint32_t p) { return p >= 0x00100000u && p < 0xE0000000u && !(p & 3); }

// The game mode when it is Quick Race or Hot Lap with the tracks' own lap counts in use, else 0.
uint32_t LapsMode(Guest& g) {
  const uint32_t front = Load32(g.base(), kFrontEnd);
  if (!Plausible(front)) return 0;
  const uint32_t mode = Load32(g.base(), front + kGameMode);
  if (mode != kModeQuickRace && mode != kModeHotLap) return 0;
  const uint32_t params = g.Call(sub_8237CFD8, {});
  return Plausible(params) && g.base()[params + kCommandLineFlag] == 0 ? mode : 0;
}

const char* ModeName(uint32_t mode) { return mode == kModeHotLap ? "Hot Lap" : "Quick Race"; }

// The focused track (game thread).
struct Focus {
  uint32_t screen = 0;
  uint32_t row = 0xFFFFFFFFu;
  int track = -1;
  int own = 0;           // its QuickRaceLapCount
  bool circuit = false;  // laps can be chosen (a circuit with a count)
  bool hot_lap = false;  // Hot Lap: UNLIMITED offered and the DEFAULT
  fm4::quick_race_laps::Rows rows = fm4::quick_race_laps::Rows::kNone;  // the dialog's rows here
} g_focus;

// Tracks.RibbonConfiguration of the one-run tracks seen (game thread), read once each.
std::unordered_map<int, int> g_ribbons;

// The choice (game thread): `g_chosen` laps on track `g_chosen_track`; 0 = the mode's DEFAULT (Quick Race the
// track's own count, Hot Lap UNLIMITED). `g_chosen_grid` the Quick Race field on that track:
// 0 = GRID SIZE's, else 2-16 cars (the dialog's NUMBER OF OPPONENTS plus the player).
int g_chosen_track = -1;
uint32_t g_chosen_mode = 0;  // the game mode the choice was made in
int g_chosen = 0;
int g_chosen_grid = 0;

// The dialog's answer, carried out on the game's thread.
std::mutex g_mutex;
int g_kept = -1;  // -1: none; 0 (kUnlimited): Hot Lap's UNLIMITED
int g_kept_grid = -1;  // -1: no GRID row
std::atomic<bool> g_dialog_open{false};
std::atomic<bool> g_dialog_closed{false};  // closed since the last track-select frame
fm4::LtGate g_lt_gate;                     // game thread
int g_dialog_track = -1;  // game thread
uint32_t g_label = 0;     // the bar item's text, one reference kept for good (game thread)

void SetLapsText(Guest& g, uint32_t screen, int laps) {
  g.Call(sub_8299CE08, {screen + kLapsText, uint32_t(laps)});
  g.Reset();
}

// The LAPS text back to "--", as the game writes it for a circuit's Hot Lap (UNLIMITED chosen after a
// number).
void SetLapsDashes(Guest& g, uint32_t screen) {
  const uint32_t text = g.String("--");
  if (!text) return;
  g.Call(sub_82360908, {screen + kLapsText, g.Slot(text)});
  g.Reset();
  g.Release(text);
  g.Reset();
}

// Reads row `row` of the screen's track list into g_focus. A move to another track drops the choice;
// on the chosen track the LAPS text shows the chosen count (`fix_text`: the game has just written its own; in Hot
// Lap that is "--", UNLIMITED, the DEFAULT there).
void Refresh(Guest& g, uint32_t mode, uint32_t screen, uint32_t row, bool fix_text) {
  g_focus = Focus{};
  g_focus.screen = screen;
  g_focus.row = row;
  const uint32_t source = Load32(g.base(), screen + kSource);
  if (!Plausible(source)) return;
  const uint32_t item = g.CallVirtual(source, kSourceRow, {source, row, 0});
  if (!Plausible(item)) return;
  const int track = int(g.CallVirtual(item, kRowInt, {item, kIdName}));
  const int own = int(g.CallVirtual(item, kRowInt, {item, kLapCountName}));
  const bool one_run = (g.Call(sub_82486FB0, {uint32_t(track)}) & 0xFF) != 0;
  g.Reset();
  g_focus.track = track;
  g_focus.own = own;
  g_focus.circuit = own > 0 && !one_run;
  g_focus.hot_lap = mode == kModeHotLap;
  // A one-run track in Quick Race: its RibbonConfiguration (sub_82486FB0's own query), so a point-to-point one (2)
  // gets the GRID row and drag (3) / soccer (4) nothing.
  int ribbon = -1;
  if (one_run && mode == kModeQuickRace && track >= 0) {
    const auto found = g_ribbons.find(track);
    if (found != g_ribbons.end()) {
      ribbon = found->second;
    } else {
      ribbon = fm4::offline_achievements::TrackColumnOf(g, uint32_t(track), "RibbonConfiguration");
      g.Reset();
      if (g_ribbons.size() > 4096) g_ribbons.clear();
      if (ribbon >= 0) g_ribbons[track] = ribbon;
    }
  }
  g_focus.rows = fm4::quick_race_laps::RowsFor(mode == kModeQuickRace, g_focus.circuit, ribbon);
  // Another track, or the other mode on the same one (their DEFAULTs differ), drops the choice.
  if (track != g_chosen_track || mode != g_chosen_mode) {
    if (g_chosen > 0 || g_chosen_grid > 0) {
      REXLOG_INFO("[quick race laps] {} on another track ({}): back to {}, grid GRID SIZE's", ModeName(mode), track,
                  g_focus.hot_lap ? std::string("unlimited laps") : std::to_string(own) + " laps, its own");
    }
    g_chosen_track = track;
    g_chosen_mode = mode;
    g_chosen = 0;
    g_chosen_grid = 0;
  }
  if (!fix_text || !g_focus.circuit) return;
  if (g_chosen > 0) SetLapsText(g, screen, g_chosen);
}

void CarryOut(Guest& g, uint32_t screen) {
  int laps, grid;
  {
    std::lock_guard lock(g_mutex);
    laps = g_kept;
    grid = g_kept_grid;
    g_kept = -1;
    g_kept_grid = -1;
  }
  if (laps < 0) return;
  using fm4::quick_race_laps::Rows;
  if (g_focus.screen != screen || g_focus.track != g_dialog_track || g_focus.rows == Rows::kNone) return;
  g_chosen_track = g_focus.track;
  // GRID SIZE's own number kept: no override (the setting applies, as for a row never touched).
  if (grid >= 0) g_chosen_grid = fm4::quick_race_laps::KeptGrid(grid, fm4::grid_size::SettingCars());
  if (g_focus.rows == Rows::kGridOnly) {
    // A point-to-point track: its one run as the game has it (the builder's laps untouched), the field only.
    g_chosen = 0;
    REXLOG_INFO("[quick race laps] point-to-point track {}: grid {}", g_focus.track,
                g_chosen_grid ? std::to_string(g_chosen_grid) + " cars" : "GRID SIZE's");
    return;
  }
  // Hot Lap: UNLIMITED is its DEFAULT, so the track's own count kept there is held as a choice.
  const bool unlimited = g_focus.hot_lap;
  g_chosen = fm4::quick_race_laps::Chosen(laps, g_focus.own, unlimited);
  if (unlimited && laps == fm4::quick_race_laps::kUnlimited) {
    SetLapsDashes(g, screen);
    REXLOG_INFO("[quick race laps] Hot Lap track {}: unlimited laps (the default)", g_focus.track);
    return;
  }
  SetLapsText(g, screen, laps);
  REXLOG_INFO("[quick race laps] track {}: {} laps{}, grid {}", g_focus.track, laps,
              g_chosen ? "" : " (the track's own)", g_chosen_grid ? std::to_string(g_chosen_grid) + " cars" : "GRID SIZE's");
}

// FM4ever's LT item's index in the bar's list, -1 if none; `count` the bar's items.
int FindItem(const uint8_t* base, uint32_t source, uint32_t* count) {
  *count = 0;
  const uint32_t begin = Load32(base, source + kSourceBegin), end = Load32(base, source + kSourceEnd);
  if (!Plausible(begin) || end < begin || end - begin > 16 * kItemSize) return -1;
  *count = (end - begin) / kItemSize;
  for (uint32_t i = 0; i < *count; ++i) {
    const uint32_t item = begin + i * kItemSize;
    if (Load32(base, item + kItemKind) == kKindLT && Load32(base, item + kItemLabel) == g_label) return int(i);
  }
  return -1;
}

// Puts LT RACE SETTINGS on the screen's bar or takes it off (the label LAPS earlier).
// The game lays the bar out from its measured text, right-aligned to x 1215: the
// longer label starts the bar about 70 units further left (the A button near x 555,
// was 625; SELECT EVENT's bar reaches x 517), and on a wide frame the whole prompt
// row moves together (renderer\exec\dealership_layout.h, prompt_right_from).
void BarItem(Guest& g, uint32_t screen, bool want) {
  if (!want && !g_label) return;
  uint8_t* base = g.base();
  const uint32_t bar = g.CallVirtual(screen, kGetBar, {screen});
  if (!Plausible(bar)) return;
  const uint32_t source = Load32(base, bar + kBarSource);
  if (!Plausible(source)) return;
  if (want && !g_label) g_label = g.String("RACE SETTINGS");
  if (!g_label) return;
  uint32_t count = 0;
  const int index = FindItem(base, source, &count);
  if (want == (index >= 0)) return;
  if (want && count >= kBarPlaces) return;  // no place left on the bar
  if (want) {
    g.Call(sub_8263F978, {bar, kKindLT, g.Slot(g_label)});  // the item takes its own reference
  } else {
    g.Call(sub_82675388, {source, uint32_t(index)});
  }
  g.Reset();
  g.CallVirtual(bar + kBarList, kListRefresh, {bar + kBarList});
}

// The track select has the controller this frame (before the game's own input).
void OnTrackSelectInput(PPCContext& ctx, uint8_t* base) {
  const uint32_t screen = ctx.r3.u32, input = ctx.r4.u32;
  if (!Plausible(screen)) return;
  Guest g(ctx, base);
  const uint32_t mode = LapsMode(g);
  if (!mode) {
    if (g_focus.screen == screen) g_focus = Focus{};
    BarItem(g, screen, false);
    return;
  }
  // The focused row, read as the screen's own X handler reads it (the focus handler fills g_focus as
  // the focus moves; this catches a screen whose first focus came before any).
  const uint32_t list = Load32(base, screen + kList);
  if (Plausible(list)) {
    const uint32_t row = g.CallVirtual(list + kListPart, kListFocus, {list + kListPart});
    if (g_focus.screen != screen || g_focus.row != row) Refresh(g, mode, screen, row, true);
  }
  CarryOut(g, screen);
  if (g_dialog_open.load()) return;
  if (g_dialog_closed.exchange(false)) g_lt_gate.Closed();
  using fm4::quick_race_laps::Rows;
  const bool offer = g_focus.screen == screen && g_focus.rows != Rows::kNone;
  BarItem(g, screen, offer);
  fm4::host_input::PadState pads;
  const bool held = fm4::host_input::ReadPads(&pads) && pads.left_trigger > fm4::kLtGateHeld;
  // LT is read (and consumed) where the dialog is offered even while the gate waits for its release, so an LT
  // still held from the dialog reaches nothing else either.
  const bool pressed = offer && Plausible(input) && g.Call(sub_822D0AC8, {input, kMenus, kActionLT, 1});
  if (!g_lt_gate.Update(held, pressed)) return;
  const bool same = g_chosen_track == g_focus.track;
  // A point-to-point track (GRID only): LAPS shown at its one run.
  const bool laps_fixed = g_focus.rows == Rows::kGridOnly;
  const int own = laps_fixed ? 1 : g_focus.own;
  // Hot Lap opens on UNLIMITED, its DEFAULT, when no number is held.
  const bool unlimited = g_focus.hot_lap && !laps_fixed;
  const int current = laps_fixed ? 1 : fm4::quick_race_laps::Opening(same ? g_chosen : 0, g_focus.own, unlimited);
  // GRID only in Quick Race (Hot Lap has no other cars).
  // The row shows the number the race would use: this track's own choice, else GRID SIZE's.
  // Y DEFAULTS puts it back on GRID SIZE's.
  const int chosen_grid = same ? g_chosen_grid : 0;
  const int setting_grid = fm4::grid_size::SettingCars();
  const int grid = g_focus.rows == Rows::kLaps ? -1 : chosen_grid > 0 ? chosen_grid : setting_grid;
  const std::string shown = unlimited && current == 0 ? std::string("unlimited") : std::to_string(current);
  REXLOG_INFO("[quick race laps] {}: LT on track {}: the dialog opens ({} laps{}, its own {}; grid {})",
              ModeName(mode), g_focus.track, shown, laps_fixed ? " fixed: point-to-point" : "", g_focus.own, grid);
  g_dialog_track = g_focus.track;
  g_dialog_open = true;
  fm4::laps_dialog::Open(own, current, grid, laps_fixed, setting_grid, unlimited);
}

}  // namespace

// The track list's focus handler: the info panel filled, then the LAPS text follows the choice.
REX_HOOK_RAW(sub_825EE348) {
  const uint32_t screen = ctx.r3.u32, row = ctx.r4.u32;
  __imp__sub_825EE348(ctx, base);
  if (!Plausible(screen)) return;
  Guest g(ctx, base);
  const uint32_t mode = LapsMode(g);
  if (!mode) return;
  Refresh(g, mode, screen, row, true);
}

REX_HOOK_RAW(sub_825F6E20) {
  OnTrackSelectInput(ctx, base);
  __imp__sub_825F6E20(ctx, base);
}

// The quick-race builder: in Quick Race, the chosen count and GRID field for the track they were chosen on.
// ENHANCEMENTS > GRID SIZE (game\grid_size.cpp) sets its AI count (r5) here too, or the dialog's
// GRID field in its place.
REX_HOOK_RAW(sub_8248DF10) {
  const int track = int(ctx.r3.u32);
  int field = 0;
  if ((g_chosen > 0 || g_chosen_grid > 0) && track == g_chosen_track) {
    Guest g(ctx, base);
    if (LapsMode(g) == kModeQuickRace) {
      if (g_chosen > 0) {
        REXLOG_INFO("[quick race laps] race on track {}: {} laps (its own {})", track, g_chosen, int(ctx.r7.u32));
        ctx.r7.u64 = uint32_t(g_chosen);
      }
      field = g_chosen_grid;
    }
  }
  fm4::grid_size::OnQuickRaceBuild(ctx, base, field);
  __imp__sub_8248DF10(ctx, base);
}

// The hot-lap builder: in Hot Lap on a circuit, the count chosen for the track it was chosen on, so the session
// ends after them as a point-to-point Hot Lap ends after its run. Nothing chosen - UNLIMITED, the
// DEFAULT (GitHub issue 52: the 360's Hot Lap) - passes no count: the game's own endless session. A
// count the game passes itself (r5, a demo's list) stays.
REX_HOOK_RAW(sub_8248BA28) {
  const int track = int(ctx.r3.u32);
  if (ctx.r5.u32 == 0) {
    Guest g(ctx, base);
    if (LapsMode(g) == kModeHotLap) {
      const int laps = fm4::quick_race_laps::HotLapCount(track == g_chosen_track ? g_chosen : 0);
      if (laps > 0) {
        REXLOG_INFO("[quick race laps] Hot Lap on track {}: {} laps", track, laps);
        ctx.r5.u64 = uint32_t(laps);
      } else {
        REXLOG_INFO("[quick race laps] Hot Lap on track {}: no count passed (a circuit's unlimited laps; a "
                    "point-to-point track's one run)", track);
      }
    }
  }
  __imp__sub_8248BA28(ctx, base);
}

namespace fm4::quick_race_laps {

void Keep(int laps, int grid) {
  std::lock_guard lock(g_mutex);
  g_kept = laps;
  g_kept_grid = grid;
}

void DialogClosed() {
  g_dialog_closed = true;
  g_dialog_open = false;
}

}  // namespace fm4::quick_race_laps
