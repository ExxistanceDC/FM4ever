// A menu scene's draws touching a screen edge (exec\hud.h HudEdgeKept,
// Executor::EdgeStretchSettled): stretched to the wide screen's edge
// only while they stay attached to it. Extents from the player's
// seq-6415 (EDIT PLAYERCARD > CHANGE TITLE) and the slides of faults 8
// / 9. Also hud.h's other rules: the replay toolbar (fault 17), labels
// beside a box (the telemetry overlay) and a taller frame's rows.
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <vector>

#include "exec/hud.h"

using namespace renderer::exec;

namespace {
constexpr uint64_t kPanel = 0xD32E316E339C510Dull;  // flat panels, bars, rules
constexpr uint64_t kQuad = 0xCB127418E23ED204ull;   // textured quads
bool Kept(HudEdgeDraw now, HudEdgeDraw last) {
  const bool left = now.x0 <= 0 && now.x1 > 1;
  const bool right = now.x1 >= 1280 && now.x0 < 1279;
  return HudEdgeKept(now, last, left, right);
}
}  // namespace

TEST_CASE("an edge draw in the same place as the frame before stays stretched") {
  CHECK(Kept({kPanel, -2, 358, 0, 256}, {kPanel, -2, 358, 0, 256}));  // EDIT PLAYERCARD's shade
  CHECK(Kept({kPanel, 1215, 1325, 256, 256}, {kPanel, 1215, 1325, 256, 256}));  // a rule, right
}

TEST_CASE("a part narrowing or widening from its edge stays attached to it") {
  // Into CHANGE TITLE: the column shade narrows from 358 to 113 over 23 frames (6450-6472).
  CHECK(Kept({kPanel, -2, 352, 0, 256}, {kPanel, -2, 358, 0, 256}));
  CHECK(Kept({kPanel, -2, 335, 256, 512}, {kPanel, -2, 352, 256, 512}));
  CHECK(Kept({kPanel, -2, 113, 512, 720}, {kPanel, -2, 120, 512, 720}));
  // The same from the right edge.
  CHECK(Kept({kPanel, 900, 1282, 0, 256}, {kPanel, 950, 1282, 0, 256}));
}

TEST_CASE("a part sliding in or out is not stretched") {
  // The career home's column lines slide in from x -274 (fault 8), its A / B button pictures cross
  // the edge at x0 -8 .. 0 for a frame each (fault 9).
  CHECK_FALSE(Kept({kPanel, -246, 86, 100, 130}, {kPanel, -274, 58, 100, 130}));
  CHECK_FALSE(Kept({kQuad, -8, 24, 600, 632}, {kQuad, -40, -8, 600, 632}));
  CHECK_FALSE(Kept({kPanel, -99, 1181, 168, 169}, {kPanel, -120, 1160, 168, 169}));
}

TEST_CASE("another shader, other rows or the other edge do not count") {
  CHECK_FALSE(Kept({kPanel, -2, 352, 0, 256}, {kQuad, -2, 358, 0, 256}));
  CHECK_FALSE(Kept({kPanel, -2, 352, 0, 256}, {kPanel, -2, 358, 0, 255}));
  // Last frame's draw ended at the left edge only (x1 1): not the same part.
  CHECK_FALSE(Kept({kPanel, -2, 352, 0, 256}, {kPanel, -2, 1, 0, 256}));
  CHECK_FALSE(Kept({kPanel, 900, 1282, 0, 256}, {kPanel, 1279, 1282, 0, 256}));
}

TEST_CASE("hud: the replay toolbar's parts go with their end of the bar") {
  // F10 16500 (a MY REPLAYS replay at 21:9): the bar's end, drawn first.
  CHECK(ButtonBarEnd(1209, 1210, 652, 685));        // draw 3106, the tick
  CHECK(ButtonBarEnd(1215, 1325, 652, 654));        // draw 3105, the red line
  CHECK_FALSE(ButtonBarEnd(-71, 1209, 652, 653));   // the line to the tick
  CHECK_FALSE(ButtonBarEnd(1209, 1210, 400, 433));  // elsewhere
  CHECK(InButtonBar(652, 685));
  CHECK(InButtonBar(659, 685));
  CHECK_FALSE(InButtonBar(618, 720));               // the tutorial tooltip bar (frame 2424)
  CHECK_FALSE(ButtonBarRight(75, 104));             // the first transport icon (draw 3118)
  CHECK_FALSE(ButtonBarRight(382.5f, 392.5f));      // RESTART's first glyph
  CHECK(ButtonBarRight(831.9f, 863.9f));            // A (SELECT), draw 3153
  CHECK(ButtonBarRight(-71, 1209));                 // the line: by its inner end, the tick
  CHECK(ButtonBarRight(1209, 1210));
}

namespace {
struct Box {
  float x0, x1, y0, y1;
  char anchor;  // L, C, R
};
// The anchor of the box beside a string's first glyph, or '-' (the glyph's own third then).
char Beside(float x0, float x1, float y0, float y1, const std::vector<Box>& boxes) {
  const Box* b = BoxBesideLabel<Box>(x0, x1, y0, y1, boxes);
  return b ? b->anchor : '-';
}
}  // namespace

TEST_CASE("hud: a telemetry label goes with the box it is right-aligned against") {
  // F10 12669 (HEAT, 3440x1440): the tyres' bar frames (draws 1758-1761), the page bar's
  // highlight and the pad icons at its ends (1710, 1756, 1757).
  const std::vector<Box> heat = {{510, 770, 52, 86, 'C'},     {268, 316, 454, 556, 'L'},
                                 {961, 1009, 189, 291, 'R'},  {269, 317, 189, 291, 'L'},
                                 {961, 1009, 454, 556, 'R'},  {80, 124, 57, 81, 'L'},
                                 {1159, 1203, 57, 81, 'R'}};
  CHECK(Beside(816.3f, 831.5f, 199.8f, 215.9f, heat) == 'R');  // OUTER's O, front right
  CHECK(Beside(810.6f, 825.8f, 500.1f, 515.5f, heat) == 'R');  // MIDDLE's M, rear right
  CHECK(Beside(403.4f, 418.6f, 199.8f, 215.9f, heat) == 'L');  // OUTER, front left (as before)
  CHECK(Beside(893.3f, 898.6f, 196.2f, 215.4f, heat) == 'R');  // a value, front right
  CHECK(Beside(407.7f, 418.2f, 61.4f, 78.1f, heat) == 'C');    // TIRES, MISC., the left tab
  CHECK(Beside(792.2f, 802.8f, 61.4f, 78.1f, heat) == 'C');    // DAMAGE, the right tab
  // F10 12529 (TIRES, MISC.): the label rows reach past the bar frame's (189-291).
  const std::vector<Box> tires = {{510, 770, 52, 86, 'C'},    {961, 1011, 189, 291, 'R'},
                                  {961, 1011, 453, 555, 'R'}, {80, 124, 57, 81, 'L'}};
  CHECK(Beside(794.9f, 809.2f, 165.8f, 181.9f, tires) == 'R');  // CAMBER
  CHECK(Beside(779.0f, 790.9f, 268.1f, 283.5f, tires) == 'R');  // PRESSURE
  CHECK(Beside(815.3f, 834.7f, 566.1f, 581.5f, tires) == 'R');  // WEAR, rear right
  CHECK(Beside(353.7f, 364.1f, 61.4f, 78.1f, tires) == 'C');    // BODY ACCELERATION, the left tab
}

TEST_CASE("hud: parts far from a box, or out of its rows, keep their own third") {
  // F10 12446 (BODY ACCELERATION): the G circle's halves, x 415-867, rows 133-585, centred.
  const std::vector<Box> body = {{415, 641, 133, 585, 'C'}, {641, 867, 133, 585, 'C'}};
  CHECK(Beside(82, 94, 106, 120, body) == '-');      // PLACE, the left column
  CHECK(Beside(1150, 1162, 160, 176, body) == '-');  // a right-hand column label
  // A glyph over a box is inside it (that rule), never beside it.
  CHECK(LabelBoxGap(800, 812, 570, 585, 641, 867, 133, 585) == -1.0f);
  // The page bar's row against a tyre's frame: out of its rows.
  const std::vector<Box> frame = {{961, 1009, 189, 291, 'R'}};
  CHECK(Beside(792.2f, 802.8f, 61.4f, 78.1f, frame) == '-');
  CHECK(LabelBoxGap(816.3f, 831.5f, 199.8f, 215.9f, 961, 1009, 189, 291) == 961.0f - 831.5f);
  CHECK(LabelBoxGap(100, 110, 100, 110, 961, 1009, 189, 291) == -1.0f);  // far above
}

TEST_CASE("hud: a box's frame drawn before the box goes with the box of the frame before") {
  // The badge toast (fm4_debug_badge_toast frame 4223, draws 2466-2470): its sides, top and bottom,
  // then the box, centred.
  const std::vector<Box> toast = {{402, 856, 512, 560, 'C'}};
  auto in = [&](float x0, float x1, float y0, float y1) {
    const Box* b = LineInBox<Box>(x0, x1, y0, y1, toast);
    return b ? b->anchor : '-';
  };
  CHECK(in(401.5f, 402.5f, 512, 560) == 'C');      // the left side (by its third: the left edge)
  CHECK(in(855.5f, 856.5f, 512, 560) == 'C');      // the right side (by its third: the right edge)
  CHECK(in(402, 856, 511.5f, 512.5f) == 'C');      // the top
  CHECK(in(419.5f, 592.5f, 512, 560) == '-');      // its shine: a box, by the boxes of its frame
  CHECK(in(380, 381, 512, 560) == '-');            // a line beside it
  CHECK(in(401.5f, 402.5f, 400, 560) == '-');      // taller than it
  CHECK(LineInBox<Box>(855.5f, 856.5f, 512, 560, std::vector<Box>{}) == nullptr);  // none last frame
  // The smallest box holding it.
  const std::vector<Box> nested = {{100, 1200, 400, 700, 'L'}, {402, 856, 512, 560, 'C'}};
  CHECK(LineInBox<Box>(855.5f, 856.5f, 512, 560, nested)->anchor == 'C');
}

TEST_CASE("hud: the badge toast's box and frame are known by the box of its picture") {
  // F10 7770 (fm4_debug_badge_toast), draws 1595-1600: the sides, bottom, top, box, shine.
  const HudRect box{402, 856, 512, 560};
  CHECK(ToastBox(box, {402, 856, 512, 560}));
  CHECK(ToastFrameLine(box, {401.5f, 402.5f, 512, 560}));  // left side
  CHECK(ToastFrameLine(box, {855.5f, 856.5f, 512, 560}));  // right side
  CHECK(ToastFrameLine(box, {402, 856, 559.5f, 560.5f}));  // bottom
  CHECK(ToastFrameLine(box, {402, 856, 511.5f, 512.5f}));  // top
  CHECK(HudRectHolds(box, {419.5f, 592.5f, 512, 560}));     // the shine
  CHECK(HudRectHolds(box, {532.1f, 541.1f, 520.9f, 535.0f}));  // a glyph of its title
  // Not the frame: a short line in it, a line beside it, a panel over more.
  CHECK_FALSE(ToastFrameLine(box, {401.5f, 402.5f, 520, 540}));
  CHECK_FALSE(ToastFrameLine(box, {380, 381, 512, 560}));
  CHECK_FALSE(ToastFrameLine(box, {600, 601, 512, 560}));      // a divider inside: no edge
  CHECK_FALSE(ToastBox(box, {115, 1280, 487, 611}));            // the car strip's rows
  CHECK_FALSE(HudRectHolds(box, {115, 1280, 487, 611}));
}

TEST_CASE("hud: a taller frame's parts keep to the top, the middle or the bottom") {
  // Frames 5667 / 12811 / 2369 (16:9): PLACE and LAPS, the turn grades, GO!, the tachometer, the
  // minimap's viewport, the tooltip bar's text.
  CHECK(HudRowsAnchor((29.4f + 129.6f) * 0.5f) == 0.0f);   // the place digit
  CHECK(HudRowsAnchor((28.0f + 183.0f) * 0.5f) == 0.0f);   // the laps / times block
  CHECK(HudRowsAnchor((212.0f + 231.0f) * 0.5f) == 0.0f);  // TURN
  CHECK(HudRowsAnchor((230.0f + 256.0f) * 0.5f) == 0.0f);  // its box frames, with it
  CHECK(HudRowsAnchor((270.5f + 404.3f) * 0.5f) == 360.0f);  // GO!
  CHECK(HudRowsAnchor((498.5f + 685.5f) * 0.5f) == 720.0f);  // the tachometer's dial ring
  CHECK(HudRowsAnchor(591.0f) == 720.0f);                    // the minimap's viewport centre
  CHECK(HudRowsAnchor((637.0f + 669.0f) * 0.5f) == 720.0f);  // ACCELERATE, in the tooltip bar
}

TEST_CASE("hud: a taller frame's map keeps a part's shape and its distance from its edge") {
  // 16:10: k = 0.9. About the top, a row 100 units down is 90; about the bottom, 100 up is 90 up.
  const HudRowsMap top = HudRowsAbout(0.0f, 0.9f);
  CHECK(top.c == 0.9f);
  CHECK(std::abs(top.c * 100.0f + top.d - 90.0f) < 1e-3f);
  const HudRowsMap bottom = HudRowsAbout(720.0f, 0.9f);
  CHECK(std::abs(bottom.c * 620.0f + bottom.d - 630.0f) < 1e-3f);
  CHECK(std::abs(bottom.c * 720.0f + bottom.d - 720.0f) < 1e-3f);
  const HudRowsMap middle = HudRowsAbout(360.0f, 0.75f);
  CHECK(std::abs(middle.c * 360.0f + middle.d - 360.0f) < 1e-3f);
  CHECK(std::abs(middle.c * 260.0f + middle.d - 285.0f) < 1e-3f);
}

TEST_CASE("hud: a bar along the top or the bottom edge reaches it in a taller frame") {
  // The tooltip bar's body (frame 2424: rows 618-720) about the middle (a menu): its top end goes
  // where the middle puts it, its bottom stays at the edge.
  const HudRowsMap middle = HudRowsAbout(360.0f, 0.9f);
  const HudRowsMap bar = HudRowsToEdge(middle, 618.0f, 720.0f);
  CHECK(std::abs(bar.c * 618.0f + bar.d - (middle.c * 618.0f + middle.d)) < 1e-3f);
  CHECK(std::abs(bar.c * 720.0f + bar.d - 720.0f) < 1e-3f);
  // About the bottom it is the bottom's map.
  const HudRowsMap low = HudRowsAbout(720.0f, 0.9f);
  const HudRowsMap same = HudRowsToEdge(low, 618.0f, 720.0f);
  CHECK(std::abs(same.c - low.c) < 1e-6f);
  CHECK(std::abs(same.d - low.d) < 1e-3f);
  // From the top edge down.
  const HudRowsMap from_top = HudRowsToEdge(middle, 0.0f, 100.0f);
  CHECK(from_top.d == 0.0f);
  CHECK(std::abs(from_top.c * 100.0f - (middle.c * 100.0f + middle.d)) < 1e-3f);
  // Both edges (the pause menu's column, a darkening): as drawn.
  const HudRowsMap column = HudRowsToEdge(middle, -0.5f, 720.5f);
  CHECK(column.c == 1.0f);
  CHECK(column.d == 0.0f);
  // Neither: the map itself.
  const HudRowsMap inner = HudRowsToEdge(middle, 100.0f, 200.0f);
  CHECK(inner.c == middle.c);
  CHECK(inner.d == middle.d);
}

TEST_CASE("hud: in a taller menu only a bar reaches the top or the bottom edge") {
  // A bar along the edge, settled or sliding in (the colour select's, sequence r6-1610): reaches it.
  CHECK(HudTallToEdge(0.0f, 1280.0f, 682.7f, 720.0f, true));
  CHECK(HudTallToEdge(0.0f, 1280.0f, 700.0f, 820.0f, true));
  CHECK(HudTallToEdge(0.0f, 1280.0f, -40.0f, 60.0f, true));
  CHECK(HudTallToEdge(0.0f, 1280.0f, 618.0f, 720.0f, false));        // a textured bar at the edge
  // A line across the edge: the shops' header divider (CAR SELECT, x 995, from the top edge),
  // PAINT's (x 1210), drawn from a little above the edge or textured.
  CHECK(HudTallToEdge(995.0f, 996.0f, 0.0f, 90.0f, true));
  CHECK(HudTallToEdge(1210.0f, 1211.0f, -2.0f, 90.0f, true));
  CHECK(HudTallToEdge(1210.0f, 1211.0f, 0.0f, 90.0f, false));
  // Neither edge, or both (a column as tall as the screen): HudRowsToEdge decides, as before.
  CHECK(HudTallToEdge(40.0f, 60.0f, 600.0f, 640.0f, false));
  CHECK(HudTallToEdge(0.0f, 358.0f, -0.5f, 720.5f, true));
  CHECK(HudTallToEdge(0.0f, 358.0f, -30.0f, 760.0f, false));
  // Small parts at or past the edge (sliding in): their map. The swatches past the bottom (frames
  // 4603-4606: drawn up to three times as tall) and the button pictures landing on it (4610: 32x32
  // at 687.7-719.7).
  CHECK_FALSE(HudTallToEdge(40.0f, 58.0f, 704.0f, 744.0f, true));
  CHECK_FALSE(HudTallToEdge(739.1f, 771.1f, 687.7f, 719.7f, false));
  CHECK_FALSE(HudTallToEdge(926.2f, 958.2f, 724.0f, 756.0f, false));
  CHECK_FALSE(HudTallToEdge(40.0f, 58.0f, -30.0f, 10.0f, true));
  // A wide picture past an edge is not a bar either.
  CHECK_FALSE(HudTallToEdge(0.0f, 1280.0f, 700.0f, 820.0f, false));
}

namespace {
// The pixel rows (centres n + 0.5 in [top, bottom)) a unit row of a panel mapped to [top, bottom)
// covers: the first one's, or -1 when it covers none.
int FirstRow(float top, float bottom, float units, int unit) {
  const float row = (bottom - top) / units;
  const float a = top + row * float(unit), b = a + row;
  const float centre = std::ceil(a - 0.5f) + 0.5f;
  return centre < b ? int(centre - 0.5f) : -1;
}
}  // namespace

TEST_CASE("hud: a flat panel's first and last unit rows keep a pixel row at 1x") {
  // The mode select's tile frame at 1280x800 (capture 2295, draw 147: rows 223-595, its picture
  // 224-594 inside; host rows 224 and 596 as the shader snaps them, mapped 0.9 tall about row 360):
  // its top line [237.6, 238.5) covered no pixel centre; the picture starts on row 238.
  const float top = 0.9f * 224.0f + 36.0f, bottom = 0.9f * 596.0f + 36.0f;
  CHECK(FirstRow(top, bottom, 372.0f, 0) == -1);
  const HudRowsSpan kept = HudKeepEdgeRows(top, bottom, 372.0f, 1.0f, 1.0f);
  CHECK(kept.top == 237.0f);
  CHECK(kept.bottom == bottom);  // its bottom line had row 571
  CHECK(FirstRow(kept.top, kept.bottom, 372.0f, 0) == 237);
  CHECK(FirstRow(kept.top, kept.bottom, 372.0f, 1) == 238);  // the picture's first row, as before
  CHECK(FirstRow(kept.top, kept.bottom, 372.0f, 371) == 571);
  // The unselected tiles' shade (draws 151-154: a plain box on the picture's rows, 224-594, host
  // 225-595): its last unit row has no pixel, as the picture's, and it stays on the picture's rows -
  // moved down it would cover the frame's bottom line on row 571.
  const float shade_top = 0.9f * 225.0f + 36.0f, shade_bottom = 0.9f * 595.0f + 36.0f;
  const HudRowsSpan shade = HudKeepEdgeRows(shade_top, shade_bottom, 370.0f, 370.0f, 370.0f);
  CHECK(shade.top == shade_top);
  CHECK(shade.bottom == shade_bottom);
  CHECK(HudKeepEdgeRows(shade_top, shade_bottom, 370.0f, 1.0f, 1.0f).bottom == 572.0f);  // a frame's
  // A last line with no pixel: the bottom edge down to the next pixel edge.
  const HudRowsSpan low = HudKeepEdgeRows(100.0f, 190.5f, 100.0f, 1.0f, 1.0f);
  CHECK(low.top == 100.0f);
  CHECK(low.bottom == 191.0f);
  CHECK(FirstRow(low.top, low.bottom, 100.0f, 99) == 190);
  // A 1-unit line between two pixel centres (16:10, 4:3): one row.
  const HudRowsSpan line = HudKeepEdgeRows(50.55f, 51.45f, 1.0f, 1.0f, 1.0f);
  CHECK(line.top == 50.0f);
  CHECK(line.bottom == 51.45f);
  const HudRowsSpan line43 = HudKeepEdgeRows(10.6f, 11.35f, 1.0f, 1.0f, 1.0f);
  CHECK(line43.top == 10.0f);
  CHECK(line43.bottom == 11.35f);
  // A 2-unit line keeps a row of its own anyway: as it is.
  const HudRowsSpan two = HudKeepEdgeRows(50.55f, 52.35f, 2.0f, 2.0f, 2.0f);
  CHECK(two.top == 50.55f);
  CHECK(two.bottom == 52.35f);
  // Every row has a pixel: as it is.
  const HudRowsSpan fine = HudKeepEdgeRows(237.2f, 300.2f, 70.0f, 1.0f, 1.0f);
  CHECK(fine.top == 237.2f);
  CHECK(fine.bottom == 300.2f);
  // At every phase of a 1-unit line and of a ring's edges at 16:10 and 4:3, both edge rows covered.
  for (const float k : {0.9f, 0.75f}) {
    for (int step = 0; step < 100; ++step) {
      const float t = 300.0f + 0.01f * float(step);
      const HudRowsSpan one = HudKeepEdgeRows(t, t + k, 1.0f, 1.0f, 1.0f);
      CHECK(FirstRow(one.top, one.bottom, 1.0f, 0) >= 0);
      CHECK(one.bottom - one.top < 2.0f);  // never two rows
      const HudRowsSpan ring = HudKeepEdgeRows(t, t + 40.0f * k, 40.0f, 1.0f, 1.0f);
      CHECK(FirstRow(ring.top, ring.bottom, 40.0f, 0) >= 0);
      CHECK(FirstRow(ring.top, ring.bottom, 40.0f, 39) >= 0);
      CHECK(ring.top > t - 1.0f);
      CHECK(ring.bottom < t + 40.0f * k + 1.0f);
    }
  }
}

TEST_CASE("hud: a taller menu's slide told apart by the frame before") {
  // The colour select's bar stack sliding up (sequence r16-new-deckvk frames 4650 / 4651): a 1-unit
  // line, a 5-unit band, the body, the lower panel; a panel parked under the screen, at rest.
  const uint64_t panel = 0xD32E316E339C510Dull;
  const std::vector<HudPartRows> last = {{panel, 0, 1280, 719.6f, 720.6f, true},
                                         {panel, 0, 1280, 720.6f, 725.6f, true},
                                         {panel, 0, 1280, 725.6f, 768.6f, true},
                                         {panel, 0, 1280, 768.6f, 836.6f, true},
                                         {panel, 0, 1280, 720.0f, 787.0f, false}};
  const HudTallHistory band = HudTallPartHistory(HudPartRows{panel, 0, 1280, 716.4f, 721.4f}, last);
  CHECK(band.matched);
  CHECK(band.moved);
  CHECK(band.continued_below);  // the body goes on from it: not stretched over the added rows
  const HudTallHistory body = HudTallPartHistory(HudPartRows{panel, 0, 1280, 721.4f, 764.4f}, last);
  CHECK(body.moved);
  CHECK(body.continued_below);
  const HudTallHistory lower = HudTallPartHistory(HudPartRows{panel, 0, 1280, 764.4f, 832.4f}, last);
  CHECK(lower.moved);
  CHECK_FALSE(lower.continued_below);  // the parked panel at rest does not continue it
  const HudTallHistory parked = HudTallPartHistory(HudPartRows{panel, 0, 1280, 720.0f, 787.0f}, last);
  CHECK(parked.matched);
  CHECK_FALSE(parked.moved);
  CHECK_FALSE(HudTallPartHistory(HudPartRows{panel, 0, 640, 700.0f, 710.0f}, last).matched);

  const HudRowsMap about = HudRowsAbout(360.0f, 0.9f);
  // The band: continued, so its own map (it shows as a 5-row band, not 40 black rows).
  const HudTallRows b = HudTallSlideRows(about, 716.4f, 721.4f, true, band);
  CHECK_FALSE(b.reaches);
  CHECK(b.map.c == about.c);
  // The stack's last bar falling short of the edge: its top stays, its end reaches the edge.
  HudTallHistory last_bar;
  last_bar.matched = last_bar.moved = true;
  const HudTallRows r = HudTallSlideRows(about, 652.0f, 721.0f, true, last_bar);
  CHECK(r.reaches);
  CHECK(std::abs(r.map.c * 652.0f + r.map.d - (about.c * 652.0f + about.d)) < 1e-3f);
  CHECK(std::abs(r.map.c * 721.0f + r.map.d - 720.0f) < 1e-3f);
  // Far enough past the edge it covers it as drawn: no stretch.
  const HudTallRows far = HudTallSlideRows(about, 700.0f, 800.0f, true, last_bar);
  CHECK(far.reaches);
  CHECK(std::abs(far.map.c - about.c) < 1e-6f);
  // At rest at the edge (settled): to the edge, as HudRowsToEdge.
  HudTallHistory rest;
  rest.matched = true;
  const HudTallRows s = HudTallSlideRows(about, 652.0f, 720.0f, true, rest);
  const HudRowsMap e = HudRowsToEdge(about, 652.0f, 720.0f);
  CHECK(std::abs(s.map.c - e.c) < 1e-5f);
  CHECK(std::abs(s.map.d - e.d) < 1e-2f);
  // Parked past the edge, at rest: its map, cut at the 16:9 edge (hidden).
  CHECK_FALSE(HudTallSlideRows(about, 720.0f, 787.0f, true, rest).reaches);
  // Not a bar: its map.
  CHECK_FALSE(HudTallSlideRows(about, 700.0f, 744.0f, false, last_bar).reaches);
}

TEST_CASE("hud: the slide history's index answers as the search through every part") {
  // Random frames with many near-identical parts (a few shaders, columns and rows on a coarse grid,
  // ties, wide parts at and past the edges, columns that are not finite).
  uint32_t seed = 12345;
  auto next = [&] {
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
  };
  auto coarse = [&](float scale) { return float(int(next() % 41) - 20) * scale; };
  HudTallIndex index;
  for (int round = 0; round < 40; ++round) {
    std::vector<HudPartRows> last;
    const int n = 50 + int(next() % 400);
    for (int i = 0; i < n; ++i) {
      HudPartRows p{0x1000u + (next() % 3), 0, 0, 0, 0, (next() % 2) != 0};
      p.x0 = 600.0f + coarse(0.25f);
      p.x1 = (next() % 4 == 0) ? p.x0 + 700.0f + coarse(0.25f) : p.x0 + 20.0f + coarse(0.25f);
      p.y0 = 700.0f + coarse(1.0f);
      p.y1 = p.y0 + 5.0f + coarse(0.25f);
      if (next() % 97 == 0) p.x0 = std::nanf("");
      last.push_back(p);
    }
    index.Build(last);
    for (int q = 0; q < 300; ++q) {
      HudPartRows now{0x1000u + (next() % 3), 0, 0, 0, 0, false};
      now.x0 = 600.0f + coarse(0.25f);
      now.x1 = (next() % 4 == 0) ? now.x0 + 700.0f + coarse(0.25f) : now.x0 + 20.0f + coarse(0.25f);
      now.y0 = 700.0f + coarse(1.0f);
      now.y1 = now.y0 + 5.0f + coarse(0.25f);
      const HudTallHistory a = HudTallPartHistory(now, last), b = index.History(now, last);
      REQUIRE(a.matched == b.matched);
      REQUIRE(a.moved == b.moved);
      REQUIRE(a.continued_below == b.continued_below);
      REQUIRE(a.continued_above == b.continued_above);
    }
  }
}

TEST_CASE("hud: the telemetry overlay's page bar") {
  CHECK(TelemetryPageBar(510.0f, 770.0f, 52.0f, 86.0f));        // 12189 draw 1631, 12669 1710
  CHECK_FALSE(TelemetryPageBar(510.0f, 770.0f, 50.0f, 52.0f));  // its red top line
  CHECK_FALSE(TelemetryPageBar(64.0f, 1216.0f, 85.5f, 86.5f));  // the rule under it
  CHECK_FALSE(TelemetryPageBar(136.5f, 137.5f, 52.0f, 86.0f));  // a tab's tick
  CHECK_FALSE(TelemetryPageBar(510.0f, 770.0f, 552.0f, 586.0f));
}

TEST_CASE("hud: a CJK string's glyphs of either font keep together") {
  using P = HudPlacement;
  const std::array<float, 10> a{1.0f, 2.0f}, b{1.0f, 3.0f};
  CHECK(HudText(P::kGlyph));
  CHECK(HudText(P::kBitmapGlyph));
  CHECK_FALSE(HudText(P::kRows12));
  CHECK_FALSE(HudText(P::kRowsC0));
  // One font: its constants decide, whatever the rows (the vector font's rule as before).
  CHECK(HudGlyphSameString(P::kGlyph, a, 100.0f, 120.0f, P::kGlyph, a, 300.0f, 320.0f));
  CHECK_FALSE(HudGlyphSameString(P::kGlyph, a, 100.0f, 120.0f, P::kGlyph, b, 100.0f, 120.0f));
  CHECK_FALSE(HudGlyphSameString(P::kBitmapGlyph, a, 100.0f, 120.0f, P::kBitmapGlyph, b, 100.0f, 120.0f));
  // The other font: in the same rows ("1" in a Japanese description line), not in another row.
  CHECK(HudGlyphSameString(P::kBitmapGlyph, a, 100.0f, 124.0f, P::kGlyph, b, 104.0f, 120.0f));
  CHECK(HudGlyphSameString(P::kGlyph, b, 104.0f, 120.0f, P::kBitmapGlyph, a, 100.0f, 124.0f));
  CHECK_FALSE(HudGlyphSameString(P::kBitmapGlyph, a, 100.0f, 124.0f, P::kGlyph, a, 124.0f, 140.0f));
}