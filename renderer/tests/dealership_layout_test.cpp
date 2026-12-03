// The dealership screens' wide layout (exec\dealership_layout.h): what each draw of CAR
// SELECT and MY CARS is and where it goes at
// 16:9, at 3440x1440 and at 32:9.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "exec/dealership_layout.h"

using namespace renderer::exec::dealership;
using Catch::Approx;

namespace {

Part Of(Extent e, bool flat = false, bool backdrop = false, bool span = false) {
  return Classify(e, flat, backdrop, span, e.x0);
}

float At(const Placement& p, float x) { return p.s * x + p.t; }

}  // namespace

TEST_CASE("dealership frames: the block fills up to 2.4:1 and is centred beyond") {
  const Frame w169 = FrameOf(1.0f);
  CHECK(w169.block == Approx(1280.0f));
  CHECK(w169.left == Approx(0.0f));
  const Frame w219 = FrameOf(3440.0f / 1440.0f / (16.0f / 9.0f));  // the player's 3440x1440
  CHECK(w219.block == Approx(1720.0f));
  CHECK(w219.left == Approx(0.0f));
  const Frame w329 = FrameOf(2.0f);
  CHECK(w329.width == Approx(2560.0f));
  CHECK(w329.block == Approx(1728.0f));
  CHECK(w329.left == Approx(416.0f));
}

TEST_CASE("dealership draws are told apart by their 16:9 extents") {
  // CAR SELECT, frame 12369.
  CHECK(Of({115, 1280, 52, 168}, true) == Part::kBar);             // draw 107, the header band
  CHECK(Of({0, 1280, 653, 720}, true) == Part::kBar);              // draw 81, the footer's ground
  CHECK(Of({-63360, 64640, 0, 720}, true) == Part::kGround);       // draw 82
  CHECK(Of({0, 115, 0, 720}, true) == Part::kLeft);                // draw 80, the label strip
  CHECK(Of({-5, 105, 51, 53}, true) == Part::kRuleLeft);           // draw 69, its red line
  CHECK(Of({1215, 1325, 652, 654}, true) == Part::kRuleRight);     // draw 74, by the prompts
  CHECK(Of({115.5f, 1280.5f, 168, 482}, false, true) == Part::kBackdrop);  // draw 109
  CHECK(Of({361, 969, 178.5f, 467.5f}) == Part::kView);            // draw 110, the car
  CHECK(Of({1065, 1146, 63, 107}) == Part::kRight);                // draw 111, drivetrain
  CHECK(Of({995, 996, 0, 100}, true) == Part::kRight);             // draw 108, a header rule
  CHECK(Of({131, 263, 70, 150}) == Part::kLeft);                   // draw 121, the maker's logo
  CHECK(Of({613.2f, 628.3f, 624.9f, 642.9f}) == Part::kLeft);      // "MY FIRST CAR"
  CHECK(Of({1116.3f, 1127.7f, 665.3f, 678.2f}) == Part::kRight);   // "ANNOUNCER"
  // MY CARS, frame 13362.
  CHECK(Of({995, 1295, 152, 482}, true) == Part::kRight);          // the stats panel
  CHECK(Of({995, 1280, 238, 239}, true) == Part::kRight);          // a line within it
  CHECK(Of({995, 1295, 209, 211}, true) == Part::kRight);          // the history's underline
  CHECK(Of({899.7f, 911.5f, 66, 80}) == Part::kRight);             // "SELL PRICE"
  CHECK(Of({792.1f, 802.8f, 665.1f, 678.4f}) == Part::kRight);     // "SELECT"
  CHECK(Of({121.6f, 131.4f, 627.2f, 642.6f}) == Part::kLeft);      // "Toyota Aygo"
  // A long name's later glyphs belong to its string, which starts on the left.
  CHECK(Classify({700, 720, 110, 150}, false, false, false, 293.0f) == Part::kLeft);
  // The manufacturer select's gradient.
  CHECK(Of({115, 995, 170, 483}, false, false, true) == Part::kViewSpan);
  // Its lines between the tiles, drawn after the strip outside its viewport (F10 8580
  // draws 200-207): with the strip, the two right of x 990 too; the history panel's left edge
  // above the strip (draw 203) stays with the right-hand group.
  CHECK(Of({334, 335, 487, 610}, true) == Part::kStrip);
  CHECK(Of({995, 996, 487, 610}, true) == Part::kStrip);
  CHECK(Of({1215, 1216, 487, 610}, true) == Part::kStrip);
  CHECK(Of({995, 996, 0, 482}, true) == Part::kRight);
}

TEST_CASE("the manufacturer select's tile lines reach the block's right edge") {
  const Frame w219 = FrameOf(3440.0f / 1440.0f / (16.0f / 9.0f));  // 1720 wide
  const Frame w2846 = FrameOf(2846.0f / 1353.0f / (16.0f / 9.0f));  // 1515 wide
  const Options o;
  // Placed with the strip at any width: the line at x 1215 stays on its tile's edge.
  for (const Frame& f : {w219, w2846, FrameOf(1.0f)}) {
    CHECK(At(Place(Part::kStrip, {1215, 1216, 487, 610}, f, o, false), 1215) == Approx(1215.0f));
  }
  // Only the game's last line (x 1215) is copied: two more at 3440x1440, one at 2846 wide.
  CHECK(LineCopies(1215.0f, 219.85f, w219) == 2u);
  CHECK(LineCopies(1215.0f, 219.85f, w2846) == 1u);
  CHECK(LineCopies(995.0f, 219.85f, w219) == 0u);
  CHECK(LineCopies(1215.0f, 219.85f, FrameOf(1.0f)) == 0u);
  CHECK(LineCopies(1215.0f, 0.0f, w219) == 0u);  // no row of tiles seen: no pitch
}

TEST_CASE("dealership placement at 16:9 changes nothing") {
  const Frame f = FrameOf(1.0f);
  const Options o;
  for (const Part part : {Part::kLeft, Part::kRight, Part::kView, Part::kBackdrop, Part::kViewSpan,
                          Part::kBar, Part::kRuleRight, Part::kRuleLeft, Part::kGround, Part::kStrip,
                          Part::kLeftSpan}) {
    const Extent e = part == Part::kRuleLeft ? Extent{0, 105, 51, 53} : Extent{115, 1280, 52, 168};
    const Placement p = Place(part, e, f, o, false);
    INFO(PartName(part));
    CHECK(At(p, e.x0) == Approx(e.x0));
    CHECK(At(p, e.x1) == Approx(e.x1));
    CHECK(p.clip0 == Approx(0.0f));
    CHECK(p.clip1 == Approx(1280.0f));
  }
}

TEST_CASE("dealership placement at 3440x1440 fills the width") {
  const Frame f = FrameOf(3440.0f / 1440.0f / (16.0f / 9.0f));
  const Options o;
  // The right-hand group to the right edge, the label strip at the left one.
  CHECK(At(Place(Part::kRight, {1065, 1146, 63, 107}, f, o, false), 1146) == Approx(1586.0f));
  CHECK(At(Place(Part::kLeft, {0, 115, 0, 720}, f, o, false), 115) == Approx(115.0f));
  // The header band from the label strip to the right edge.
  const Placement bar = Place(Part::kBar, {115, 1280, 52, 168}, f, o, false);
  CHECK(At(bar, 115) == Approx(115.0f));
  CHECK(At(bar, 1280) == Approx(1720.0f));
  // The garage photo at its size, centred in the view (x 115-1720); the car moves with it.
  const Placement photo = Place(Part::kBackdrop, {115.5f, 1280.5f, 168, 482}, f, o, false);
  CHECK(photo.s == Approx(1.0f));
  CHECK((At(photo, 115.5f) + At(photo, 1280.5f)) * 0.5f == Approx((115.0f + 1720.0f) * 0.5f).margin(0.6));
  CHECK(At(Place(Part::kView, {361, 969, 178, 467}, f, o, false), 665) == Approx(885.0f));
  // The manufacturer gradient across the view to the history panel (x 995 + 440).
  const Placement span = Place(Part::kViewSpan, {115, 995, 170, 483}, f, o, false);
  CHECK(At(span, 115) == Approx(115.0f));
  CHECK(At(span, 995) == Approx(1435.0f));
  // The strip: tiles stay, the dimming right of the focus (x 775-1435) reaches as far past 1720.
  const Placement tile = Place(Part::kStrip, {1214.6f, 1434.5f, 487, 610}, f, o, false);
  CHECK(tile.s == Approx(1.0f));
  CHECK(tile.t == Approx(0.0f));
  const Placement dim = Place(Part::kStrip, {774.9f, 1434.5f, 487, 610}, f, o, false);
  CHECK(At(dim, 774.9f) == Approx(774.9f));
  CHECK(At(dim, 1434.5f) == Approx(1874.5f));
  // One empty tile after slot 8 (x 1435-1655) reaches 1720.
  CHECK(ExtraTiles(1435.0f, 220.0f, f) == 1u);
  CHECK(ExtraTiles(1435.0f, 220.0f, FrameOf(1.0f)) == 0u);
}

TEST_CASE("dealership placement at 32:9 is the 2.4:1 layout centred, rules to the edges") {
  const Frame f = FrameOf(2.0f);
  Options o;
  // The label strip at the block's left edge, the right group at its right edge.
  CHECK(At(Place(Part::kLeft, {0, 115, 0, 720}, f, o, false), 0) == Approx(416.0f));
  const Placement right = Place(Part::kRight, {995, 1280, 170, 484}, f, o, false);
  CHECK(At(right, 1280) == Approx(2144.0f));
  CHECK(right.clip1 == Approx(2144.0f));
  // Rules and (by default) bars run to the screen edges; the ground stays in the block.
  const Placement rule = Place(Part::kRuleRight, {1215, 1325, 652, 654}, f, o, false);
  CHECK(At(rule, 1215) == Approx(416.0f + 448.0f + 1215.0f));
  CHECK(At(rule, 1280) == Approx(2560.0f));
  CHECK(rule.clip1 == Approx(2560.0f));
  const Placement left_rule = Place(Part::kRuleLeft, {-5, 105, 51, 53}, f, o, false);
  CHECK(At(left_rule, 0) == Approx(0.0f));
  CHECK(At(left_rule, 105) == Approx(521.0f));
  const Placement bar = Place(Part::kBar, {115, 1280, 52, 168}, f, o, false);
  CHECK(At(bar, 115) == Approx(531.0f));
  CHECK(At(bar, 1280) == Approx(2560.0f));
  // A bar from x 0 (the footer's, under the label strip) starts at the block, not the screen edge:
  // no grey left of the label strip (the player's 2A).
  const Placement footer = Place(Part::kBar, {0, 1280, 653, 720}, f, o, false);
  CHECK(At(footer, 0) == Approx(416.0f));
  CHECK(At(footer, 1280) == Approx(2560.0f));
  const Placement ground = Place(Part::kGround, {-63360, 64640, 0, 720}, f, o, false);
  CHECK(ground.clip0 == Approx(416.0f));
  CHECK(ground.clip1 == Approx(2144.0f));
  o.ground_to_edges = true;
  CHECK(Place(Part::kGround, {-63360, 64640, 0, 720}, f, o, false).clip1 == Approx(2560.0f));
  o.bars_to_edges = false;
  const Placement inside = Place(Part::kBar, {115, 1280, 52, 168}, f, o, false);
  CHECK(At(inside, 1280) == Approx(2144.0f));
  CHECK(inside.clip1 == Approx(2144.0f));
  // The strip's empty tiles stop at the block: one after slot 8.
  CHECK(ExtraTiles(1435.0f, 220.0f, f) == 1u);
}

TEST_CASE("MY CARS' garage photo centred beside the stats panel") {
  const Frame f = FrameOf(3440.0f / 1440.0f / (16.0f / 9.0f));
  Options o;
  const Extent photo = {115.5f, 1280.5f, 168, 482};
  // Centred in x 115 .. 1720 - 285; the car moves with the view's centre.
  const Placement p = Place(Part::kBackdrop, photo, f, o, true);
  CHECK((At(p, 115.5f) + At(p, 1280.5f)) * 0.5f == Approx((115.0f + 1435.0f) * 0.5f));
  CHECK(Place(Part::kView, {222, 830, 178, 467}, f, o, true).t == Approx(220.0f));
  // CAR SELECT (no panel): as the view's centre.
  CHECK(Place(Part::kBackdrop, photo, f, o, false).t == Approx(220.0f));
  // A frame not much wider: never further left than at 16:9 (not under the label strip).
  CHECK(Place(Part::kBackdrop, photo, FrameOf(1.125f), o, true).t == Approx(0.0f));
  // 3A: moved with the view's centre, as the car.
  o.backdrop_centred_beside_panel = false;
  CHECK(Place(Part::kBackdrop, photo, f, o, true).t == Approx(220.0f));
}

TEST_CASE("a picture exactly over the screen: photo mode's full-size photo") {
  CHECK(FullScreenQuad({0, 1280, 0, 720}));               // the F10 22769 draw 1768
  CHECK_FALSE(FullScreenQuad({-63360, 64640, 0, 720}));   // the screens' ground, far wider
  CHECK_FALSE(FullScreenQuad({115.5f, 1280.5f, 168, 482}));  // the garage photo
  CHECK_FALSE(FullScreenQuad({0, 1280, -258, 1182}));     // a popup's darkening, taller
}
TEST_CASE("the full-size photo zooming in and out stays centred") {
  CHECK(CentredPicture({410.6f, 869.4f, 314.1f, 562.2f}));   // seq-10345, early in the zoom
  CHECK(CentredPicture({140.9f, 1139.1f, 107.8f, 665.9f}));  // where it had gone left
  CHECK(CentredPicture({16.2f, 1263.8f, 12.4f, 713.8f}));
  CHECK(CentredPicture({0, 1280, 0, 720}));
  CHECK_FALSE(CentredPicture({114.5f, 1279.5f, 168, 482}));  // the garage photo, off centre
  CHECK_FALSE(CentredPicture({493, 1101, 178.5f, 467.5f}));  // not centred
  CHECK_FALSE(CentredPicture({309, 971, 400, 524}));         // the photo strip: not 16:9
}

TEST_CASE("dealership: SELECT EVENT's places") {
  // Dump 10000: extents of its draws, what they are with SELECT EVENT's geometry.
  const Geometry& g = kSelectEventGeometry;
  auto of = [&](Extent e, bool flat = false, float string_x0 = -1.0f) {
    return Classify(e, flat, false, false, string_x0 < 0.0f ? e.x0 : string_x0, g);
  };
  CHECK(of({791, 1377, 51, 94}, true) == Part::kRight);         // the header's red bar
  CHECK(of({635, 645, 66, 79}) == Part::kRight);                // TOTAL EVENT CREDITS
  CHECK(of({132, 150, 60, 95}) == Part::kLeft);                 // the series' name
  CHECK(of({791, 792, 0, 618}, true) == Part::kRight);          // the panel's divider
  CHECK(of({807, 1197, 183.5f, 444.5f}) == Part::kRight);       // the series picture
  CHECK(of({806, 830, 488, 500}) == Part::kRight);              // NO CARS ELIGIBLE
  CHECK(of({806, 830, 590, 605}) == Part::kRight);              // COMPLETED RACES' 0 / 3
  CHECK(of({753.5f, 770.5f, 184, 206}, true) == Part::kView);   // a cell of the event grid
  CHECK(of({134, 599, 460, 582}) == Part::kView);               // the description's box
  CHECK(of({203, 204, 618, 652}, true) == Part::kLeft);         // the footer's separator
  CHECK(of({517, 549, 657, 689}) == Part::kRight);              // A SELECT's button
  CHECK(of({115, 1280, 652, 653}, true) == Part::kBar);
  // The other screens keep theirs: TRACK SELECT's strip lines.
  CHECK(Of({334, 335, 487, 610}, true) == Part::kStrip);
  CHECK(of({334, 335, 487, 610}, true) == Part::kView);
}

TEST_CASE("dealership: a help bar reaching past the middle stays together") {
  // TRACK SELECT with LT LAPS (five prompts, right-aligned to x 1215; the player's F12
  // at 4183x2160): the A button's picture x 625-657, GO RACE from x 663, BACK's picture x 785.
  CHECK(Of({625, 657, 655, 687}) == Part::kRight);
  CHECK(Of({663, 671, 666, 677}) == Part::kRight);
  CHECK(Of({785, 817, 655, 687}) == Part::kRight);
  // A longer bar too (CAR SELECT's prompts from x 517).
  CHECK(Of({517, 549, 657, 689}) == Part::kRight);
  // The footer's names above the prompt row stay left, the row's ground and rules as before.
  CHECK(Of({121.6f, 131.4f, 627.2f, 642.6f}) == Part::kLeft);
  CHECK(Of({0, 1280, 653, 720}, true) == Part::kBar);
  CHECK(Of({1215, 1325, 652, 654}, true) == Part::kRuleRight);
  // On the player's 3440x1440 the picture and its label move together.
  const Frame w219 = FrameOf(3440.0f / 1440.0f / (16.0f / 9.0f));
  const Options o;
  const float shift_a = At(Place(Part::kRight, {625, 657, 655, 687}, w219, o, false), 625) - 625.0f;
  const float shift_go = At(Place(Part::kRight, {663, 671, 666, 677}, w219, o, false), 663) - 663.0f;
  CHECK(shift_a == Approx(440.0f));
  CHECK(shift_go == Approx(shift_a));
}

TEST_CASE("dealership: the pictures that change are keys only in their places") {
  CHECK(ViewPicture({115, 996, 168, 483}));        // ENVIRONMENT SELECT, F10 7971 draw 114
  CHECK_FALSE(ViewPicture({115.5f, 1280.5f, 170, 484}));  // the garage photo's place
  CHECK_FALSE(ViewPicture({361, 969, 177, 465}));
  CHECK(EventPicture({807, 1197, 183.5f, 444.5f}));       // SELECT EVENT, dump 10000 draw 324
  CHECK_FALSE(EventPicture({0, 1280, 0, 720}));
}

TEST_CASE("dealership: the split-screen pages") {
  auto lobby = [](Extent e, bool flat = false, float string_x0 = -1.0f) {
    return ClassifyListPage(e, flat, string_x0 < 0.0f ? e.x0 : string_x0, kLobbyGeometry);
  };
  auto options = [](Extent e, bool flat = false, float string_x0 = -1.0f) {
    return ClassifyListPage(e, flat, string_x0 < 0.0f ? e.x0 : string_x0, kOptionsGeometry);
  };
  // SPLIT-SCREEN LOBBY, the F10 4406.
  CHECK(lobby({106, 352, -2, 720}) == Part::kLeft);                  // draw 195, the menu column
  CHECK(lobby({358.5f, 377.2f, -17.5f, 735.4f}) == Part::kLeft);     // draw 375, its shadow
  CHECK(lobby({-5, 105, 51, 53}, true) == Part::kRuleLeft);          // draw 62
  CHECK(lobby({1017, 1280, 51, 94}, true) == Part::kRight);          // draw 116, the red tab
  CHECK(lobby({359, 1535, 51, 94}, true) == Part::kBar);             // draw 121, the header band
  CHECK(lobby({359, 1535, 93, 94}, true) == Part::kRuleRight);       // draw 117
  CHECK(lobby({359, 1017, 299.5f, 300.5f}, true) == Part::kViewSpan);  // draw 163, a row line
  CHECK(lobby({368.5f, 1013.5f, 94.5f, 161.5f}, true) == Part::kViewSpan);  // draw 159
  CHECK(lobby({354, 1204, 652, 653}, true) == Part::kViewSpan);      // draw 174, to the prompts
  CHECK(lobby({360, 1640, 652, 724}, true) == Part::kBar);           // draw 175
  CHECK(lobby({468.5f, 567.5f, 98, 158}) == Part::kView);            // draw 280, a player's logo
  CHECK(lobby({949.5f, 1008.5f, 105, 129}) == Part::kView);          // draw 305, the class badge
  CHECK(lobby({448.5f, 449.5f, 95, 159}, true) == Part::kView);      // draw 156
  CHECK(lobby({1050, 1182, 253, 333}) == Part::kRight);              // draw 194, the track's logo
  CHECK(lobby({1017, 1018, 92, 653}, true) == Part::kRight);         // draw 118, the divider
  CHECK(lobby({371, 380, 64, 82}) == Part::kLeft);                   // "circuit race 3 LAPS"
  CHECK(lobby({1050, 1082, 657, 689}) == Part::kRight);              // draw 322, A OK
  CHECK(lobby({1204, 1205, 652, 684}, true) == Part::kRight);        // draw 173
  CHECK(lobby({1210, 1320, 652, 654}, true) == Part::kRuleRight);    // draw 170, the red rule
  CHECK(options({996, 1280, 168, 169}, true) == Part::kRight);       // 4984 draw 133
  // GAME OPTIONS, F10 4984, and ASSISTS & DIFFICULTY's page, 5617.
  CHECK(options({0, 115, -2, 720}, true) == Part::kLeft);            // draw 75, the label strip
  CHECK(options({48.8f, 114.7f, 62, 90}) == Part::kLeft);            // its title's glyphs
  CHECK(options({114.5f, 133.2f, -17.5f, 735.4f}) == Part::kLeft);   // draw 303, its shadow
  CHECK(options({117, 980, 168, 169}, true) == Part::kViewSpan);     // draw 126
  CHECK(options({117, 897, 183, 184}, true) == Part::kLeftSpan);     // 5617 draw 392
  CHECK(options({118, 1209, 652, 653}, true) == Part::kViewSpan);    // 5617 draw 401
  CHECK(options({555, 980, 273, 275}, true) == Part::kView);         // draw 123, the selection
  CHECK(options({463.8f, 476.4f, 138, 151}) == Part::kView);         // CATEGORY
  CHECK(options({187, 188, 52, 86}, true) == Part::kLeft);           // draw 130, a header tick
  CHECK(options({1143, 1144, 52, 86}, true) == Part::kRight);        // draw 134
  CHECK(options({995, 996, 125, 618}, true) == Part::kRight);        // draw 132, DESCRIPTION's divider
  CHECK(options({1012, 1202, 185, 642}) == Part::kRight);            // draw 170, its text
  CHECK(options({115, 1280, 86, 87}, true) == Part::kRuleRight);     // draw 131
  CHECK(options({115, 1280, 618, 652}, true) == Part::kBar);         // draw 128
  CHECK(FullScreenPanel({0, 1280, -1, 721}));                       // the lobby's draw 122
  CHECK_FALSE(FullScreenPanel({-63360, 64640, -35640, 36360}));      // the ground
  // At 3440x1440: the left group stays, the right-hand group moves 440, the list 220, a row line
  // runs from the menu column to the panel, ASSISTS' underline from the strip to the list's end.
  const Frame f = FrameOf(3440.0f / 1440.0f / (16.0f / 9.0f));
  const Options o;
  CHECK(At(Place(Part::kView, {468.5f, 567.5f, 98, 158}, f, o, false), 468.5f) == Approx(688.5f));
  const Placement row = Place(Part::kViewSpan, {359, 1017, 299.5f, 300.5f}, f, o, false);
  CHECK(At(row, 359) == Approx(359.0f));
  CHECK(At(row, 1017) == Approx(1457.0f));
  const Placement under = Place(Part::kLeftSpan, {117, 897, 183, 184}, f, o, false);
  CHECK(At(under, 117) == Approx(117.0f));
  CHECK(At(under, 897) == Approx(1117.0f));
  CHECK(At(Place(Part::kLeftSpan, {117, 897, 183, 184}, FrameOf(1.0f), o, false), 897) == Approx(897.0f));
  // The keys: the lobby's column in its place; GAME OPTIONS' three panels, not the popup pages'
  // divider (PC DISPLAY's, ASSISTS', y 0-652).
  CHECK(LobbyColumn({106, 352, -2, 720}));
  CHECK_FALSE(LobbyColumn({105, 353, 171.5f, 208.5f}));
  CHECK(ListPageShape({995, 996, 125, 618}) == 1u);
  CHECK(ListPageShape({187, 188, 52, 86}) == 2u);
  CHECK(ListPageShape({1143, 1144, 52, 86}) == 4u);
  CHECK(ListPageShape({995, 996, 0, 652}) == 0u);
  CHECK(ListPageShape({359, 1535, 51, 94}) == 8u);     // the lobby's header band, draw 121
  CHECK(ListPageShape({1017, 1018, 92, 653}) == 16u);  // its panel's divider, draw 118
  CHECK(ListPageShape({1017, 1018, 0, 51}) == 0u);     // draw 119
  CHECK(ListPageShape({359, 1535, 93, 94}) == 0u);     // draw 117
}

TEST_CASE("dealership: QUICK UPGRADE") {
  // the F10 13891: its class pictures over the view (draws 172, 385) are keys there.
  CHECK(ViewPicture({115, 995, 168, 482}));
  CHECK(ViewPicture({115, 995, 168.5f, 481.5f}));
  // The label strip's "Q" (draw 92) reaches past the strip: still the strip's; the other letters
  // too; a draw just right of the strip's edge (as its shadow, x 114.5-133.2) and the view's
  // picture are not.
  CHECK(Of({47.1f, 123.7f, 368.3f, 400.4f}) == Part::kLeft);
  CHECK(Of({49.6f, 114.6f, 339.8f, 372.0f}) == Part::kLeft);
  CHECK(Of({114.5f, 133.2f, 180, 470}) == Part::kView);
  CHECK(Of({115, 995, 168, 482}) == Part::kView);
  // The DESCRIPTION panel and its text with the right-hand group, the prompts too.
  CHECK(Of({995, 1439, 209, 482}, true) == Part::kRight);
  CHECK(Of({1008, 1198.1f, 220, 466.5f}) == Part::kRight);
  CHECK(Of({961.1f, 993.1f, 657, 689}) == Part::kRight);
  // Its lines between the class tiles (draws 165-169, in the game's order): a tile's pitch, and
  // the last copied twice to the block's edge at 3440x1440 and at 32:9 (x 1435, 1655).
  const float xs[] = {1215, 334, 554, 775, 995};
  const float pitch = LineRunPitch(xs, 5);
  CHECK(pitch == Approx(220.25f));
  CHECK(LineCopies(1215.0f, pitch, FrameOf(3440.0f / 1440.0f / (16.0f / 9.0f))) == 2u);
  CHECK(LineCopies(1215.0f, pitch, FrameOf(2.0f)) == 2u);
  CHECK(LineCopies(1215.0f, pitch, FrameOf(1.0f)) == 0u);
  // Its tile background, one quad x 25.5-1304.6 (draw 138): from the strip's edge (x 115) on to
  // as far past the block's edge as past 1280; at 16:9 unmoved.
  const Extent ground = {25.5f, 1304.6f, 486, 610};
  const Placement g219 = StripGround(ground, 115.0f, FrameOf(3440.0f / 1440.0f / (16.0f / 9.0f)));
  CHECK(At(g219, 115.0f) == Approx(115.0f));
  CHECK(At(g219, 1304.6f) == Approx(1744.6f));
  const Placement g329 = StripGround(ground, 115.0f, FrameOf(2.0f));
  CHECK(At(g329, 115.0f) == Approx(416.0f + 115.0f));
  CHECK(At(g329, 1304.6f) == Approx(416.0f + 448.0f + 1304.6f));
  const Placement g169 = StripGround(ground, 115.0f, FrameOf(1.0f));
  CHECK(At(g169, 115.0f) == Approx(115.0f));
  CHECK(At(g169, 1304.6f) == Approx(1304.6f));
  // Too few, uneven or not a tile's pitch: none.
  CHECK(LineRunPitch(xs, 3) == 0.0f);
  const float uneven[] = {334, 554, 700, 995};
  CHECK(LineRunPitch(uneven, 4) == 0.0f);
  const float close[] = {100, 110, 120, 130};
  CHECK(LineRunPitch(close, 4) == 0.0f);
}
