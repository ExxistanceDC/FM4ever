// PAINT's colour picker wide layout (exec\paint_layout.h):
// its draws (3826 SPECIAL COLORS, 4935 COLOR FINE TUNE)
// and where they go at 16:9, at 3440x1440 and at 32:9.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "exec/paint_layout.h"

using namespace renderer::exec::paint;
using Catch::Approx;

namespace {
float At(const Placement& p, float x) { return p.s * x + p.t; }
constexpr float kRow0 = 489.0f, kRow1 = 523.0f;  // 3337's tab bar
}  // namespace

TEST_CASE("paint: the tab bar's rows come from the RB box's right line") {
  float r0 = 0, r1 = 0;
  CHECK(TabRows({1215, 1216, 489, 523}, true, &r0, &r1));  // 3337 draw 912
  CHECK(r0 == Approx(489.0f));
  CHECK(r1 == Approx(523.0f));
  CHECK(TabRows({1215, 1216, 560, 594}, true, &r0, &r1));  // 3826 draw 1026
  CHECK(r0 == Approx(560.0f));
  CHECK_FALSE(TabRows({1143, 1144, 489, 523}, true, &r0, &r1));   // RB's left line
  CHECK_FALSE(TabRows({1209, 1210, 653, 686}, true, &r0, &r1));   // the prompts' tick
  CHECK_FALSE(TabRows({1215, 1216, 489, 523}, false, &r0, &r1));  // not a plain rectangle
}

TEST_CASE("paint: PAINT BODY's first HUD draw tells it from the colour picker's") {
  CHECK(StartsLikePaintBody({-5, 105, 51, 53}, true));                      // 5544 draw 69
  CHECK(StartsLikePaintBody({-63360, 64640, -35640, 36360}, true));         // 6010 draw 72, fade-in
  CHECK_FALSE(StartsLikePaintBody({0, 1280, -1, 721}, true));               // 5545 draw 93, loading
  CHECK_FALSE(StartsLikePaintBody({520, 760, 488, 489}, true));             // 3337 draw 911
  CHECK_FALSE(StartsLikePaintBody({-5, 105, 51, 53}, false));               // not a plain rectangle
}

TEST_CASE("paint: the career home's menu column is not the colour picker's") {
  // seq-12797: the menu at rest (frame 12850 draws 123, 181) and sliding in (12825 draw 100).
  CHECK(CareerMenuLine({105, 353, 248, 250}, true));
  CHECK(CareerMenuLine({105, 353, 652, 653}, true));
  CHECK(CareerMenuLine({-274, -26, 652, 653}, true));
  CHECK(CareerMenuLine({-241.6f, 6.4f, 211, 213}, true));
  CHECK_FALSE(CareerMenuLine({105, 353, 248, 250}, false));   // not a plain rectangle
  CHECK_FALSE(CareerMenuLine({106, 352, -2, 720}, true));     // the column's panel (drawn late)
  CHECK_FALSE(CareerMenuLine({105, 106, -2, 720}, true));     // its edge
  // The colour picker's lines (3337, 4935).
  CHECK_FALSE(CareerMenuLine({0, 1280, 488, 489}, true));
  CHECK_FALSE(CareerMenuLine({-70, 1210, 652, 653}, true));
  CHECK_FALSE(CareerMenuLine({0, 520, 488, 489}, true));
  CHECK_FALSE(CareerMenuLine({494, 786, 614, 632}, true));
}

TEST_CASE("paint: the livery editor's layer strip goes on to the screen's edges") {
  // F10 2600: the backing (draw 937, the tile texture), the lines between the slots (922-931).
  CHECK(StripBacking({0, 1280, 570, 644}, true, true));
  CHECK_FALSE(StripBacking({0, 1280, 570, 644}, true, false));   // another picture
  CHECK_FALSE(StripBacking({0, 1280, 0, 720}, true, true));      // full-screen
  CHECK_FALSE(StripBacking({32, 1247, 570, 644}, true, true));   // not across the 16:9 width
  CHECK(StripLine({1247, 1248, 570, 644}, true));
  CHECK(StripLine({32, 33, 570, 644}, true));
  CHECK_FALSE(StripLine({572, 707, 570, 572}, true));     // the highlight's edge
  CHECK_FALSE(StripLine({1215, 1216, 530, 564}, true));   // the tab bar's RB line (34 tall)
  CHECK_FALSE(StripLine({1247, 1248, 570, 644}, false));
  CHECK_FALSE(StripLine({555, 556, 330, 447}, true));     // a grid higher up (DECAL SELECT's)
  CHECK_FALSE(StripLine({64, 65, 529, 644}, true));       // the picker's colour box column
  float shifts[32];
  // 16:9: none; 21:9 (3440x1440): one each side; 32:9: four each side.
  CHECK(StripLineShifts(32, 1247, 135, 1247, FrameOf(1.0f), shifts, 32) == 0);
  REQUIRE(StripLineShifts(32, 1247, 135, 1247, FrameOf(1.34375f), shifts, 32) == 2);
  CHECK(shifts[0] == Approx(135.0f));     // x 1382
  CHECK(shifts[1] == Approx(-1350.0f));   // x -103
  CHECK(StripLineShifts(32, 1247, 135, 1247, FrameOf(2.0f), shifts, 32) == 8);
  CHECK(StripLineShifts(32, 1247, 135, 1247, FrameOf(2.0f), shifts, 3) == 3);  // capacity
  CHECK(StripLineShifts(32, 1247, 20, 1247, FrameOf(2.0f), shifts, 32) == 0);  // not a strip's pitch
}

TEST_CASE("paint: draws are told apart by their 16:9 extents") {
  // 3337, NORMAL COLORS.
  CHECK(Classify({0, 1280, 488, 489}, true, kRow0, kRow1) == Part::kFull);     // 916, a tab line
  CHECK(Classify({0, 1320, 489, 523}, true, kRow0, kRow1) == Part::kFull);     // 976, the tab band
  CHECK(Classify({0, 1280, 652, 720}, true, kRow0, kRow1) == Part::kFull);     // 930, the bar
  CHECK(Classify({-70, 1210, 652, 653}, true, kRow0, kRow1) == Part::kRuleLeft);    // 926
  CHECK(Classify({1215, 1325, 652, 654}, true, kRow0, kRow1) == Part::kRuleRight);  // 921, red
  CHECK(Classify({1209, 1210, 653, 686}, true, kRow0, kRow1) == Part::kPrompts);    // 927, tick
  CHECK(Classify({560.8f, 592.8f, 657, 689}, false, kRow0, kRow1) == Part::kPrompts);  // 933, A
  CHECK(Classify({1181, 1203, 662, 684}, false, kRow0, kRow1) == Part::kPrompts);   // 975
  CHECK(Classify({520, 760, 489, 523}, true, kRow0, kRow1) == Part::kCentre);       // 977, tab
  CHECK(Classify({584.3f, 594.9f, 498.6f, 515.2f}, false, kRow0, kRow1) == Part::kCentre);  // 982
  CHECK(Classify({64, 65, 489, 523}, true, kRow0, kRow1) == Part::kLeftArrow);      // 915
  CHECK(Classify({137, 138, 489, 523}, true, kRow0, kRow1) == Part::kLeftArrow);    // 914
  CHECK(Classify({80, 89, 498, 515}, false, kRow0, kRow1) == Part::kLeftArrow);     // 994, <
  CHECK(Classify({104.4f, 113.5f, 498.6f, 515.2f}, false, kRow0, kRow1) == Part::kLeftArrow);
  CHECK(Classify({1143, 1144, 489, 523}, true, kRow0, kRow1) == Part::kRightArrow);  // 913
  CHECK(Classify({1215, 1216, 489, 523}, true, kRow0, kRow1) == Part::kRightArrow);  // 912
  CHECK(Classify({1191, 1200, 498, 515}, false, kRow0, kRow1) == Part::kRightArrow);  // 995, >
  CHECK(Classify({71, 131, 535, 638}, true, kRow0, kRow1) == Part::kColourBox);     // 919
  CHECK(Classify({67, 135, 531, 642}, true, kRow0, kRow1) == Part::kColourBox);     // 922
  CHECK(Classify({64, 65, 529, 644}, true, kRow0, kRow1) == Part::kColourBox);      // 924
  CHECK(Classify({137, 138, 529, 644}, true, kRow0, kRow1) == Part::kColourBox);    // 923
  CHECK(Classify({145, 189, 533, 544}, true, kRow0, kRow1) == Part::kCentre);       // 1072, swatch
  CHECK(Classify({1090, 1134, 629, 640}, true, kRow0, kRow1) == Part::kCentre);     // 1036
  // 3826, SPECIAL COLORS (its tab bar at y 560-594).
  CHECK(Classify({144, 160, 607, 638}, true, 560, 594) == Part::kCentre);           // 914, swatch
  CHECK(Classify({138, 198, 646, 651}, true, 560, 594) == Part::kCentre);           // 911, thumb
  CHECK(Classify({138, 11182, 645, 652}, true, 560, 594) == Part::kRuleRight);      // 912, track
  CHECK(Classify({71, 131, 607, 638}, true, 560, 594) == Part::kColourBox);         // 1033
  CHECK(Classify({64, 65, 560, 594}, true, 560, 594) == Part::kLeftArrow);          // 1029
  // 4935, COLOR FINE TUNE (no LB / RB: no tab rows).
  CHECK(Classify({144, 204, 535, 638}, true, 0, 0) == Part::kColourBox);            // 937
  CHECK(Classify({210, 211, 527.8f, 644}, true, 0, 0) == Part::kColourBox);         // 945
  CHECK(Classify({760, 1280, 488, 489}, true, 0, 0) == Part::kRuleRight);           // 925
  CHECK(Classify({0, 520, 488, 489}, true, 0, 0) == Part::kRuleLeft);               // 926
  CHECK(Classify({0, 1210, 652, 653}, true, 0, 0) == Part::kRuleLeft);              // 949
  CHECK(Classify({494, 786, 614, 632}, true, 0, 0) == Part::kCentre);               // 938, slider
  CHECK(Classify({395.9f, 406.5f, 580.1f, 593.4f}, false, 0, 0) == Part::kCentre);  // 970, text
}

TEST_CASE("paint: placement at 16:9 changes nothing") {
  const Frame f = FrameOf(1.0f);
  for (const bool edges : {false, true}) {
    Options o;
    o.box_at_edge = o.arrows_at_edge = edges;
    for (const Part part : {Part::kCentre, Part::kFull, Part::kRuleLeft, Part::kRuleRight,
                            Part::kPrompts, Part::kColourBox, Part::kLeftArrow, Part::kRightArrow}) {
      const Extent e = part == Part::kRuleLeft    ? Extent{-70, 1210, 652, 653}
                       : part == Part::kRuleRight ? Extent{1215, 1325, 652, 654}
                       : part == Part::kFull      ? Extent{0, 1320, 489, 523}
                                                  : Extent{64, 138, 529, 644};
      const Placement p = Place(part, e, f, o, kRow0, kRow1);
      INFO(PartName(part));
      CHECK(At(p, 64.0f) == Approx(64.0f));
      CHECK(At(p, 1210.0f) == Approx(1210.0f));
    }
  }
}

TEST_CASE("paint: placement at 3440x1440 and 32:9") {
  for (const float k : {3440.0f / 1440.0f / (16.0f / 9.0f), 2.0f}) {
    const Frame f = FrameOf(k);
    Options beside;
    Options edges;
    edges.box_at_edge = edges.arrows_at_edge = true;
    const float centre = (f.width - 1280.0f) * 0.5f;
    const float left = f.left;
    const float right = f.left + f.block - 1280.0f;
    INFO("k " << k);
    // The swatches and tab labels centred.
    CHECK(At(Place(Part::kCentre, {145, 189, 533, 544}, f, beside, kRow0, kRow1), 145) ==
          Approx(145 + centre));
    // Bands across the screen to its edges.
    const Placement full = Place(Part::kFull, {0, 1320, 489, 523}, f, beside, kRow0, kRow1);
    CHECK(At(full, 0) == Approx(0.0f));
    CHECK(At(full, 1280) == Approx(f.width));
    // The button bar: its line from the left edge to the tick, the prompts at the right-hand
    // group, the red line from there to the screen's edge.
    const Placement line = Place(Part::kRuleLeft, {-70, 1210, 652, 653}, f, beside, kRow0, kRow1);
    CHECK(At(line, 0) == Approx(0.0f));
    CHECK(At(line, 1210) == Approx(1210 + right));
    CHECK(At(Place(Part::kPrompts, {1209, 1210, 653, 686}, f, beside, kRow0, kRow1), 1209) ==
          Approx(1209 + right));
    const Placement red = Place(Part::kRuleRight, {1215, 1325, 652, 654}, f, beside, kRow0, kRow1);
    CHECK(At(red, 1215) == Approx(1215 + right));
    CHECK(At(red, 1280) == Approx(f.width));
    // COLOR FINE TUNE's tab lines meet the centred title tab.
    CHECK(At(Place(Part::kRuleLeft, {0, 520, 488, 489}, f, beside, 0, 0), 520) ==
          Approx(520 + centre));
    CHECK(At(Place(Part::kRuleRight, {760, 1280, 488, 489}, f, beside, 0, 0), 760) ==
          Approx(760 + centre));
    // The box and LB / RB beside the swatches and labels, or at the edges.
    CHECK(At(Place(Part::kColourBox, {64, 138, 529, 644}, f, beside, kRow0, kRow1), 64) ==
          Approx(64 + centre));
    CHECK(At(Place(Part::kColourBox, {64, 138, 529, 644}, f, edges, kRow0, kRow1), 64) ==
          Approx(64 + left));
    CHECK(At(Place(Part::kLeftArrow, {64, 65, 489, 523}, f, beside, kRow0, kRow1), 64) ==
          Approx(64 + centre));
    CHECK(At(Place(Part::kLeftArrow, {64, 65, 489, 523}, f, edges, kRow0, kRow1), 64) ==
          Approx(64 + left));
    CHECK(At(Place(Part::kRightArrow, {1215, 1216, 489, 523}, f, edges, kRow0, kRow1), 1215) ==
          Approx(1215 + right));
  }
  // 32:9: the edge groups at the 2.4:1 block's edges, or at the screen's.
  const Frame block = FrameFor(2.0f, Options{});
  CHECK(block.left == Approx(416.0f));
  Options screen;
  screen.groups_at_screen_edge = true;
  const Frame wide = FrameFor(2.0f, screen);
  CHECK(At(Place(Part::kPrompts, {1209, 1210, 653, 686}, wide, screen, kRow0, kRow1), 1210) ==
        Approx(2560.0f - 70.0f));
}

TEST_CASE("paint: a layer strip's lines in any order") {
  // CREATE VINYL GROUP, dump 10900 draws 79-88; the livery editor's, right to left.
  const float vinyl[] = {707, 842, 572, 1112, 1247, 437, 302, 167, 977, 32};
  CHECK(EvenPitch(vinyl, 10) == Approx(135.0f));
  const float livery[] = {1247, 1112, 977, 842, 707, 572, 437, 302, 167, 32};
  CHECK(EvenPitch(livery, 10) == Approx(135.0f));
  const float uneven[] = {32, 167, 302, 500};
  CHECK(EvenPitch(uneven, 4) == 0.0f);
}

TEST_CASE("paint: CREATE VINYL GROUP's grid goes on in whole quads") {
  // Dump 10900 draw 71: the 1400-wide quad x -60..1340 of 14 x 8 grid cells.
  float shifts[8];
  CHECK(VinylGridShifts(-60, 1340, 1280, shifts, 8) == 0);   // 16:9: the quad covers the screen
  REQUIRE(VinylGridShifts(-60, 1340, 1720, shifts, 8) == 2);  // 21:9: one each side
  CHECK(shifts[0] == Approx(-1400.0f));
  CHECK(shifts[1] == Approx(1400.0f));
  REQUIRE(VinylGridShifts(-60, 1340, 2560, shifts, 8) == 2);  // 32:9
  CHECK(VinylGridShifts(-60, 1340, 5120, shifts, 8) == 4);    // 64:9
}
