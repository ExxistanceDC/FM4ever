// The race loading screen wide: the pages a race shows while it loads (CAR, LOCATION,
// ENVIRONMENT). One 2D layer over a full-screen picture (a red "4", 1280x720, darkened
// by a 95 % black panel over it): a centred panel, a line along the bottom from the
// left edge, the spinner with a short vertical tick and a red rule at the right. The
// maths of its wide layout, apart from the executor (Executor::LoadingAnchor) to be
// unit-tested (renderer\tests\loading_layout_test.cpp). Units as dealership_layout.h:
// x in the game's 16:9 layout, u on the presented frame, u = s x + t.
//
// The player's design: the picture keeps its size, centred; a black gradient fades its left and
// right edges into the black beyond (the screen's own ground is black: an opaque full-screen black
// panel behind the picture); the panels stay centred; full-width parts run to the screen's edges;
// the spinner, its tick and red rule go to the right edge. Wider than 2.4:1, as the dealership
// screens: the right-hand group at the right edge of the centred 2.4:1 block.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "exec/dealership_layout.h"

namespace renderer::exec::loading {

using dealership::Extent;
using dealership::Frame;
using dealership::FrameOf;
using dealership::Placement;

enum class Part : uint8_t {
  kCentre,      // the panels: centred on the frame
  kPicture,     // the background picture: its own size, centred
  kFull,        // a plain panel over the whole screen (the black ground, the darkening, fades)
  kBottomLine,  // the line along the bottom (x -83 to 1214): from the screen's left edge to the
                // right-hand group
  kRuleRight,   // the red rule by the spinner (x 1220-1330): from the right-hand group to the edge
  kRight,       // the spinner and its tick: at the right edge
  kPanelRule,   // the panel's long lines (its title rule, the line under it): centred, or extended
};

inline const char* PartName(Part part) {
  switch (part) {
    case Part::kCentre: return "centre";
    case Part::kPicture: return "picture";
    case Part::kFull: return "full";
    case Part::kBottomLine: return "bottom line";
    case Part::kRuleRight: return "rule right";
    case Part::kRight: return "right";
    case Part::kPanelRule: return "panel rule";
  }
  return "?";
}

struct Options {
  // The gradient over the picture's left and right edges: how far in it reaches (16:9 units) and
  // how dark it gets at the edge (0-1, 1 = black).
  // The chosen look: 300 units at full strength, the panel's
  // rules centred, at 32:9 the right-hand group at the 2.4:1 block's edge.
  float gradient_width = 300.0f;
  float gradient_strength = 1.0f;
  // The panel's long lines run to the screen's edges (else they stay with the panel).
  bool panel_rules_to_edges = false;
  // Wider than 2.4:1: the right-hand group at the screen's right edge (else at the centred 2.4:1
  // block's, as the dealership screens).
  bool right_group_at_screen_edge = false;
};

inline Frame FrameFor(float k, const Options& o) {
  return o.right_group_at_screen_edge ? FrameOf(k, 1000.0f) : FrameOf(k);
}

// What a draw is, from its 16:9 extent (whole) and kind: `flat` = a plain rectangle, `picture` =
// the background picture (known by its texture hash).
inline Part Classify(const Extent& e, bool flat, bool picture) {
  if (picture) return Part::kPicture;
  const bool thin = e.y1 - e.y0 <= 4.0f;
  if (flat && e.x0 <= 0.5f && e.x1 >= 1279.5f && e.y0 <= 1.0f && e.y1 >= 719.0f) return Part::kFull;
  if (flat && thin && e.x0 < 0.5f && e.x1 > 1100.0f && e.x1 < 1279.5f) return Part::kBottomLine;
  if (flat && thin && e.x1 >= 1279.5f && e.x0 > 1100.0f) return Part::kRuleRight;
  if (e.x0 >= 1150.0f && e.y0 >= 640.0f) return Part::kRight;
  // The title rule is two hairlines and a 5-unit fill between them (x 154-1106, y 160-166).
  if (flat && e.y1 - e.y0 <= 6.0f && e.x1 - e.x0 >= 600.0f) return Part::kPanelRule;
  return Part::kCentre;
}

// The screen's own bottom line (x -83 to 1214, y 649-650 on every page), told apart from other
// screens' button-bar lines (PAINT's runs from x -70 to 1209).
inline bool OwnBottomLine(const Extent& e) {
  return std::fabs(e.x0 + 83.0f) <= 2.0f && std::fabs(e.x1 - 1214.0f) <= 2.0f &&
         std::fabs(e.y0 - 649.0f) <= 2.0f && e.y1 - e.y0 <= 4.0f;
}

// Whether the next frame is laid out as the loading screen too. A frame that drew the picture
// makes it one. So does a frame laid out as the loading screen that drew the screen's own bottom
// line and a plain panel over the whole screen (its black ground): after the game hands the
// session over, the picture is gone while the panel, the bottom row and the spinner fade out over
// about a second (frames 21449-21503) -
// laid out as the 16:9 frame, the bottom row jumped in from the screen's edges. The chain ends
// with the first frame without them (black by then), so the race behind it is never held wide.
inline bool LayoutNextFrame(bool picture, bool laid_out, bool bottom_line, bool full_panel) {
  return picture || (laid_out && bottom_line && full_panel);
}

// The 3D view behind the screen in a loading-layout frame of factor k when its camera is 16:9 (the
// loading screen's fade-out over RUN BENCHMARK's replay): the scene's composite
// placed x' = a x + b (guest pixels of the 1280-wide frame that is shown k times as wide) in the
// frame's 16:9 middle, columns c0-c1 (whole pixels: the black beside it meets it exactly).
struct SceneMiddle {
  float a = 1.0f, b = 0.0f;
  float c0 = 0.0f, c1 = 1280.0f;
};
inline SceneMiddle SceneInMiddle(float k) {
  SceneMiddle m;
  if (!(k > 1.0f)) return m;
  const float half = 640.0f / k;
  m.a = 1.0f / k;
  m.b = 640.0f - half;
  m.c0 = std::round(640.0f - half);
  m.c1 = std::round(640.0f + half);
  return m;
}

inline Placement Place(Part part, const Extent& e, const Frame& f, const Options& o) {
  Placement p;
  p.clip0 = 0.0f;
  p.clip1 = f.width;
  const float centre = (f.width - 1280.0f) * 0.5f;      // the centred 16:9 layout's shift
  const float right = f.left + f.right_shift();          // the right-hand group's shift
  auto span = [&](float x0, float x1, float u0, float u1) {
    p.s = x1 > x0 ? (u1 - u0) / (x1 - x0) : 1.0f;
    p.t = u0 - p.s * x0;
  };
  switch (part) {
    case Part::kCentre:
    case Part::kPicture:
      p.t = centre;
      break;
    case Part::kPanelRule:
      if (o.panel_rules_to_edges) {
        span(e.x0, e.x1, 0.0f, f.width);
      } else {
        p.t = centre;
      }
      break;
    case Part::kFull:
      span(0.0f, 1280.0f, 0.0f, f.width);
      break;
    case Part::kBottomLine:
      span(0.0f, e.x1, 0.0f, right + e.x1);
      break;
    case Part::kRuleRight:
      span(e.x0, std::min(e.x1, 1280.0f), right + e.x0, f.width);
      break;
    case Part::kRight:
      p.t = right;
      break;
  }
  return p;
}

// The gradient as strips of black over the picture's edges, `strips` a side: strip i (0 at the
// edge) of side `right` covers [u0, u1] (presented units) at opacity `alpha`.
struct Strip {
  float u0, u1, alpha;
};
inline Strip GradientStrip(const Frame& f, const Options& o, uint32_t strips, uint32_t i, bool right) {
  const float edge0 = (f.width - 1280.0f) * 0.5f, edge1 = edge0 + 1280.0f;
  const float w = o.gradient_width / float(std::max(strips, 1u));
  const float t = (float(i) + 0.5f) / float(std::max(strips, 1u));  // 0 at the edge, 1 inside
  const float smooth = t * t * (3.0f - 2.0f * t);
  const float alpha = std::clamp(o.gradient_strength * (1.0f - smooth), 0.0f, 1.0f);
  if (right) return {edge1 - w * float(i + 1), edge1 - w * float(i), alpha};
  return {edge0 + w * float(i), edge0 + w * float(i + 1), alpha};
}

}  // namespace renderer::exec::loading
