// The race loading screen's wide layout (exec\loading_layout.h): its draws (extents
// from a dump of a Quick Race's loading, frame 6400, the CAR page) and where they go at 16:9, at
// 3440x1440 and at 32:9; the gradient's strips.
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "exec/loading_layout.h"

using namespace renderer::exec::loading;
using Catch::Approx;

namespace {
float At(const Placement& p, float x) { return p.s * x + p.t; }
}  // namespace

TEST_CASE("loading screen draws are told apart by their 16:9 extents") {
  CHECK(Classify({0, 1280, 0, 720}, false, true) == Part::kPicture);          // draw 84
  CHECK(Classify({0, 1280, 0, 720}, true, false) == Part::kFull);             // 85, 86
  CHECK(Classify({-83, 1214, 649, 650}, true, false) == Part::kBottomLine);   // 77
  CHECK(Classify({1220, 1330, 649, 651}, true, false) == Part::kRuleRight);   // 75
  CHECK(Classify({1214, 1215, 649, 682}, true, false) == Part::kRight);       // 78, the tick
  CHECK(Classify({1180.2f, 1209.8f, 653, 683}, false, false) == Part::kRight);  // 118, spinner
  CHECK(Classify({154, 1106, 159.9f, 160}, true, false) == Part::kPanelRule); // 80
  CHECK(Classify({154, 1106, 160.5f, 165.5f}, true, false) == Part::kPanelRule);  // 88
  CHECK(Classify({155, 1107, 567.5f, 568.5f}, true, false) == Part::kPanelRule);  // 76
  CHECK(Classify({839, 1089, 376.5f, 377.5f}, true, false) == Part::kCentre); // 82
  CHECK(Classify({158, 787, 200, 536}, false, false) == Part::kCentre);       // 72, the photo
  CHECK(Classify({813, 814, 198, 539}, true, false) == Part::kCentre);        // 79
}

TEST_CASE("loading screen layout holds through the fade-out after the picture is gone") {
  // The bottom line of every page (the CAR page's draw 77; seq-21339's ENVIRONMENT
  // page), not another screen's button-bar line (PAINT's, x -70 to 1209).
  CHECK(OwnBottomLine({-83, 1214, 649, 650}));
  CHECK_FALSE(OwnBottomLine({-70, 1209, 649, 650}));
  CHECK_FALSE(OwnBottomLine({-83, 1214, 600, 601}));
  // The picture makes the next frame a loading frame; after it, a loading frame with the bottom
  // line and a full-screen panel (the fade-out's frames) does; nothing else does.
  CHECK(LayoutNextFrame(true, false, false, false));
  CHECK(LayoutNextFrame(false, true, true, true));
  CHECK_FALSE(LayoutNextFrame(false, true, true, false));
  CHECK_FALSE(LayoutNextFrame(false, true, false, true));
  CHECK_FALSE(LayoutNextFrame(false, false, true, true));
}

TEST_CASE("loading screen placement at 16:9 changes nothing") {
  const Frame f = FrameOf(1.0f);
  const Options o;
  for (const Part part : {Part::kCentre, Part::kPicture, Part::kFull, Part::kBottomLine,
                          Part::kRuleRight, Part::kRight, Part::kPanelRule}) {
    const Extent e = part == Part::kBottomLine  ? Extent{-83, 1214, 649, 650}
                     : part == Part::kRuleRight ? Extent{1220, 1330, 649, 651}
                                                : Extent{154, 1106, 160, 166};
    const Placement p = Place(part, e, f, o);
    INFO(PartName(part));
    CHECK(At(p, 200.0f) == Approx(200.0f));
    CHECK(At(p, 1214.0f) == Approx(1214.0f));
  }
}

TEST_CASE("loading screen placement at 3440x1440 and 32:9") {
  for (const float k : {3440.0f / 1440.0f / (16.0f / 9.0f), 2.0f}) {
    const Frame f = FrameOf(k);
    Options o;
    const float centre = (f.width - 1280.0f) * 0.5f;
    const float right = f.left + f.block - 1280.0f;
    // The picture and the panels centred.
    CHECK(At(Place(Part::kPicture, {0, 1280, 0, 720}, f, o), 0) == Approx(centre));
    CHECK(At(Place(Part::kCentre, {158, 787, 200, 536}, f, o), 158) == Approx(158 + centre));
    // The full-screen panels over the whole frame.
    const Placement full = Place(Part::kFull, {0, 1280, 0, 720}, f, o);
    CHECK(At(full, 0) == Approx(0.0f));
    CHECK(At(full, 1280) == Approx(f.width));
    // The bottom line from the screen's left edge to the right-hand group; the tick and spinner
    // at the right edge (of the 2.4:1 block); the red rule on to the screen's edge.
    const Placement line = Place(Part::kBottomLine, {-83, 1214, 649, 650}, f, o);
    CHECK(At(line, 0) == Approx(0.0f));
    CHECK(At(line, 1214) == Approx(1214 + right));
    CHECK(At(Place(Part::kRight, {1214, 1215, 649, 682}, f, o), 1214) == Approx(1214 + right));
    const Placement rule = Place(Part::kRuleRight, {1220, 1330, 649, 651}, f, o);
    CHECK(At(rule, 1220) == Approx(1220 + right));
    CHECK(At(rule, 1280) == Approx(f.width));
    // The panel's rules: centred, or to the screen's edges.
    CHECK(At(Place(Part::kPanelRule, {154, 1106, 160, 166}, f, o), 154) == Approx(154 + centre));
    o.panel_rules_to_edges = true;
    const Placement wide = Place(Part::kPanelRule, {154, 1106, 160, 166}, f, o);
    CHECK(At(wide, 154) == Approx(0.0f));
    CHECK(At(wide, 1106) == Approx(f.width));
  }
}

TEST_CASE("loading screen defaults are the chosen look (1D, 2A, 3A)") {
  const Options o;
  CHECK(o.gradient_width == Approx(300.0f));
  CHECK(o.gradient_strength == Approx(1.0f));
  CHECK_FALSE(o.panel_rules_to_edges);
  CHECK_FALSE(o.right_group_at_screen_edge);
}

TEST_CASE("loading screen gradient strips cover the picture's edges, darkest at the edge") {
  const Frame f = FrameOf(3440.0f / 1440.0f / (16.0f / 9.0f));
  Options o;
  o.gradient_width = 120.0f;
  o.gradient_strength = 1.0f;
  const Strip l0 = GradientStrip(f, o, 24, 0, false), l23 = GradientStrip(f, o, 24, 23, false);
  CHECK(l0.u0 == Approx(220.0f));
  CHECK(l23.u1 == Approx(340.0f));
  CHECK(l0.alpha > 0.99f);
  CHECK(l23.alpha < 0.01f);
  const Strip r0 = GradientStrip(f, o, 24, 0, true);
  CHECK(r0.u1 == Approx(1500.0f));
  CHECK(r0.alpha == Approx(l0.alpha));
  o.gradient_strength = 0.5f;
  CHECK(GradientStrip(f, o, 24, 0, false).alpha < 0.5f);
}

TEST_CASE("loading screen over a 16:9 3D view: the scene in the frame's 16:9 middle (fault 13)") {
  // 3440x1440: the 1280-wide frame shown 1.34375 times as wide.
  const float k = 3440.0f / 1440.0f / (16.0f / 9.0f);
  const SceneMiddle m = SceneInMiddle(k);
  // Shown at k: the scene keeps its 16:9 shape (a k = 1) and is centred (its centre at 640).
  CHECK(m.a * k == Approx(1.0f));
  CHECK(m.a * 640.0f + m.b == Approx(640.0f));
  // Its edges at the middle 16:9 strip's, in whole pixels.
  CHECK(m.c0 == Approx(std::round(m.a * 0.0f + m.b)));
  CHECK(m.c1 == Approx(std::round(m.a * 1280.0f + m.b)));
  CHECK(m.c0 == Approx(164.0f));
  CHECK(m.c1 == Approx(1116.0f));
  // 32:9: half the frame.
  const SceneMiddle w = SceneInMiddle(2.0f);
  CHECK(w.c0 == Approx(320.0f));
  CHECK(w.c1 == Approx(960.0f));
  // 16:9: unchanged.
  const SceneMiddle n = SceneInMiddle(1.0f);
  CHECK(n.a == Approx(1.0f));
  CHECK(n.b == Approx(0.0f));
  CHECK(n.c0 == Approx(0.0f));
  CHECK(n.c1 == Approx(1280.0f));
}
