// PAINT's colour picker wide: car > PAINT > PAINT CAR > a part > the colours (NORMAL
// / METALLIC / SPECIAL / MANUFACTURER COLORS) and COLOR FINE TUNE. A 3D scene (the
// car in a dark studio) under a 2D layer along the bottom: a tab bar (LB, the tab
// labels, RB), the chosen-colour box beside the swatches, the button bar. The
// scene's camera is widened like the other menu scenes (fm4\src\game\aspect.cpp: the
// paint section's camera has a 1280x719 viewport); this lays out its 2D layer. The
// maths, apart from the executor (Executor::PaintAnchor, paint.cpp) to be
// unit-tested (renderer\tests\paint_layout_test.cpp). Units as dealership_layout.h:
// x in the game's 16:9 layout, u on the presented frame (0 .. 1280 k), u = s x + t.
//
// The request: the 3D background extended, the edge 2D elements expanded, the swatches
// kept centred. So: bars and lines across the screen run to the screen's edges; the
// swatch grid, the tab labels, COLOR FINE TUNE's sliders stay centred; the button
// bar's prompts go to the right edge (as on the wide dealership and PAINT CAR pages
// around it; wider than 2.4:1 at the centred 2.4:1 block's edge, as those pages). The
// chosen-colour box and the LB / RB boxes: beside the swatches / tab labels or at the
// edges, the choice (Options).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "exec/dealership_layout.h"

namespace renderer::exec::paint {

using dealership::Extent;
using dealership::Frame;
using dealership::FrameOf;
using dealership::Placement;

// The screen's 16:9 geometry (3506 METALLIC,
// 3826 SPECIAL, 4935 COLOR FINE TUNE).
inline constexpr float kPromptTop = 651.5f;   // the button bar: its line at y 652, prompts to 720
inline constexpr float kBoxLeft = 60.0f;      // the left column: lines at x 64 and 137
inline constexpr float kBoxColumn = 140.0f;   //   (the chosen-colour box 67-135; LB 80-122)
inline constexpr float kBoxColumn2 = 212.0f;  // COLOR FINE TUNE's second box (142-206, line 210)
inline constexpr float kBoxTall = 60.0f;      //   its parts are tall (103-116); swatches 11-32
inline constexpr float kArrowRight0 = 1140.0f, kArrowRight1 = 1217.0f;  // RB: lines 1143, 1215
// The RB box's right line (x 1215-1216, as tall as the tab bar: y 489-523, SPECIAL 560-594) gives
// the tab bar's rows.
inline constexpr float kTabLineX = 1215.0f;

enum class Part : uint8_t {
  kCentre,      // the swatches, tab labels and highlight, sliders: centred
  kFull,        // a flat band or line across the screen: to the screen's edges
  kRuleLeft,    // a flat line from the left edge: to its inner end's group
  kRuleRight,   // a flat line to the right edge (the red line by the prompts): from its group on
  kPrompts,     // the button bar's prompts, tick and home icon: the right-hand group
  kColourBox,   // the chosen-colour box (COLOR FINE TUNE: its two boxes) and its column's lines
  kLeftArrow,   // the LB box in the tab bar (its lines, arrow, "LB")
  kRightArrow,  // the RB box
};

inline const char* PartName(Part part) {
  switch (part) {
    case Part::kCentre: return "centre";
    case Part::kFull: return "full";
    case Part::kRuleLeft: return "rule left";
    case Part::kRuleRight: return "rule right";
    case Part::kPrompts: return "prompts";
    case Part::kColourBox: return "colour box";
    case Part::kLeftArrow: return "LB";
    case Part::kRightArrow: return "RB";
  }
  return "?";
}

struct Options {
  // The chosen-colour box at the left edge (else beside the swatches, where it is at 16:9).
  bool box_at_edge = false;
  // LB / RB at the screen's edges (else beside the tab labels).
  bool arrows_at_edge = false;
  // Wider than 2.4:1: the edge groups at the screen's edges (else at the centred 2.4:1 block's, as
  // the dealership screens and the loading screen).
  bool groups_at_screen_edge = false;
};

inline Frame FrameFor(float k, const Options& o) {
  return o.groups_at_screen_edge ? FrameOf(k, 1000.0f) : FrameOf(k);
}

// The tab bar's rows from a draw: the RB box's right line. False when the draw is not it.
inline bool TabRows(const Extent& e, bool flat, float* row0, float* row1) {
  const float h = e.y1 - e.y0;
  if (!flat || e.x1 - e.x0 > 2.0f || e.x0 < kTabLineX - 0.5f || e.x0 > kTabLineX + 0.5f || h < 25.0f ||
      h > 45.0f) {
    return false;
  }
  *row0 = e.y0;
  *row1 = e.y1;
  return true;
}

// Whether a PAINT CAR frame's first HUD draw is how PAINT BODY (a dealership-layout page) starts:
// the label strip's red rule (x -5 .. 105, y 51-53) or, while it fades in, its dark ground (a
// quad far wider than the screen). The colour picker starts with a full-screen panel (x 0-1280,
// y -1..721: the black behind its loading logo) or its tab line (x 520-760, y 488). Transition
// captures: PAINT BODY 5544, 6010, 6011, 6024; the picker 5545, 5556, 5573, 5575, 3337.
inline bool StartsLikePaintBody(const Extent& e, bool flat) {
  if (!flat) return false;
  if (e.x1 - e.x0 > 2.0f * 1280.0f) return true;
  return e.x0 <= 0.5f && e.x1 >= 90.0f && e.x1 <= 120.0f && e.y1 - e.y0 <= 4.0f && e.y1 <= 70.0f;
}

// Whether a draw is a line of the career home's menu column (x 105-353, its rows' lines 248
// wide; sliding in from the left on entry, x -274 .. -26 at first). Going back home from
// PAINT CAR, the paint section's camera keeps running behind the loading logo for a while
// (about 50 frames, 0.4-0.9 s), and the career home's menu drawn over it was laid out as the
// colour picker: its A SELECT / B BACK prompts at the screen's right edge, its rows stretched
// from the left edge while sliding in, then all of it jumping into place once the camera
// stopped. Such a line is in none of the colour picker's frames (seq-12797 12797-12824, F10s
// 3337, 3506, 3826, 4935); the column's lines come before its prompts in every frame.
inline bool CareerMenuLine(const Extent& e, bool flat) {
  const float w = e.x1 - e.x0;
  return flat && w >= 247.5f && w <= 248.5f && e.y1 - e.y0 <= 2.5f && e.x0 <= 105.5f;
}

// The livery editor's layer strip (PAINT CAR > a part's layers, NEW LAYER and its slots,
// y 570-644). Its backing is one quad across the 16:9 width (draw 937, the car strip's
// 8x123 tile background, as the dealership's) and the lines between its slots are 1 unit
// wide at a pitch of 135 (x 1247, 1112 ... 32, drawn right to left); the slots beyond
// the 16:9 edges are drawn by the game too (their icons at x 1285-1345). Centred, the
// backing stopped at the 16:9 edges and the floor showed through the strip's widened
// ends. So the backing is stretched to the screen's edges (Part::kFull) and the lines go
// on at their pitch to both edges (copies of the run's first line, StripLineShifts).
inline bool StripBacking(const Extent& e, bool textured, bool tile_texture) {
  return textured && tile_texture && e.x0 <= 0.5f && e.x1 >= 1279.5f && e.y1 - e.y0 <= 150.0f;
}
// A line between the slots: a plain rectangle at most 2 units wide, 40-120 tall, in the strip's
// place just above the button bar (y 540 .. 651.5; other PAINT CAR grids, DECAL SELECT's, are
// higher up).
inline bool StripLine(const Extent& e, bool flat) {
  const float h = e.y1 - e.y0;
  return flat && e.x1 - e.x0 <= 2.0f && h >= 40.0f && h <= 120.0f && e.y0 >= 540.0f &&
         e.y1 <= kPromptTop;
}
// A run of such lines (at least 4, evenly `pitch` apart, x from min_x to max_x) goes on to the
// frame's edges, the 16:9 layout centred in it: the shifts (16:9 units) from the line at stored_x
// to each line still to draw, at most `capacity`; returns their count.
inline uint32_t StripLineShifts(float min_x, float max_x, float pitch, float stored_x,
                                const Frame& f, float* shifts, uint32_t capacity) {
  if (pitch < 60.0f || pitch > 300.0f) return 0;
  const float centre = (f.width - 1280.0f) * 0.5f;
  uint32_t n = 0;
  for (float x = max_x + pitch; x <= 1280.0f + centre && n < capacity; x += pitch) {
    shifts[n++] = x - stored_x;
  }
  for (float x = min_x - pitch; x + 2.0f >= -centre && n < capacity; x -= pitch) {
    shifts[n++] = x - stored_x;
  }
  return n;
}

// The pitch of `count` lines at xs (in any order) when they are evenly spaced (each gap within a
// unit of it), else 0.
inline float EvenPitch(const float* xs, uint32_t count) {
  if (count < 2 || count > 64) return 0.0f;
  float sorted[64];
  std::copy(xs, xs + count, sorted);
  std::sort(sorted, sorted + count);
  const float pitch = (sorted[count - 1] - sorted[0]) / float(count - 1);
  for (uint32_t i = 1; i < count; ++i) {
    if (std::abs(sorted[i] - sorted[i - 1] - pitch) > 1.0f) return 0.0f;
  }
  return pitch;
}

// CREATE VINYL GROUP's canvas grid: a quad x0..x1 (16:9 units) tiled with
// whole grid cells, centred in a frame `width` units wide. Its copies go a whole number of quad
// widths to either side (the grid runs on seamlessly) until they cover the frame: their shifts,
// at most `capacity`; returns their count. None where the quad covers the frame.
inline uint32_t VinylGridShifts(float x0, float x1, float width, float* shifts, uint32_t capacity) {
  const float w = x1 - x0;
  if (!(w >= 1.0f)) return 0;
  const float centre = (width - 1280.0f) * 0.5f;
  uint32_t n = 0;
  for (uint32_t i = 1; n < capacity && x0 + centre - float(i - 1) * w > 0.0f; ++i) {
    shifts[n++] = -float(i) * w;
  }
  for (uint32_t i = 1; n < capacity && x1 + centre + float(i - 1) * w < width; ++i) {
    shifts[n++] = float(i) * w;
  }
  return n;
}

// What a draw is, from its 16:9 extent (whole, not clipped to a tiling band's rows), whether it is
// a plain rectangle, and the tab bar's rows (row1 <= row0: none known).
inline Part Classify(const Extent& e, bool flat, float row0, float row1) {
  const bool tab = row1 > row0 && e.y0 >= row0 - 1.0f && e.y1 <= row1 + 1.0f;
  if (flat && e.x0 <= 1280.0f * 0.03f && e.x1 >= 1280.0f * 0.97f) return Part::kFull;
  if (flat && e.x0 <= 0.5f && e.x1 < 1279.5f) return Part::kRuleLeft;
  if (flat && e.x1 >= 1279.5f && e.x0 > 0.5f) return Part::kRuleRight;
  if (e.y0 >= kPromptTop) return Part::kPrompts;
  if (e.x0 >= kBoxLeft && e.x1 <= kBoxColumn) return tab ? Part::kLeftArrow : Part::kColourBox;
  if (!tab && e.x0 >= kBoxColumn - 0.5f && e.x1 <= kBoxColumn2 && e.y1 - e.y0 >= kBoxTall) {
    return Part::kColourBox;
  }
  if (tab && e.x0 >= kArrowRight0 && e.x1 <= kArrowRight1) return Part::kRightArrow;
  return Part::kCentre;
}

inline Placement Place(Part part, const Extent& e, const Frame& f, const Options& o, float row0,
                       float row1) {
  Placement p;
  p.clip0 = 0.0f;
  p.clip1 = f.width;
  const float centre = (f.width - 1280.0f) * 0.5f;  // the centred 16:9 layout's shift
  const float left = f.left;                         // the left-hand group's
  const float right = f.left + f.right_shift();      // the right-hand group's
  auto span = [&](float x0, float x1, float u0, float u1) {
    p.s = x1 > x0 ? (u1 - u0) / (x1 - x0) : 1.0f;
    p.t = u0 - p.s * x0;
  };
  const bool tab = row1 > row0 && e.y0 >= row0 - 1.0f && e.y1 <= row1 + 1.0f;
  switch (part) {
    case Part::kCentre:
      p.t = centre;
      break;
    case Part::kFull:
      span(0.0f, 1280.0f, 0.0f, f.width);
      break;
    case Part::kRuleLeft: {
      // The button bar's line (x -70 .. 1210) ends at the prompts' tick; COLOR FINE TUNE's tab
      // line (0 .. 520) at its centred title tab.
      const float inner = e.y0 >= kPromptTop ? right : centre;
      span(0.0f, e.x1, 0.0f, inner + e.x1);
      break;
    }
    case Part::kRuleRight: {
      // The red line by the prompts (x 1215-1325) starts at the prompts' group; a tab line right
      // of the title tab (760 .. 1280) at the tab; SPECIAL's scroll track (138 ..) at the swatches.
      float inner = centre;
      if (e.y0 >= kPromptTop) {
        inner = right;
      } else if (tab && e.x0 >= kArrowRight0) {
        inner = o.arrows_at_edge ? right : centre;
      }
      span(e.x0, std::min(e.x1, 1280.0f), inner + e.x0, f.width);
      break;
    }
    case Part::kPrompts:
      p.t = right;
      break;
    case Part::kColourBox:
      p.t = o.box_at_edge ? left : centre;
      break;
    case Part::kLeftArrow:
      p.t = o.arrows_at_edge ? left : centre;
      break;
    case Part::kRightArrow:
      p.t = o.arrows_at_edge ? right : centre;
      break;
  }
  return p;
}

}  // namespace renderer::exec::paint
