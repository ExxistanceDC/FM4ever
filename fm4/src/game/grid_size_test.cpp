// Unit test of ENHANCEMENTS > GRID SIZE's rules (game\grid_size_rules.h): built only when asked for,
// then run:
//   cmake --build out\fm4 --target fm4_grid_size_test
//   out\fm4\fm4_grid_size_test.exe        (exit code 0 = every case passed)
#include <cstdio>
#include <string>

#include "app/grid_scroll_bar_layout.h"
#include "game/grid_size_rules.h"

using namespace fm4::grid_size;

namespace {

int g_failed = 0;

void Expect(const char* what, long long got, long long want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s: got %lld, want %lld\n", what, got, want);
}

void ExpectText(const char* what, const std::string& got, const std::string& want) {
  if (got == want) return;
  ++g_failed;
  std::printf("FAIL %s:\n  got  %s\n  want %s\n", what, got.c_str(), want.c_str());
}

}  // namespace

int main() {
  // The setting: 12 (the default), 0 and anything under 13 is the Xbox 360's; 13-16 as set; more is 16.
  Expect("0", FieldCars(0), 0);
  Expect("12", FieldCars(12), 0);
  Expect("14", FieldCars(14), 14);
  Expect("-3", FieldCars(-3), 0);
  Expect("13", FieldCars(13), 13);
  Expect("16", FieldCars(16), 16);
  Expect("24", FieldCars(24), 16);

  // Quick Race (mode 5) gets the field's AI; other modes and ORIGINAL keep the game's count.
  Expect("Quick Race, 16 cars", QuickRaceAi(kModeQuickRace, 11, 16), 15);
  Expect("Quick Race, 13 cars", QuickRaceAi(kModeQuickRace, 11, 13), 12);
  Expect("Quick Race, 12 (the Xbox 360's)", QuickRaceAi(kModeQuickRace, 11, 0), 11);
  Expect("an early mode's 7", QuickRaceAi(2, 7, 16), 7);
  Expect("a Kinect mode", QuickRaceAi(0x22, 7, 16), 7);
  Expect("never lowered", QuickRaceAi(kModeQuickRace, 15, 13), 15);

  // Quick Race's own GRID choice: 2-16 sets the field exactly, DEFAULT leaves it to the setting.
  Expect("chosen 14, setting 12", QuickRaceAiChosen(kModeQuickRace, 11, 0, 14), 13);
  Expect("chosen 16, setting 12", QuickRaceAiChosen(kModeQuickRace, 11, 0, 16), 15);
  Expect("chosen 12 under a setting of 16", QuickRaceAiChosen(kModeQuickRace, 11, 16, 12), 11);
  Expect("chosen 13 under a setting of 16", QuickRaceAiChosen(kModeQuickRace, 11, 16, 13), 12);
  Expect("DEFAULT, setting 15", QuickRaceAiChosen(kModeQuickRace, 11, 15, 0), 14);
  Expect("DEFAULT, setting 12", QuickRaceAiChosen(kModeQuickRace, 11, 0, 0), 11);
  Expect("chosen past MAX", QuickRaceAiChosen(kModeQuickRace, 11, 0, 20), 15);
  Expect("chosen in another mode", QuickRaceAiChosen(2, 7, 0, 16), 7);
  // Fewer cars (the follow-up, GitHub issue 64): down to the player and one opponent, under any setting.
  Expect("chosen 2: one AI", QuickRaceAiChosen(kModeQuickRace, 11, 0, 2), 1);
  Expect("chosen 2 under a setting of 16", QuickRaceAiChosen(kModeQuickRace, 11, 16, 2), 1);
  Expect("chosen 8: seven AI", QuickRaceAiChosen(kModeQuickRace, 11, 0, 8), 7);
  Expect("chosen 11: ten AI", QuickRaceAiChosen(kModeQuickRace, 11, 14, 11), 10);
  Expect("chosen 1 is no choice", QuickRaceAiChosen(kModeQuickRace, 11, 0, 1), 11);
  Expect("chosen 1 is no choice, setting 15", QuickRaceAiChosen(kModeQuickRace, 11, 15, 1), 14);
  Expect("chosen 2 in another mode", QuickRaceAiChosen(2, 7, 0, 2), 7);

  // The scenario: over 12 cars drawn as 12 with the normal look, never in split screen, never when off.
  Expect("16, normal look", ScenarioCount(16, false, true), 12);
  Expect("13, normal look", ScenarioCount(13, false, true), 12);
  Expect("12 stays", ScenarioCount(12, false, true), 12);
  Expect("8 stays", ScenarioCount(8, false, true), 8);
  Expect("16, off", ScenarioCount(16, false, false), 16);
  Expect("16, split screen", ScenarioCount(16, true, true), 16);

  // Career Laps Races: their own field plus as many cars as Quick Race gains over 12, at each value.
  for (const int cars : {13, 14, 15, 16}) {
    Expect("8-car laps race", LapsRaceAi(7, cars) + 1, 8 + (cars - 12));
    Expect("10-car laps race", LapsRaceAi(9, cars) + 1, 10 + (cars - 12));
    Expect("12-car laps race", LapsRaceAi(11, cars) + 1, cars);
  }
  Expect("8-car at 12 (the Xbox 360)", LapsRaceAi(7, FieldCars(12)), 7);
  Expect("12-car at MAX stays within the cap of 15 AI", LapsRaceAi(11, 16), 15);

  // The queries: only NumberOfDrivers changes; the setup's column keeps its name.
  const std::string setup = RewrittenQuery(kSetupText, 4, kLapsRaceTypes);
  ExpectText("setup query", setup,
             "SELECT TargetClass,PittingProfileId,NumberOfDrivers+4*(CareerTypeId IN(1,2,3,4,5,19,31,32,33,34,35,36,"
             "37,38,39)) AS NumberOfDrivers,CareerTypeId FROM Events WHERE Id=%u");
  const std::string drivers = RewrittenQuery(kDriversText, 2, kLapsRaceTypes);
  ExpectText("drivers query, 14 cars", drivers,
             "SELECT NumberOfDrivers+2*(CareerTypeId IN(1,2,3,4,5,19,31,32,33,34,35,36,37,38,39)) "
             "FROM Events WHERE Id=%u");
  ExpectText("another text", RewrittenQuery("SELECT Name FROM Events WHERE Id=%u", 4, kLapsRaceTypes), "");

  // The pause standings: where they open, how they scroll, where the marker sits.
  Expect("12 drivers open at the top", StandingsOpenTop(12, 12, 11), 0);
  Expect("16, player 5th: the leader first", StandingsOpenTop(16, 12, 4), 0);
  Expect("16, player 12th", StandingsOpenTop(16, 12, 11), 0);
  Expect("16, player 13th: at the bottom", StandingsOpenTop(16, 12, 12), 1);
  Expect("16, player 16th", StandingsOpenTop(16, 12, 15), 4);
  Expect("14, player 14th", StandingsOpenTop(14, 12, 13), 2);
  Expect("16, player not found", StandingsOpenTop(16, 12, -1), 0);
  Expect("scroll down", StandingsScroll(0, 1, 16, 12), 1);
  Expect("scroll past the end", StandingsScroll(4, 3, 16, 12), 4);
  Expect("scroll above the top", StandingsScroll(1, -5, 16, 12), 0);
  Expect("12 rows do not scroll", StandingsScroll(0, 1, 12, 12), 0);
  for (const int rows : {13, 14, 15, 16}) {
    const int last = rows - 12;
    Expect("marker at the top", StandingsMarkerFocus(0, rows, 12), 0);
    Expect("marker at the bottom", StandingsMarkerFocus(last, rows, 12), rows - 1);
    for (int top = 0; top <= last; ++top) {
      const int focus = StandingsMarkerFocus(top, rows, 12);
      Expect("marker row visible", focus >= top && focus < top + 12, 1);
      if (top > 0) Expect("marker moves down", focus > StandingsMarkerFocus(top - 1, rows, 12), 1);
    }
  }
  {
    StickRepeat stick;
    Expect("rest", stick.Update(0, 0), 0);
    Expect("push down: a step", stick.Update(-30000, 10), 1);
    Expect("held: no step yet", stick.Update(-30000, 200), 0);
    Expect("held past the delay: a step", stick.Update(-30000, 361), 1);
    Expect("held: no step before the repeat", stick.Update(-30000, 400), 0);
    Expect("held: the repeat", stick.Update(-30000, 472), 1);
    Expect("let go", stick.Update(0, 500), 0);
    Expect("push up: a step up", stick.Update(32767, 520), -1);
    Expect("a small push: nothing", StickRepeat{}.Update(8000, 0), 0);
  }

  // Both fit their buffers with any 32-bit event id, the test switch's opening-race type included.
  const std::string types = std::string(kLapsRaceTypes) + "," + std::string(kOpeningRaceType);
  for (const int extra : {1, 4}) {
    Expect("setup fits", Fits(RewrittenQuery(kSetupText, extra, types), 4294967295u, kSetupBuffer), 1);
    Expect("drivers fits", Fits(RewrittenQuery(kDriversText, extra, types), 4294967295u, kDriversBuffer), 1);
  }
  // ... and the check refuses what would not.
  Expect("too long refused", Fits(std::string(127, 'x') + "%u", 1, kDriversBuffer), 0);
  Expect("exact fit", Fits(std::string(125, 'x') + "%u", 12, kDriversBuffer), 1);

  // The STARTING GRID's scroll marker (the follow-up): the pause menu's 5 x 40 marker beside the list, from
  // the first shown row's top - 1 down 34 a row less 2. The scene at rest as the F10s show it: group
  // (-369, 0), list (0, 192), 14 shown: rows x 271-1129, the heading's line at y 169 (frame-6650), the track from
  // 170 to 644, above the frame's lower line (653).
  {
    auto near = [](float a, float b) { return a > b - 0.01f && a < b + 0.01f; };
    const Marker top = StartingGridMarker(kGridGroupRestX, 0, 0, 192, 0, 16, 14);
    Expect("marker: right edge at the rows' end + 1", near(top.x1, 1130.0f), 1);
    Expect("marker: 5 wide", near(top.x1 - top.x0, kMarkerWidth), 1);
    Expect("marker at the top: y 170", near(top.y0, 170.0f), 1);
    Expect("marker: 40 long", near(top.y1 - top.y0, kMarkerLength), 1);
    Expect("track: 1 wide, the marker's right column", near(top.track_x0, 1129.0f) && near(top.track_x1, 1130.0f), 1);
    Expect("track: from 170", near(top.track_y0, 170.0f), 1);
    Expect("track: 474 long (34 x 14 - 2)", near(top.track_y1, 644.0f), 1);
    Expect("track: above the lower line", top.track_y1 < 653.0f, 1);
    const Marker end = StartingGridMarker(kGridGroupRestX, 0, 0, 192, 2, 16, 14);
    Expect("marker at the end: its foot at the track's", near(end.y1, end.track_y1), 1);
    Expect("track the same at any scroll", near(end.track_y0, top.track_y0), 1);
    const Marker half = StartingGridMarker(kGridGroupRestX, 0, 0, 192, 1, 16, 14);
    Expect("marker half way", near(half.y0, 170.0f + (474.0f - 40.0f) * 0.5f), 1);
    // the screenshot of the first build (1553 x 810, 1.125 a unit), rows 2-15 of 16: the marker at y 431-475,
    // 383-422 here, from a track that started at 166 (4 over the heading's line at 169): now 4 lower.
    Expect("marker half way: the first build's place + 4", half.y0 > 385.0f && half.y0 < 389.0f, 1);
    // The pause menu's own numbers from the same rule: 12 shown, a track of 406.
    Expect("pause track 406", near(kMarkerRowPitch * 12 - 2, 406.0f), 1);
    Expect("share: none scrolled", near(ScrollShare(0, 16, 14), 0.0f), 1);
    Expect("share: past the end held", near(ScrollShare(5, 16, 14), 1.0f), 1);
    Expect("share: a list that fits", near(ScrollShare(0, 12, 14), 0.0f), 1);
  }

  // ... and in the window (app\grid_scroll_bar_layout.h): the game's frame centred, as the pause menu.
  {
    using fm4::grid_scroll_bar::Rect;
    using fm4::grid_scroll_bar::ToWindow;
    auto near = [](float a, float b) { return a > b - 0.01f && a < b + 0.01f; };
    const Rect r{1125.0f, 126.0f, 1130.0f, 166.0f};
    const Rect same = ToWindow(r, 1280, 720, 1.0f, false);
    Expect("16:9 1280x720: as drawn", near(same.x0, 1125.0f) && near(same.y1, 166.0f), 1);
    const Rect big = ToWindow(r, 2560, 1440, 1.0f, true);
    Expect("16:9 2560x1440: doubled", near(big.x0, 2250.0f) && near(big.y0, 252.0f), 1);
    // 3440x1440, the race view widened 1.34375 (= 3440 / 2560): the 16:9 frame in the middle 2560.
    const float k = 3440.0f / 2560.0f;
    const Rect wide = ToWindow(r, 3440, 1440, k, false);
    Expect("21:9: x in the middle 2560", near(wide.x0, 440.0f + 2250.0f), 1);
    Expect("21:9: y as at 16:9", near(wide.y0, 252.0f), 1);
    Expect("21:9 with bars: the same", near(ToWindow(r, 3440, 1440, k, true).x0, 440.0f + 2250.0f), 1);
    // A 16:9 race view on that window with bars: pillarboxed, the same place.
    Expect("16:9 frame, 21:9 window, bars", near(ToWindow(r, 3440, 1440, 1.0f, true).x0, 440.0f + 2250.0f), 1);
    // 16:10 (1280x800, k 0.9): the frame's 2D in the middle band.
    const Rect tall = ToWindow(r, 1280, 800, 0.9f, false);
    Expect("16:10: x as drawn", near(tall.x0, 1125.0f), 1);
    Expect("16:10: y in the middle band", near(tall.y0, 40.0f + 126.0f), 1);
  }

  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all cases passed\n");
  return 0;
}
