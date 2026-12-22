// The game's HUD vertex shaders as the executor's ultrawide HUD squeeze knows them
// (Executor::set_hud_shaders).
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace renderer::exec {

// Test aid (fm4_debug_hide_ui): the executor draws none of the game's HUD / UI shaders'
// draws on the screen, for a clean capture of a 3D scene. Set from game\debug_camera.cpp.
inline std::atomic<bool> g_hide_hud{false};
// EXTREME CAMERA (game\extreme_camera.cpp): the same draws left out while the free camera
// is on - set as it goes on, cleared as it goes off. A flag of its own: sharing
// g_hide_hud, which game\debug_camera.cpp rewrites at every menu camera call, left it false for a
// moment each frame, and the HUD draws recorded in that moment showed - the car view's prompts and
// text flickering in for the first seconds of the camera (471 of the
// 39 600 HUD draws of frames 7801-8400 drawn, the camera on throughout).
inline std::atomic<bool> g_hide_hud_camera{false};






// Photo mode's own full-screen view (START, game\photo_hud.cpp): the game takes its overlay away
// but for the focus reticle, whose draws the executor then leaves out too (Executor::PhotoReticle) - set
// once as the view starts, cleared once as it ends.
inline std::atomic<bool> g_photo_full_screen{false};
// The clean view ended by the game's own return to its overlay (START or B: RETURN_FROM_FULLSCREEN, the scene
// 516_i_effectsmode's DEFAULT slide): the reticle kept out until the frames drawn catch up with the game. The
// frames recorded before the scene changed still draw the reticle at full opacity - drawn after the clean view
// ended, they flashed it on its own for a frame or more, before the slide takes it away (its opacity 0, not drawn),
// slides the overlay in over 200-700 ms and fades the reticle in over 700-900 ms. Set before g_photo_full_screen
// is cleared; the executor clears it after a whole frame without the reticle's draw, or kPhotoReturnFrames frames.
inline std::atomic<bool> g_photo_return{false};
inline constexpr uint32_t kPhotoReturnFrames = 16;

// Test aid (fm4_debug_draw_only_vertices): when the first entry is not 0, the executor
// draws only those indexed draws one of whose vertex buffers holds one of these vertex counts (a
// car model part's vertex pool, `carbin.py info --parts`), so one part shows alone; draws that
// are not indexed (clears, the post chain's quads) stay. 0 ends the list. With g_draw_only_black
// the colour clears are made black too (the scene's clear quad and the EDRAM clears of resolves);
// the game's auto exposure then adapts to the dark frame within seconds and blows out, so that is
// for a replay of one dumped frame (fpk render), whose exposure is the one the game had. Set from
// game\debug_camera.cpp.
inline constexpr int kDrawOnlyCounts = 8;
inline std::atomic<uint32_t> g_draw_only_vertices[kDrawOnlyCounts]{};
inline std::atomic<bool> g_draw_only_black{false};
inline bool DrawOnlyActive() { return g_draw_only_vertices[0].load(std::memory_order_relaxed) != 0; }
inline bool DrawOnlyBlack() {
  return DrawOnlyActive() && g_draw_only_black.load(std::memory_order_relaxed);
}

// Test aid (the development build's fm4_debug_tint_shaders, fpk's FPK_TINT_SHADERS): every
// draw whose vertex or pixel shader has one of these microcode hashes is drawn tinted - its colour
// times kDebugTintColour, opaque - to find which draw made a pixel. 0 ends the list. Set from
// gpu\debug_tint.cpp (the development build only) or fpk; nothing sets it in the end-user build.
inline constexpr int kDebugTintShaders = 4;
inline std::atomic<uint64_t> g_debug_tint_shaders[kDebugTintShaders]{};
inline constexpr float kDebugTintColour[3] = {1.0f, 0.0f, 1.0f};  // magenta: green taken out
inline bool DebugTinted(uint64_t vertex_shader, uint64_t pixel_shader) {
  for (const auto& entry : g_debug_tint_shaders) {
    const uint64_t hash = entry.load(std::memory_order_relaxed);
    if (!hash) return false;
    if (hash == vertex_shader || hash == pixel_shader) return true;
  }
  return false;
}

// How a HUD vertex shader places its vertices (its microcode), for the draw's screen extent.
enum class HudPlacement : uint8_t {
  kRows12,    // float3 position, clip = x * c12 + y * c13 + z * c14 + c15 (panels, quads, sprites)
  kGlyph,     // 16_16_FLOAT (a, b), clip = (|b| + c4.x) * c0 + a * c1 + c3 (text: one glyph a draw)
  kViewport,  // its own viewport says where it is (the minimap)
  kRowsC0,    // float3 position, clip = (p, 1) . c0 / c1 / c2 / c3 (stencil masks of text boxes)
  kCentred,   // no extent read: always squeezed about the centre (the wait popup's spinner)
  // A full-screen copy of an earlier frame (the wait popup's background, "Saving content"): drawn
  // as it is, and the frame is shown as wide as the frame it copies (Executor::Resolve notes the
  // factor of each full-frame resolve).
  kSnapshot,
  // float3 position, clip = x * c0 + y * c1 + z * c2 + c3 (the livery's vinyl and decal pictures in
  // the 2D layer: PAINT CAR's layer thumbnails, VINYL / DECAL SELECT's icons). Frame
  // sequences record placements by number: new ones go last.
  kRowsC0Basis,
  // Text in the bitmap fonts of Japanese, Korean and Traditional Chinese (one glyph a
  // draw, a quad): float2 (a, b) at vertex dword 0, clip = a * (c2.x, c3.x, -, c5.x) + b * (c2.y,
  // c3.y, -, c5.y) + (c2.w, c3.w, -, c5.w). A string's Latin letters are the vector font's (kGlyph).
  kBitmapGlyph,
};

// Text: one of the game's two glyph shaders. A string keeps together and goes with its text box's
// mask, whichever font draws it.
inline bool HudText(HudPlacement placement) {
  return placement == HudPlacement::kGlyph || placement == HudPlacement::kBitmapGlyph;
}

// Whether a glyph (its shader's placement, its font's constants `key`, its rows y0..y1) is of the
// last glyph's string by its font: the same shader and constants, or - a string mixing the two
// fonts, a CJK string's Latin letters and digits - the other glyph shader in rows
// overlapping the last glyph's. The columns are the caller's test.
inline bool HudGlyphSameString(HudPlacement last_kind, const std::array<float, 10>& last_key, float last_y0,
                               float last_y1, HudPlacement kind, const std::array<float, 10>& key, float y0,
                               float y1) {
  if (kind == last_kind) return key == last_key;
  return std::max(y0, last_y0) < std::min(y1, last_y1);
}

struct HudShader {
  uint64_t hash = 0;
  HudPlacement placement = HudPlacement::kRows12;
  bool full_width_stretches = false;  // reaching both screen edges: stays stretched (panels)
  // Texture coordinates = a float2 at vertex dword 6 times c20 / c21 plus c23 (textured quads):
  // checked to be within [0, 1] for edge clamping at a resolution scale.
  bool texcoords_c20 = false;
};

// A menu scene's draw touching a screen edge: its shader and extent in whole 16:9 units
// (Executor::EdgeStretchSettled).
struct HudEdgeDraw {
  uint64_t shader;
  int32_t x0, x1, y0, y1;
  bool operator==(const HudEdgeDraw&) const = default;
};

// Whether an edge draw stays attached to its edge since the frame before (`last`): the same
// shader and rows, and the same end at the screen's edge (`left` / `right`: which edge `now`
// touches) - a part narrowing or widening from the edge keeps that end, a part sliding in or out
// moves it. A draw at neither edge or at both must be drawn exactly as
// before.
inline bool HudEdgeKept(const HudEdgeDraw& now, const HudEdgeDraw& last, bool left, bool right) {
  if (now.shader != last.shader || now.y0 != last.y0 || now.y1 != last.y1) return false;
  if (left == right) return now == last;
  return left ? last.x0 == now.x0 && last.x1 > 1 : last.x1 == now.x1 && last.x0 < 1279;
}

// The race HUD's button bar: the replay toolbar (F10 16500 of a MY REPLAYS
// replay, draws 3105-3161). At 16:9 it runs across the screen's bottom like the menus' button
// bars: a band x 0-1280, y 652-720 (drawn after the parts below), a line from the left edge to a
// tick (x -71..1209 and 1209-1210, y 652-685), a red line on from x 1215 (1215-1325, y 652-654);
// the transport icons and RESTART from x 75 (left), the prompts A SELECT ... LT REWIND right-
// aligned to the tick (x 832-1200). By the race HUD's rules the band's rows kept their contents
// centred (the tooltip bar's rule) while the tick and the red line went with the right edge: the
// prompts stood about 220 units short of their end. As the bar's two ends are at the screen's two
// edges, its left-hand part keeps to the left edge and its right-hand part to the right, as the
// race HUD's corners above it (PLACE, LAPS) and the menus' button bars.
// Its end, drawn first: the tick or the red line (16:9 units).
inline bool ButtonBarEnd(float x0, float x1, float y0, float y1) {
  const bool tick = x0 >= 1208.5f && x1 <= 1210.5f && y0 >= 651.0f && y0 <= 653.0f &&
                    y1 - y0 >= 25.0f && y1 - y0 <= 40.0f;
  const bool red = x0 >= 1214.5f && x0 <= 1215.5f && x1 >= 1279.5f && y0 >= 651.0f && y0 <= 653.0f &&
                   y1 - y0 <= 3.0f;
  return tick || red;
}
// A draw in the bar's rows.
inline bool InButtonBar(float y0, float y1) { return y0 >= 651.5f && y1 <= 721.0f; }
// Which end of the bar a part goes with: by its centre (a part reaching a screen edge, by its inner
// end); true = the right-hand part.
inline bool ButtonBarRight(float x0, float x1) {
  if (x0 <= 0.5f && x1 > 1.0f && x1 < 1279.5f) return x1 >= 640.0f;
  if (x1 >= 1279.5f && x0 > 0.5f) return x0 >= 640.0f;
  return (x0 + x1) * 0.5f >= 640.0f;
}

// A label beside a box (the telemetry overlay, 12529 TIRES, MISC., 12669 HEAT). A string is
// anchored by its first glyph's third, which is wrong for text right-aligned against a part
// of another third: the right-hand tyres' labels (OUTER / MIDDLE / INNER at x 810-871,
// CAMBER ... WEAR at 778-863, PEAK at 819-863) end just past the right thirds line, left of
// their values and their tyre's bar frame (a quad at x 961-1011, drawn before them, with
// the right edge), and stayed centred while those went to the right edge; the left-hand tab
// of the page bar (TIRES, MISC. at 407-488, BODY ACCELERATION at 353-488) ends just before
// the bar's centred highlight (510-770, drawn before it) and went to the left edge. Such a
// string takes the anchor of the nearest box drawn before it beside its first glyph: in its
// rows (widened by kLabelRows: a tyre's five label rows reach about 25 units above and
// below its bar frame) and at most kLabelReach away. The other telemetry parts are farther
// from a box of another anchor (the side columns 229 units and more from the tab highlight
// or BODY ACCELERATION's G circle) or inside a box (taking its anchor as before).
inline constexpr float kLabelRows = 32.0f;
inline constexpr float kLabelReach = 200.0f;
// The gap between a glyph (x0, x1, y0, y1) and a box beside it, or -1 when the box is not beside
// it: out of its rows, or over it.
inline float LabelBoxGap(float gx0, float gx1, float gy0, float gy1, float bx0, float bx1, float by0,
                         float by1) {
  if (gy1 < by0 - kLabelRows || gy0 > by1 + kLabelRows) return -1.0f;
  if (bx0 >= gx1) return bx0 - gx1;
  if (bx1 <= gx0) return gx0 - bx1;
  return -1.0f;
}
// The nearest box (x0, x1, y0, y1 members) beside a glyph within kLabelReach, or null.
template <typename Box, typename Boxes>
const Box* BoxBesideLabel(float gx0, float gx1, float gy0, float gy1, const Boxes& boxes) {
  const Box* nearest = nullptr;
  float best = kLabelReach;
  for (const Box& b : boxes) {
    const float gap = LabelBoxGap(gx0, gx1, gy0, gy1, b.x0, b.x1, b.y0, b.y1);
    if (gap >= 0.0f && gap <= best) {
      best = gap;
      nearest = &b;
    }
  }
  return nearest;
}

// A box's frame drawn before the box (the game's badge / title unlock toast; frames 4221-
// 5115 of its test aid fm4_debug_badge_toast): its 1-unit sides (x 401.5-402.5 and 855.5-856.5, y
// 512-560), top and bottom (x 402-856), then the box (x 402-856), its shine and its text. A draw goes
// with a box drawn before it that holds it, but the sides come first, and by their own third the
// left one went to the left edge and the right one to the right (centres 402 and 856, the thirds
// lines 426.7 and 853.3): 220 units out from the centred toast at 21:9, two dark lines beside it.
// So a line - thinner than a box (kHudBoxMin) one way - that no box of its frame holds takes the
// anchor of the smallest box of the frame before that holds it (within 2 units): a toast is up for
// seconds, in place.
inline constexpr float kHudBoxMin = 8.0f;
template <typename Box, typename Boxes>
const Box* LineInBox(float x0, float x1, float y0, float y1, const Boxes& boxes) {
  if (x1 - x0 >= kHudBoxMin && y1 - y0 >= kHudBoxMin) return nullptr;
  const Box* holder = nullptr;
  for (const Box& b : boxes) {
    if (x0 >= b.x0 - 2.0f && x1 <= b.x1 + 2.0f && y0 >= b.y0 - 2.0f && y1 <= b.y1 + 2.0f &&
        (!holder || (b.x1 - b.x0) * (b.y1 - b.y0) < (holder->x1 - holder->x0) * (holder->y1 - holder->y0))) {
      holder = &b;
    }
  }
  return holder;
}

// The game's toasts: the badge / title unlock pop-up and the saving message of scene
// 032_D_POP_MESSAGE, drawn over whatever screen shows - a race, a replay, the menus, the shop. At
// 16:9 the badge pop-up's box is x 402-856, y 512-560, low in the middle; it is centred on the
// screen at every aspect, whatever the screen's layout does with its own parts (the dealership
// layout took it with the screens' left-hand group, by its rows: left of centre at 21:9). It is
// known by its pictures (Executor::ToastKey: the shine Toast_Gradient, the message's
// Icon_Message): the panel holding one is the toast's box. Its parts are the box, its frame (lines
// along the box's edges), and what is drawn inside it after the box or a line of its frame - in
// this frame, or once the toast was up in the last (the box and its frame come before the
// picture). What the screen itself drew in those rows earlier in the frame stays the screen's.
struct HudRect {
  float x0, x1, y0, y1;
};
inline bool HudRectHolds(const HudRect& r, const HudRect& e, float slack = 2.0f) {
  return e.x0 >= r.x0 - slack && e.x1 <= r.x1 + slack && e.y0 >= r.y0 - slack && e.y1 <= r.y1 + slack;
}
// The box itself (its edges within a unit).
inline bool ToastBox(const HudRect& r, const HudRect& e) {
  return std::abs(e.x0 - r.x0) <= 1.0f && std::abs(e.x1 - r.x1) <= 1.0f && std::abs(e.y0 - r.y0) <= 1.0f &&
         std::abs(e.y1 - r.y1) <= 1.0f;
}
// A line of its frame: thinner than a box one way, on one of the box's edges and along most of it.
inline bool ToastFrameLine(const HudRect& r, const HudRect& e) {
  if (!HudRectHolds(r, e)) return false;
  const float w = e.x1 - e.x0, h = e.y1 - e.y0;
  if (w < kHudBoxMin && (std::abs(e.x0 - r.x0) <= 1.0f || std::abs(e.x1 - r.x1) <= 1.0f)) {
    return h >= 0.9f * (r.y1 - r.y0);
  }
  if (h < kHudBoxMin && (std::abs(e.y0 - r.y0) <= 1.0f || std::abs(e.y1 - r.y1) <= 1.0f)) {
    return w >= 0.9f * (r.x1 - r.x0);
  }
  return false;
}

// The race HUD in a taller frame (below 16:9): the frame keeps 16:9's width
// and is shown k (0.75 to 1) as wide, so each part is drawn k as tall about the row it keeps to,
// y' = P + (y - P) k with P = 0 (the top edge), 360 (the middle) or 720 (the bottom edge), in 16:9
// units: its shape true and its 16:9 distance from its edge kept in proportion to the width, as the
// wide HUD keeps its parts to the side edges. Which edge a part keeps to goes by its centre's row,
// in the top and bottom 40 % rather than thirds: the turn grades' box frames (frame 12811: y
// 230-256) sit just below the upper thirds line, under their TURN label (212-231), and parted
// from it by thirds; nothing of the race HUD lies between 288 and 432 but the countdown and the
// centre messages (GO!: 270-404, centred on 337).
inline constexpr float kHudRowsTop = 288.0f;
inline constexpr float kHudRowsBottom = 432.0f;
inline float HudRowsAnchor(float centre) {
  return centre < kHudRowsTop ? 0.0f : centre > kHudRowsBottom ? 720.0f : 360.0f;
}
// y' = c y + d (16:9 units).
struct HudRowsMap {
  float c = 1.0f, d = 0.0f;
};
inline HudRowsMap HudRowsAbout(float anchor, float k) { return {k, anchor * (1.0f - k)}; }
// A panel touching the top or the bottom edge (a bar along it) reaches that edge, its other end
// where `map` puts it; one touching both (a column as tall as the screen, a darkening) is drawn
// as it is.
inline HudRowsMap HudRowsToEdge(const HudRowsMap& map, float y0, float y1) {
  const bool top = y0 <= 0.5f && y1 > 1.0f;
  const bool bottom = y1 >= 719.5f && y0 < 719.0f;
  if (top && bottom) return {};
  if (top) return {(map.c * y1 + map.d) / y1, 0.0f};
  if (bottom) {
    const float c = (720.0f - (map.c * y0 + map.d)) / (720.0f - y0);
    return {c, 720.0f * (1.0f - c)};
  }
  return map;
}
// A taller menu (below 16:9): whether a part touching the top or the bottom edge
// (its rows as drawn, y0..y1) reaches it (HudRowsToEdge). A bar does (at least
// half the screen wide; plain if it runs past the edge), and a line across the
// edge (up to 4 units wide: the shops' header divider at x 995, PAINT's at x
// 1210, which no stretch can make a box of). A box or a picture touching or
// crossing the edge is sliding in or out (parked partly off the 16:9 screen) -
// reaching the edge stretched it into the rows a taller screen adds: the colour
// select's swatches and button pictures drawn up to three times as tall for a few
// frames as its bar slides up (Deck; sequence r6-1610 frames 4603-4610). It keeps
// its map instead and is cut at the screen's edge as mapped, hidden as at 16:9. A
// part touching both edges (a column, a darkening) is drawn as it is, as before.
inline bool HudTallToEdge(float x0, float x1, float y0, float y1, bool plain) {
  const bool top = y0 <= 0.5f, bottom = y1 >= 719.5f;
  if (top == bottom) return true;  // both (as drawn) or neither (its map): HudRowsToEdge decides
  const bool past = y0 < -0.5f || y1 > 720.5f;
  const float width = x1 - x0;
  if (width >= 640.0f) return plain || !past;
  return width <= 4.0f;
}

// A taller frame's 2D quads at one sample a pixel. The quad shaders snap their vertices
// to whole guest pixels (their microcode: floor, then the half-pixel offset), so at 16:9 a 1-unit
// line covers exactly one pixel row; the taller frame's map is applied after that snap, so a unit
// row is k of a pixel tall at 1x (0.9 at 16:10, 0.75 at 4:3) and covers no pixel centre when it
// falls between two: the mode select's tile frames (a ring of 1-unit grey lines round each picture,
// the picture drawn after it inside, and the selected tile's red frame, a textured ring over it)
// lost their top line on the Deck at 1280x800. With MSAA the
// line keeps half of its samples on two rows, so it shows.
// So a part's line along its top or bottom edge keeps a pixel row: `top` and `bottom` are its
// edges in host rows as mapped, `units` its height in pixels as drawn at 16:9 (a unit more than
// 0.5 of a pixel mapped), `top_band` / `bottom_band` how many units its edge rows run before its
// next vertex row (Executor::HudEdgeBands: 1 for a frame of 1-unit lines, the whole height for a
// plain box). A top band with no pixel centre has the edge moved up to the pixel edge above (the
// centre it then covers lies just above the next row's first one); a bottom band with none, the
// edge down to the next pixel edge. A box keeps its rows as mapped (losing an edge row there is the
// resampling every part has, its pictures' too: a box over a picture stays on the picture's rows).
struct HudRowsSpan {
  float top, bottom;
};
inline HudRowsSpan HudKeepEdgeRows(float top, float bottom, float units, float top_band, float bottom_band) {
  if (!(units >= 1.0f) || !(bottom > top)) return {top, bottom};
  // Pixel centres are at n + 0.5; a band covers those in [top, bottom) (the top-left rule).
  float row = (bottom - top) / units;
  if (std::ceil(top - 0.5f) + 0.5f >= top + row * top_band) top = std::floor(top);
  row = (bottom - top) / units;
  if (std::ceil(bottom - 0.5f) - 0.5f < bottom - row * bottom_band) bottom = std::floor(bottom) + 1.0f;
  return {top, bottom};
}

// A taller menu's slides frame to frame (the rows
// below the 16:9 frame flashed between the floor, black and the bar as the colour select's bar
// slid up). The rule above looks at one frame: which part happens to touch the edge decides what
// fills the added rows - a 5-unit black band or a 1-unit line landing on the edge was stretched
// over all of them for a frame. With the frame before, a slide is told apart:
// - a part moved if the frame before drew it (the same shader, columns and height) at other rows;
// - it is continued below (above) if the frame before had a wide part starting where it ended
//   (ending where it started), on the 16:9 screen or itself moving (not one parked off the screen
//   for a later slide): it is not the stack's last part, the next one fills on from it.
// A wide bar touching or crossing the edge then reaches the edge only as the stack's last part,
// its rows kept and only its end stretched to the edge if it falls short of it; a moving part
// running past the 16:9 edge is shown as drawn into the added rows (not cut at the 16:9 edge), so
// the stack slides in from the screen's own edge, the same every frame. Parts at rest past the
// edge (parked for a later slide) stay hidden; a part with no frame before keeps the rule above.
struct HudPartRows {
  uint64_t shader;
  float x0, x1, y0, y1;
  bool moved = false;  // it had moved since the frame before its own
};
struct HudTallHistory {
  bool matched = false, moved = false, continued_below = false, continued_above = false;
};
template <typename Parts>
HudTallHistory HudTallPartHistory(const HudPartRows& now, const Parts& last) {
  HudTallHistory h;
  const HudPartRows* match = nullptr;
  float best = 1e9f;
  const float height = now.y1 - now.y0;
  for (const HudPartRows& p : last) {
    if (p.shader != now.shader || std::abs(p.x0 - now.x0) > 0.5f || std::abs(p.x1 - now.x1) > 0.5f ||
        std::abs((p.y1 - p.y0) - height) > 0.5f) {
      continue;
    }
    const float d = std::abs(p.y0 - now.y0);
    if (d < best) best = d, match = &p;
  }
  if (!match) return h;
  h.matched = true;
  h.moved = best >= 0.25f;
  for (const HudPartRows& p : last) {
    if (&p == match || p.x1 - p.x0 < 640.0f) continue;
    const bool on_screen = p.y0 < 719.5f && p.y1 > 0.5f;
    if (!on_screen && !p.moved) continue;
    if (std::abs(p.y0 - match->y1) <= 1.0f && p.y1 > match->y1 + 0.5f) h.continued_below = true;
    if (std::abs(p.y1 - match->y0) <= 1.0f && p.y0 < match->y0 - 0.5f) h.continued_above = true;
  }
  return h;
}
// HudTallPartHistory over an index of the frame before, built once a frame: the same answer (the
// same match: the nearest rows, the earliest part on a tie) without searching every part of the
// frame before for each part asked about - a menu draws a few thousand parts a frame and up to a
// thousand of them touch an edge (the manufacturer select: 3030 and 954), which cost it half its
// frame rate on the Deck. Parts are found by their shader and whole column x0 (a match
// lies within half a unit: at most two columns); the wide parts that may continue a match are kept
// apart. No allocation once its buffers have grown.
class HudTallIndex {
 public:
  template <typename Parts>
  void Build(const Parts& last) {
    entries_.clear();
    wide_.clear();
    odd_.clear();
    for (uint32_t i = 0; i < uint32_t(last.size()); ++i) {
      const HudPartRows& p = last[i];
      // Columns not finite compare as no column does (HudTallPartHistory's tests): asked every time.
      if (std::isfinite(p.x0)) {
        entries_.push_back({p.shader, Column(p.x0), i});
      } else {
        odd_.push_back(i);
      }
      const bool on_screen = p.y0 < 719.5f && p.y1 > 0.5f;
      if (!(p.x1 - p.x0 < 640.0f) && (on_screen || p.moved)) wide_.push_back(i);
    }
    std::sort(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) {
      return a.shader != b.shader ? a.shader < b.shader : a.column != b.column ? a.column < b.column : a.index < b.index;
    });
  }
  template <typename Parts>
  HudTallHistory History(const HudPartRows& now, const Parts& last) const {
    if (!std::isfinite(now.x0)) return HudTallPartHistory(now, last);
    HudTallHistory h;
    uint32_t match = UINT32_MAX;
    float best = 1e9f;
    const float height = now.y1 - now.y0;
    auto consider = [&](uint32_t index) {
      const HudPartRows& p = last[index];
      if (p.shader != now.shader || std::abs(p.x0 - now.x0) > 0.5f || std::abs(p.x1 - now.x1) > 0.5f ||
          std::abs((p.y1 - p.y0) - height) > 0.5f) {
        return;
      }
      const float d = std::abs(p.y0 - now.y0);
      if (d < best || (d == best && index < match)) best = d, match = index;
    };
    const int32_t c0 = Column(now.x0 - 0.5f), c1 = Column(now.x0 + 0.5f);
    for (int64_t column = c0; column <= c1; ++column) {
      const Entry key{now.shader, int32_t(column), 0};
      auto it = std::lower_bound(entries_.begin(), entries_.end(), key, [](const Entry& a, const Entry& b) {
        return a.shader != b.shader ? a.shader < b.shader : a.column < b.column;
      });
      for (; it != entries_.end() && it->shader == now.shader && it->column == column; ++it) consider(it->index);
    }
    for (const uint32_t i : odd_) consider(i);
    if (match == UINT32_MAX) return h;
    h.matched = true;
    h.moved = best >= 0.25f;
    const HudPartRows& m = last[match];
    for (const uint32_t i : wide_) {
      if (i == match) continue;
      const HudPartRows& p = last[i];
      if (std::abs(p.y0 - m.y1) <= 1.0f && p.y1 > m.y1 + 0.5f) h.continued_below = true;
      if (std::abs(p.y1 - m.y0) <= 1.0f && p.y0 < m.y0 - 0.5f) h.continued_above = true;
    }
    return h;
  }

 private:
  struct Entry {
    uint64_t shader;
    int32_t column;
    uint32_t index;
  };
  static int32_t Column(float x) {
    const float f = std::floor(x);
    return f != f ? 0 : int32_t(std::clamp(f, -1073741824.0f, 1073741824.0f));
  }
  std::vector<Entry> entries_;
  std::vector<uint32_t> wide_, odd_;
};

// The rows map (y' = c y + d, frame rows) of a part with a history in a taller menu, given its map
// `about` (HudRowsAbout's): a wide bar touching or crossing an edge (`bar`) as its stack's last
// part keeps its rows and has its end at the edge stretched to the edge when it falls short;
// `reaches` says whether it did (the part is then not cut to the 16:9 screen either).
struct HudTallRows {
  HudRowsMap map;
  bool reaches = false;
};
inline HudTallRows HudTallSlideRows(const HudRowsMap& about, float y0, float y1, bool bar,
                                    const HudTallHistory& h) {
  HudTallRows r{about, false};
  if (!bar || y1 - y0 < 0.5f) return r;
  const bool bottom = y1 >= 719.5f && (y0 < 719.5f || h.moved) && !h.continued_below;
  const bool top = y0 <= 0.5f && (y1 > 0.5f || h.moved) && !h.continued_above;
  if (!bottom && !top) return r;
  float t = about.c * y0 + about.d, b = about.c * y1 + about.d;
  if (bottom) b = std::max(b, 720.0f);
  if (top) t = std::min(t, 0.0f);
  r.map.c = (b - t) / (y1 - y0);
  r.map.d = t - r.map.c * y0;
  r.reaches = true;
  return r;
}
// The telemetry overlay (D-pad down in a race): its page
// bar's centred highlight (x 510-770, y 52-86), drawn before the rest of the overlay but its
// tabs' ticks. The overlay is one layout over the whole screen, its columns from y 113 to 636 -
// by the rows' bands its right-hand column (SPEED ... TORQUE, one row each 70 units) would come
// apart in three - so in a taller frame it is kept together, centred.
inline bool TelemetryPageBar(float x0, float x1, float y0, float y1) {
  return x0 >= 508.0f && x0 <= 512.0f && x1 >= 768.0f && x1 <= 772.0f && y0 >= 49.0f && y0 <= 55.0f &&
         y1 >= 83.0f && y1 <= 89.0f;
}

}  // namespace renderer::exec
