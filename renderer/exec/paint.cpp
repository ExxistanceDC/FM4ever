// PAINT's colour picker wide: its HUD draws placed in a frame widened by the paint
// section's camera. The maths is exec\paint_layout.h; the camera is fm4\src\game\aspect.cpp's.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include <rex/graphics/registers.h>
#include <rex/graphics/xenos.h>
#include <rex/logging.h>

#include "exec/executor.h"
#include "gfx/test_aids.h"  // FM4_TEST_ENV

namespace renderer::exec {

using namespace rex::graphics;

void Executor::LogPaint() {
  paint_logged_ = hud_paint_ && !hud_vinyl_;
  if (paint_logged_) {
    const dealership::Frame f = paint::FrameFor(hud_squeeze_, paint_options_);
    REXLOG_INFO("[hud] the paint layout: wide (factor {:.3f}; the prompts at {:.0f} of {:.0f})",
                hud_squeeze_, f.left + f.block, f.width);
  } else {
    REXLOG_INFO("[hud] the paint layout ends (factor {:.3f}; menu scene {})", hud_squeeze_,
                hud_menu_scene_);
  }
}

void Executor::LogVinylGroup() {
  vinyl_logged_ = hud_vinyl_;
  if (hud_vinyl_) {
    const dealership::Frame f = paint::FrameFor(hud_squeeze_, paint_options_);
    REXLOG_INFO("[hud] the CREATE VINYL GROUP layout: wide (factor {:.3f}; the prompts at {:.0f} of "
                "{:.0f})", hud_squeeze_, f.left + f.block, f.width);
  } else {
    REXLOG_INFO("[hud] the CREATE VINYL GROUP layout ends (factor {:.3f})", hud_squeeze_);
  }
}

void Executor::LogPaintFrame() {
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_PAINT_FRAMES") != nullptr;
  if (!debug || hud_squeeze_ < 0.0f) return;
  if (!(paint_camera_ || hud_paint_ || hud_dealer_ || dealer_last_frame_)) return;
  REXLOG_INFO("[paint frame] factor {:.3f} menu {} paint camera {} | dealer last {} keys {:X} | "
              "layout {} | first draw {} x {:.0f}..{:.0f} y {:.0f}..{:.0f}{}{}",
              hud_squeeze_, hud_menu_scene_, paint_camera_, dealer_last_frame_, dealer_keys_,
              hud_paint_ ? "paint" : hud_dealer_ ? "dealership" : hud_squeeze_ > 1.001f ? "menu" : "16:9",
              paint_first_known_ ? "" : "(none)", paint_first_[0], paint_first_[1], paint_first_[2],
              paint_first_[3], paint_first_flat_ ? " flat" : "",
              paint_switched_ ? " -> switched to paint" : "");
}

void Executor::PaintFirstDraw(const DrawInput& input, const DxbcShader& vs, const HudShader& hud,
                              const draw_util::Scissor& scissor) {
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_PAINT_FRAMES") != nullptr;
  if (!debug && (!hud_dealer_ || hud_squeeze_ <= 1.001f || !PaintSceneFrame())) return;
  HudExtent e{};
  const bool known = hud.placement != HudPlacement::kViewport &&
                     hud.placement != HudPlacement::kCentred &&
                     HudDrawExtent(input, vs, hud.placement, scissor, &e, false);
  const bool flat = hud.full_width_stretches && !hud.texcoords_c20;
  paint_first_[0] = e.x0;
  paint_first_[1] = e.x1;
  paint_first_[2] = e.y0;
  paint_first_[3] = e.y1;
  paint_first_known_ = known;
  paint_first_flat_ = flat;
  if (!hud_dealer_ || hud_squeeze_ <= 1.001f || !PaintSceneFrame()) return;
  if (known && paint::StartsLikePaintBody({e.x0, e.x1, e.y0, e.y1}, flat)) return;
  paint_switched_ = true;
  // The colour picker's first
  // frame after PAINT BODY.
  hud_dealer_ = false;
  hud_paint_ = true;
  LogDealership();
  LogPaint();
}

Executor::DealerMap Executor::PaintAnchor(const DrawInput& input, const DxbcShader& vs,
                                          const HudShader& hud, const draw_util::Scissor& scissor) {
  using namespace paint;
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_HUD_ANCHOR") != nullptr;
  const Frame f = FrameFor(hud_squeeze_, paint_options_);
  const float k = f.k;
  DealerMap out;
  HudExtent e{};
  const bool known = hud.placement != HudPlacement::kViewport &&
                     hud.placement != HudPlacement::kCentred &&
                     HudDrawExtent(input, vs, hud.placement, scissor, &e, false);
  const bool flat = hud.full_width_stretches && !hud.texcoords_c20;
  const Extent x = known ? Extent{e.x0, e.x1, e.y0, e.y1} : Extent{640, 640, 360, 360};
  // The career home's menu over the paint section's scene (CareerMenuLine): the rest of
  // the frame is laid out as the other menu-scene frames (HudAnchor, the 16:9 strip), this line
  // centred as there. The draws before it in such a frame (the loading logo's black panel and the
  // logo) are placed alike by both layouts.
  if (known && CareerMenuLine(x, flat)) {
    hud_paint_ = false;
    if (debug) {
      std::fprintf(stderr, "[hud] draw %zu: the career home's menu - the menus' layout from here\n",
                   input.index);
    }
    // As HudAnchor places it in a menu-scene frame (the 16:9 strip): squeezed about the centre,
    // from the screen's left edge when it starts at it and stays in place (not while it slides in:
    // EdgeStretchSettled), its scissor with it.
    out.map = HudMap{1.0f / k, 640.0f * (1.0f - 1.0f / k)};
    if (x.x0 <= 0.5f && x.x1 > 1.0f && EdgeStretchSettled(hud.hash, e.x0, e.x1, e.y0, e.y1)) {
      out.map = HudMap{(out.map.a * x.x1 + out.map.b) / x.x1, 0.0f};
    }
    out.clip0 = out.map.b;
    out.clip1 = out.map.a * 1280.0f + out.map.b;
    return out;
  }
  // The tab bar's rows: from this frame's RB line once drawn (it comes before the LB box), else
  // the last frame's.
  float row0, row1;
  if (known && TabRows(x, flat, &row0, &row1)) {
    paint_row0_ = row0;
    paint_row1_ = row1;
  }
  const bool rows_now = paint_row1_ > paint_row0_;
  row0 = rows_now ? paint_row0_ : paint_row_last0_;
  row1 = rows_now ? paint_row1_ : paint_row_last1_;
  Part part = known ? Classify(x, flat, row0, row1) : Part::kCentre;
  // The livery editor's layer strip: its backing across the screen, the lines between
  // its slots on to the screen's edges (StripBacking, StripLineShifts).
  if (dealer_copy_draw_) {
    part = Part::kCentre;
  } else {
    if (known && part == Part::kCentre && hud.texcoords_c20 && x.x0 <= 0.5f && x.x1 >= 1279.5f &&
        StripBacking(x, true, DealershipKey(input) == kDealerTile)) {
      part = Part::kFull;
    }
    PaintLineRun& run = paint_lines_;
    DealerRun& line = run.line;
    const bool is_line = known && StripLine(x, flat);
    const int32_t top = int32_t(std::lround(x.y0)), height = int32_t(std::lround(x.y1 - x.y0));
    // Lines of one shape in a row, in any order (the livery editor draws them right to left, CREATE
    // VINYL GROUP in no order: x 707, 842, 572, 1112 ... 32); EndPaintLineRun checks that they are
    // evenly spaced.
    const bool continues = is_line && line.count && line.count < PaintLineRun::kMaxLines &&
                           line.shader == hud.hash && line.top == top && line.height == height;
    if (continues) {
      run.xs[line.count++] = x.x0;
      run.last_x0 = x.x0;
      line.min_x0 = std::min(line.min_x0, x.x0);
      line.max_x0 = std::max(line.max_x0, x.x0);
    } else {
      EndPaintLineRun(f);
      if (is_line) {
        line.shader = hud.hash;
        line.top = top;
        line.height = height;
        line.count = 1;
        line.min_x0 = line.max_x0 = x.x0;
        run.first_x0 = run.last_x0 = x.x0;
        run.xs[0] = x.x0;
        line.Keep(input);
      }
    }
  }
  // CREATE VINYL GROUP (dump 10900). Its canvas: a plain
  // panel over the screen (draw 69), its grid - one 200x200 cell (kVinylGrid) tiled 14 x 8 by the
  // sprite shader over a 1400x800 quad, x -60..1340, a cell per 100 units (draw 71) -, the layers'
  // picture 1280x860 (draw 70, centred like the rest) and a shade over it all (draw 72: a 16x128
  // vertical gradient stretched over the 16:9 screen). Stretched, the grid's cells were 1.34 times
  // wider than tall; so the grid keeps its cells, centred like the rest, its quad drawn again a
  // whole number of quad widths (whole cells) to either side up to the frame's edges
  // (vinyl_grid_copies_, drawn after it), and the shade - the same in every column - is stretched
  // over the frame. The layer strip and the button bar are the livery editor's.
  if (hud_vinyl_ && known && !flat && !dealer_copy_draw_ &&
      hud.placement == HudPlacement::kRows12 && !hud.texcoords_c20) {
    xenos::xe_gpu_texture_fetch_t fetch;
    std::memcpy(&fetch, &input.regs->values[XE_GPU_REG_SHADER_CONSTANT_FETCH_00_0], sizeof(fetch));
    const uint32_t texture_width = fetch.size_2d.width + 1;
    if (x.x0 <= 0.5f && x.x1 >= 1279.5f && x.y0 <= 1.0f && x.y1 >= 719.0f && texture_width <= 16) {
      part = Part::kFull;
    } else if (DealershipKey(input) == kVinylGrid) {
      // Whole repeats of the cell across the quad (its texture coordinates' scale, c20.x) keep the
      // copies seamless.
      const float repeats = input.regs->Get<float>(XE_GPU_REG_SHADER_CONSTANT_000_X + 20 * 4);
      const float width = x.x1 - x.x0;
      if (repeats >= 1.0f && std::abs(repeats - std::round(repeats)) < 0.001f && width >= 100.0f) {
        vinyl_grid_copies_ = VinylGridShifts(x.x0, x.x1, f.width, vinyl_grid_shifts_, kVinylGridCopies);
      }
    }
  }
  Placement p = Place(part, x, f, paint_options_, row0, row1);
  p.t += dealer_shift_;  // a copy of a line between the layer strip's slots, or of the vinyl grid
  out.map = HudMap{p.s / k, p.t / k};
  out.clip0 = p.clip0 / k;
  out.clip1 = p.clip1 / k;
  if (debug) {
    std::fprintf(stderr, "[hud] draw %zu %016llX: x %.1f..%.1f y %.1f..%.1f -> paint %s (s %.3f t %.1f)\n",
                 input.index, static_cast<unsigned long long>(hud.hash), e.x0, e.x1, e.y0, e.y1,
                 PartName(part), p.s, p.t);
  }
  return out;
}

void Executor::EndPaintLineRun(const dealership::Frame& frame) {
  PaintLineRun& run = paint_lines_;
  const uint32_t count = run.line.count;
  run.line.count = 0;
  if (count < 4 || paint_line_copies_) return;
  run.pitch = paint::EvenPitch(run.xs, count);
  if (!(run.pitch > 0.0f)) return;
  paint_line_copies_ = paint::StripLineShifts(run.line.min_x0, run.line.max_x0, run.pitch, run.first_x0,
                                              frame, paint_line_shifts_, kPaintLineCopies);
  static const bool debug = FM4_TEST_ENV("FM4_DEBUG_HUD_ANCHOR") != nullptr;
  if (debug && paint_line_copies_) {
    std::fprintf(stderr, "[hud] the layer strip's %u lines (x %.0f..%.0f, pitch %.1f): %u copies\n",
                 count, run.line.min_x0, run.line.max_x0, run.pitch, paint_line_copies_);
  }
}

}  // namespace renderer::exec
