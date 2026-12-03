// The dealership screens wide: CAR SELECT, MY CARS and the manufacturer select, three
// 2D screens built to run off the right edge of a 16:9 frame. The maths of their wide
// layout, apart from the executor so it can be unit-tested
// (renderer\tests\dealership_layout_test.cpp); Executor::DealershipAnchor applies it.
//
// Units: x in the game's 16:9 layout (guest pixels, 0-1280); u on the presented frame in the same
// units (0 .. 1280 k for a frame k times as wide as 16:9). A draw goes to u = s x + t; the executor
// squeezes that back into the guest frame (x' = u / k), which the presenter shows k times wider.
//
// The layout:
// - up to 21:9 (frames up to 2.4:1, which takes in 3440x1440 at 2.389:1) the screen fills the
//   width: the label strip stays at the left edge, the bars stretch to the right edge, the right-
//   hand group (class badge, drivetrain, prompts, MY CARS' stats panel and SELL PRICE, the
//   manufacturer's AVAILABLE bar and history) moves to the right edge, text and logos on the left
//   stay left, the big view's contents (the garage photo at its own size, the car 1:1) are centred
//   in the wider view, the car strip runs on with empty tiles;
// - wider: that 2.4:1 layout as a block in the middle with black sides, the rules and the header
//   and footer bars running on to the screen edges;
// - for the wide screen: the dark ground beside the garage photo (1A), the sides as above
//   (2A), MY CARS' photo centred beside its stats panel (3B). Options.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace renderer::exec::dealership {

// The widest frame filled by the layout, over 16:9 (2.4:1).
inline constexpr float kMaxFactor = 2.4f / (16.0f / 9.0f);

// The screens' fixed 16:9
// geometry (F10 frames 12369).
inline constexpr float kLabelStrip = 115.0f;      // the left label strip's right edge
inline constexpr float kRightGroup = 990.0f;      // panels and badges at x 995 and beyond
inline constexpr float kHeaderBottom = 170.0f;    // the header band ends at y 168
inline constexpr float kViewTop = 166.0f, kViewBottom = 490.0f;  // the big view, y 168-484
inline constexpr float kStripTop = 485.0f, kStripBottom = 614.0f;  // the car strip, y 487-611
inline constexpr float kFooterBottom = 655.0f;    // the footer text bar, y 618-653
inline constexpr float kPromptTop = 651.0f;       // the button prompt row, y 653-720
inline constexpr float kRightPanel = 285.0f;      // MY CARS' stats panel, x 995-1280

// What a draw is in the layout.
enum class Part : uint8_t {
  kLeft,       // stays at the block's left edge (the label strip, the names, the footer text)
  kRight,      // moves with the block's right edge (the right-hand group)
  kView,       // inside the big view: moves with its centre (the car, a make's logo)
  kBackdrop,   // the garage photo: its own size, centred in the view
  kViewSpan,   // the manufacturer select's gradient: stretched across the view
  kBar,        // a flat bar across the screen (header band, footer bars, their lines)
  kRuleRight,  // a thin flat rule reaching the right edge (the red line by the prompts)
  kRuleLeft,   // a thin flat rule from the left edge (the label strip's red line)
  kGround,     // the screen's dark ground (a quad far wider than the screen)
  kStrip,      // the car strip (drawn in a viewport of its own, x 115-1279, and the manufacturer
               // select's lines between its tiles): left, clipped wider, its long parts reaching
               // past the right edge stretched as far past the block's
  kLeftSpan,   // a line from the left group into the content (the split-screen pages):
               // its left end stays, its right end moves with the content
};

// The chosen layouts;
// the others stay for fpk (FPK_HUD_DEALERSHIP) comparisons. Beside the garage photo the screen's own
// dark ground shows (1A, no option: nothing is drawn there).
struct Options {
  // Wider than 2.4:1: the sides black, the header and footer bars and the rules running on to the
  // screen edges (2A); or the dark ground covering the sides too (2B); or only the rules (2C).
  bool ground_to_edges = false;
  bool bars_to_edges = true;
  // MY CARS (a stats panel at the right of the view): the garage photo centred in the view left of
  // the panel, the car moving with the view's centre (3B); false: the photo moves with the car (3A).
  bool backdrop_centred_beside_panel = true;
};

struct Frame {
  float k = 1.0f;      // the frame's width over 16:9
  float width = 1280;  // the presented frame (u units)
  float block = 1280;  // the laid-out block
  float left = 0;      // the block's left edge
  // How far the right-hand group and the view's centre move.
  float right_shift() const { return block - 1280.0f; }
  float view_shift() const { return (block - 1280.0f) * 0.5f; }
};

inline Frame FrameOf(float k, float max_factor = kMaxFactor) {
  Frame f;
  f.k = std::max(k, 1.0f);
  f.width = 1280.0f * f.k;
  f.block = 1280.0f * std::min(f.k, max_factor);
  f.left = (f.width - f.block) * 0.5f;
  return f;
}

struct Extent {
  float x0, x1, y0, y1;
};

// Where a screen of the family has its parts (16:9 units): the right-hand group's left edge, the
// big view's bottom, where a header or prompt-row string has to start to be the right-hand
// group's, whether a car strip lies under the view.
// The prompt row holds only the help bar, right-aligned to x 1215 on every screen of the family
// (CAR SELECT, MY CARS, the shops, TRACK SELECT, ENVIRONMENT SELECT, SELECT EVENT): all of it is the
// right-hand group's, however far left a long bar reaches. Split at x 640, a bar reaching past the
// middle came apart: TRACK SELECT's five prompts (LT LAPS added) put the A button's
// picture just left of x 640 and its GO RACE just right, and on a wide screen the picture stayed while
// the rest of the bar went to the right edge (the player's F12, the A far from GO RACE).
struct Geometry {
  float right_group = kRightGroup;
  float view_bottom = kViewBottom;
  float header_right_from = 640.0f;
  float prompt_right_from = kLabelStrip + 5.0f;
  bool strip = true;
};
// CAR SELECT, MY CARS, the manufacturer select, the UPGRADE shop, QUICK UPGRADE, TRACK SELECT,
// ENVIRONMENT SELECT.
inline constexpr Geometry kDealershipGeometry{};
// GO RACE > EVENT LIST > SELECT EVENT (dump 10000): the same
// label strip, header, footer and prompt row, no car strip; the event grid fills the view x 115-791
// down to the footer (y 168-617), the right-hand panel (the series picture, STATUS, EVENT BONUS,
// COMPLETED RACES) starts at its divider x 791, the header's right-hand group at its red bar
// (x 791) with its label TOTAL EVENT CREDITS right-aligned to it (from x 635), the prompts start at
// x 517 (A SELECT ... ASSISTS/DIFFICULTY, right-aligned to x 1215; the family's prompt rule).
inline constexpr Geometry kSelectEventGeometry{785.0f, 618.0f, 400.0f, kLabelStrip + 5.0f, false};

// What a draw is, from its 16:9 extent (whole, not clipped to a tiling band's rows) and kind:
// `flat` = a plain rectangle (no texture), `backdrop` / `view_span` = the garage photo or the
// manufacturer gradient (known by their texture hashes), `string_x0` = where the draw's string
// starts (a glyph continuing a string; else e.x0); `g` the screen's geometry.
inline Part Classify(const Extent& e, bool flat, bool backdrop, bool view_span, float string_x0,
                     const Geometry& g = kDealershipGeometry) {
  if (flat && e.x1 - e.x0 > 2.0f * 1280.0f) return Part::kGround;
  if (backdrop) return Part::kBackdrop;
  if (view_span) return Part::kViewSpan;
  // A line between the strip's tiles drawn over the strip outside its viewport (the manufacturer
  // select's, x 335 ... 1215 at y 487-610, drawn after the strip; CAR SELECT draws its lines in the
  // strip's viewport): with the strip, or those right of x 990 went with the right-hand group and
  // stood in the middle of a tile.
  if (g.strip && flat && e.x1 - e.x0 <= 2.0f && e.x0 >= kLabelStrip && e.y0 >= kStripTop &&
      e.y1 <= kStripBottom) {
    return Part::kStrip;
  }
  const bool thin = e.y1 - e.y0 <= 4.0f;
  if (flat && e.x0 <= kLabelStrip + 5.0f && e.x1 >= 1279.0f) return Part::kBar;
  // A rule to the right edge: from the left part, or the red line by the prompts (x 1215-1325,
  // y 652); a line within the right-hand panels (MY CARS' stats, x 995-1280; the manufacturer
  // history's underline, which also runs past x 1280) is the panel's.
  if (flat && thin && e.x1 >= 1279.5f && (e.x0 < g.right_group || e.y0 >= kPromptTop)) {
    return Part::kRuleRight;
  }
  if (flat && thin && e.x0 <= 0.5f) return Part::kRuleLeft;
  if (e.y1 <= kHeaderBottom) return string_x0 >= g.header_right_from ? Part::kRight : Part::kLeft;
  if (e.y0 >= kViewTop && e.y1 <= g.view_bottom) {
    if (e.x0 >= g.right_group) return Part::kRight;
    // The label strip's upright title: a glyph's quad can reach past the strip's edge (QUICK
    // UPGRADE's "Q", x 47-124) - the strip's while its middle is in the strip.
    if (e.x1 <= kLabelStrip + 1.0f || (e.x0 + e.x1) * 0.5f < kLabelStrip) return Part::kLeft;
    return Part::kView;
  }
  if (e.y0 >= kStripBottom && e.y1 <= kFooterBottom) return Part::kLeft;
  if (e.y0 >= kPromptTop) return string_x0 >= g.prompt_right_from ? Part::kRight : Part::kLeft;
  return e.x0 >= g.right_group ? Part::kRight : Part::kLeft;
}

// Where a part goes: u = s x + t, drawn only within [clip0, clip1] (u units).
struct Placement {
  float s = 1.0f, t = 0.0f;
  float clip0 = 0.0f, clip1 = 1280.0f;
};

// `right_panel`: the view has MY CARS' stats panel at its right (seen in the last frame).
inline Placement Place(Part part, const Extent& e, const Frame& f, const Options& o,
                       bool right_panel) {
  Placement p;
  const float block0 = f.left, block1 = f.left + f.block;
  p.clip0 = block0;
  p.clip1 = block1;
  // Maps x0 -> u0 and x1 -> u1 (a stretch); one point -> a shift.
  auto span = [&](float x0, float x1, float u0, float u1) {
    p.s = x1 > x0 ? (u1 - u0) / (x1 - x0) : 1.0f;
    p.t = u0 - p.s * x0;
  };
  switch (part) {
    case Part::kLeft:
      p.t = f.left;
      break;
    case Part::kStrip:
      p.t = f.left;
      // Its long parts reaching past the right edge (its black frame and the tile row's ground,
      // x 25-1305; the dimming over the tiles right of the focus, x 775-1435) reach as far past
      // the block's: the 9th tile (x 1435-1655) and the empty ones after it are dimmed as the rest.
      if (e.x1 >= 1279.0f && e.x0 < 1279.0f && e.x1 - e.x0 > 300.0f) {
        span(e.x0, e.x1, f.left + e.x0, f.left + f.right_shift() + e.x1);
      }
      break;
    case Part::kRight:
      p.t = f.left + f.right_shift();
      break;
    case Part::kView:
      p.t = f.left + f.view_shift();
      break;
    case Part::kBackdrop: {
      // Centred in the view: x 115 .. the block's right edge (CAR SELECT), or .. the stats panel
      // (MY CARS, the player's 3B) - never further left than in 16:9 (on a frame not much wider
      // the view is narrower than the photo, which then goes under the panel as at 16:9).
      float shift = f.view_shift();
      if (right_panel && o.backdrop_centred_beside_panel) {
        const float view = (kLabelStrip + (f.block - kRightPanel)) * 0.5f;
        shift = std::max(0.0f, view - (e.x0 + e.x1) * 0.5f);
      }
      p.t = f.left + shift;
      break;
    }
    case Part::kViewSpan:
      span(e.x0, e.x1, f.left + e.x0, f.left + f.right_shift() + e.x1);
      break;
    case Part::kLeftSpan:
      span(e.x0, e.x1, f.left + e.x0, f.left + f.view_shift() + e.x1);
      break;
    case Part::kBar: {
      // Its left end stays in the block (a bar from x 0 runs under the label strip: from the
      // screen's edge it would show left of the strip, the player's 2A), its right
      // end goes to the screen's edge.
      const float u0 = e.x0 <= 0.5f ? block0 : f.left + e.x0;
      const float u1 = o.bars_to_edges ? f.width : block1;
      span(e.x0, std::min(e.x1, 1280.0f), u0, u1);
      if (o.bars_to_edges) {
        p.clip0 = 0.0f;
        p.clip1 = f.width;
      }
      break;
    }
    case Part::kRuleRight: {
      // Its left end where its group puts it, its right end at the screen's edge.
      const float u0 = e.x0 >= 640.0f ? f.left + f.right_shift() + e.x0 : f.left + e.x0;
      span(e.x0, std::min(e.x1, 1280.0f), u0, f.width);
      p.clip0 = 0.0f;
      p.clip1 = f.width;
      break;
    }
    case Part::kRuleLeft:
      span(std::max(e.x0, 0.0f), e.x1, 0.0f, f.left + e.x1);
      p.clip0 = 0.0f;
      p.clip1 = f.width;
      break;
    case Part::kGround:
      p.t = f.left;
      if (o.ground_to_edges) {
        p.clip0 = 0.0f;
        p.clip1 = f.width;
      }
      break;
  }
  return p;
}

// A tile background drawn as one quad across the whole strip (QUICK UPGRADE's, x
// 25.5-1304.6; CAR SELECT draws one per tile): stretched from the strip's left edge
// `from` (its viewport's, x 115) to as far past the block's right edge as past the 16:9
// one. Stretched from its own left end (off screen, under the label strip) its tiles
// began 30 units right of the strip at 21:9, the frame's black showing before them.
inline Placement StripGround(const Extent& e, float from, const Frame& f) {
  Placement p;
  p.clip0 = f.left;
  p.clip1 = f.left + f.block;
  const float x0 = std::max(e.x0, from);
  const float u0 = f.left + x0, u1 = f.left + f.right_shift() + e.x1;
  p.s = e.x1 > x0 ? (u1 - u0) / (e.x1 - x0) : 1.0f;
  p.t = u0 - p.s * x0;
  return p;
}

// The strip's empty tiles: a strip of tiles `pitch` wide whose last tile starts at x0 (16:9 units)
// needs this many more to reach the block's right edge.
inline uint32_t ExtraTiles(float x0, float pitch, const Frame& f) {
  if (!(pitch > 1.0f)) return 0;
  const float reach = 1280.0f + f.right_shift();  // the block's right edge in 16:9 units
  float end = x0 + pitch;
  uint32_t n = 0;
  while (end < reach - 0.5f && n < 16) {
    end += pitch;
    ++n;
  }
  return n;
}

// The manufacturer select's lines between the tiles (drawn outside the strip's viewport, not in
// one row of like draws: other draws come between them): the game's last one, at x0 (the
// next would start past a 16:9 screen), goes on to the block's right edge at the tiles' pitch.
inline uint32_t LineCopies(float x0, float pitch, const Frame& f) {
  if (!(pitch > 1.0f) || x0 + pitch < 1279.0f) return 0;
  return ExtraTiles(x0, pitch, f);
}

// QUICK UPGRADE's lines between its class tiles (F10 13891 draws 165-169: x 1215,
// one after another outside the strip's viewport): its tiles are one quad, so no
// row of tiles gives the pitch; a run of at least four such lines evenly a tile's
// pitch apart does. The pitch of `count` lines at xs (in any order), else 0.
inline float LineRunPitch(const float* xs, uint32_t count) {
  if (count < 4 || count > 16) return 0.0f;
  float sorted[16];
  std::copy(xs, xs + count, sorted);
  std::sort(sorted, sorted + count);
  const float pitch = (sorted[count - 1] - sorted[0]) / float(count - 1);
  if (pitch < 150.0f || pitch > 300.0f) return 0.0f;
  for (uint32_t i = 1; i < count; ++i) {
    if (std::abs(sorted[i] - sorted[i - 1] - pitch) > 1.5f) return 0.0f;
  }
  return pitch;
}

// ENVIRONMENT SELECT's track picture (F10 7971: draw 114, an 881x315 picture
// drawn 1:1 exactly over the big view, x 115-996, y 168-483) and QUICK UPGRADE's class picture
// (F10 13891: draws 172 and 385, 880x313, x 115-995, y 168-482 and 168.5-481.5): their
// place, as a recognition key with the tile strip (the pictures change with the track or the
// class, so they are known by their size and place).
inline bool ViewPicture(const Extent& e) {
  return std::abs(e.x0 - kLabelStrip) <= 1.0f && std::abs(e.x1 - 996.0f) <= 1.0f &&
         std::abs(e.y0 - 168.0f) <= 1.0f && std::abs(e.y1 - 483.0f) <= 1.5f;
}

// SELECT EVENT's series picture (dump 10000: draws 324 ..., a 922x617 picture
// at x 807-1197, y 183.5-444.5 in the right-hand panel; it changes with the series).
inline bool EventPicture(const Extent& e) {
  return std::abs(e.x0 - 807.0f) <= 2.0f && std::abs(e.x1 - 1197.0f) <= 2.0f &&
         std::abs(e.y0 - 183.5f) <= 2.0f && std::abs(e.y1 - 444.5f) <= 2.0f;
}

// A quad exactly over the 16:9 screen (photo mode's full-size photo in VIEW PHOTOS; not
// the screens' ground, a quad far wider than the screen).
inline bool FullScreenQuad(const Extent& e) {
  return e.x0 >= -0.5f && e.x0 <= 0.5f && e.x1 >= 1279.5f && e.x1 <= 1280.5f && e.y0 >= -0.5f &&
         e.y0 <= 0.5f && e.y1 >= 719.5f && e.y1 <= 720.5f;
}

// A 16:9 picture centred on the 16:9 screen's middle column: the full-size photo zooming
// in from its thumbnail and back (x 410.6..869.4 up to 16.2..1263.8, its centre at x 640
// every frame, width over height from 1.849 down to 1.778), the selected thumbnail itself.
inline bool CentredPicture(const Extent& e) {
  const float w = e.x1 - e.x0, h = e.y1 - e.y0;
  return w >= 200.0f && w <= 1280.5f && h > 1.0f &&
         std::abs((e.x0 + e.x1) * 0.5f - 640.0f) <= 1.0f && std::abs(w / h - 16.0f / 9.0f) <= 0.12f;
}

inline const char* PartName(Part part) {
  switch (part) {
    case Part::kLeft: return "left";
    case Part::kRight: return "right";
    case Part::kView: return "view";
    case Part::kBackdrop: return "backdrop";
    case Part::kViewSpan: return "view span";
    case Part::kBar: return "bar";
    case Part::kRuleRight: return "rule right";
    case Part::kRuleLeft: return "rule left";
    case Part::kGround: return "ground";
    case Part::kStrip: return "strip";
    case Part::kLeftSpan: return "left span";
  }
  return "?";
}

// The split-screen pages (4984 SPLIT-SCREEN GAME OPTIONS, 5617 ASSISTS & DIFFICULTY
// over the lobby): 2D pages of a left group (the label strip; the lobby's menu
// column too), a list in the middle and a right-hand group (the lobby's LAPS /
// TRACK LENGTH / TRACK LAYOUT panel, the options' DESCRIPTION). The layout:
// the left group at the block's left edge, the right-hand group
// and the prompts at its right edge, the list at its own size centred between them,
// the lines and bars across the page stretched to the groups or the screen's edges.
struct ListGeometry {
  float left_end;     // the left group's right edge
  float right_start;  // the right-hand group's left edge
};
// The lobby (F10 4406): the menu column x 105-353 with its shadow to x 377, the players' list
// x 359-1017, the panel from its divider x 1017.
inline constexpr ListGeometry kLobbyGeometry{360.0f, 1017.0f};
// GAME OPTIONS (F10 4984) and ASSISTS & DIFFICULTY (5617, a page over the blurred lobby): the label
// strip to x 117, the list x 117-980, DESCRIPTION from its divider x 995.
inline constexpr ListGeometry kOptionsGeometry{117.0f, 995.0f};

// A plain panel exactly over the 16:9 screen (the lobby's ground, draw 122; the ASSISTS page's
// darkening over the blurred lobby, draw 402).
inline bool FullScreenPanel(const Extent& e) {
  return e.x0 <= 0.5f && e.x1 >= 1279.5f && e.x1 - e.x0 < 2000.0f && e.y0 <= 1.0f && e.y1 >= 719.0f;
}

// What a draw of a split-screen page is, from its 16:9 extent; `string_x0` where its string starts.
inline Part ClassifyListPage(const Extent& e, bool flat, float string_x0, const ListGeometry& g) {
  if (flat && e.x1 - e.x0 > 2.0f * 1280.0f) return Part::kGround;
  const float l = g.left_end, r = g.right_start;
  const bool thin = e.y1 - e.y0 <= 4.0f;
  // Reaching the right edge: the right-hand group's own (the lobby's red tab x 1017-1280), else a
  // bar or a rule from where it starts to the screen's edge (the lobby's header band x 359-1535,
  // the footer's ground, the template's bars).
  if (flat && e.x1 >= 1279.0f) {
    // The red rule by the prompts runs on to the edge; a line within the right-hand panel
    // (DESCRIPTION's underline x 996-1280) is the panel's.
    if (thin && e.y0 >= kPromptTop) return Part::kRuleRight;
    if (e.x0 >= r - 1.0f) return Part::kRight;
    return thin ? Part::kRuleRight : Part::kBar;
  }
  if (flat && thin && e.x0 <= 0.5f && e.x1 <= l + 1.0f) return Part::kRuleLeft;
  // The left group, and a strip's shadow (a narrow picture as tall as the screen just right of it).
  if (e.x1 <= l + 1.0f) return Part::kLeft;
  if (e.x0 < l && e.x1 <= l + 20.0f && e.y1 - e.y0 >= 700.0f) return Part::kLeft;
  // Lines and rows across the list from the left group: to the right-hand group (the lobby's row
  // lines x 359-1017, the options' header underline x 117-980, the prompt row's line), or into
  // the list (ASSISTS' underline x 117-897).
  if (flat && e.x0 <= l + 15.0f) return e.x1 >= r - 20.0f ? Part::kViewSpan : Part::kLeftSpan;
  // The header row (the lobby's "circuit race 3 LAPS", the options' ticks at x 187 and 1143) and
  // the prompt row: by where their string starts.
  if (e.y1 <= 95.0f || e.y0 >= kPromptTop) return string_x0 >= 640.0f ? Part::kRight : Part::kLeft;
  if (string_x0 >= r - 1.0f) return Part::kRight;
  return Part::kView;
}

// The lobby's menu column picture (F10 4406 draw 195: 247x720, x 106-352, the screen's height):
// a recognition key in its place.
inline bool LobbyColumn(const Extent& e) {
  return std::abs(e.x0 - 106.0f) <= 2.0f && std::abs(e.x1 - 352.0f) <= 2.0f && e.y0 <= 0.5f &&
         e.y1 >= 719.5f;
}

// The pages' shapes, plain panels known by their exact place (the pages draw no picture of their
// own but the menu column, which other menus share: the pause menu, My Profile, VIEW PHOTOS).
// GAME OPTIONS (F10 4984): its DESCRIPTION divider x 995-996, y 125-618 (draw 132; the popup
// pages' one runs from y 0 to 652), bit 1, and its header band's two ticks x 187-188 and
// 1143-1144, y 52-86 (draws 130, 134), bits 2 and 4. The lobby (F10 4406): its list's header band
// x 359-1535, y 51-94 (draw 121), bit 8, and the right-hand panel's divider x 1017-1018, y 92-653
// (draw 118), bit 16.
inline uint32_t ListPageShape(const Extent& e) {
  auto at = [](float a, float b) { return std::abs(a - b) <= 0.6f; };
  if (at(e.x0, 995.0f) && at(e.x1, 996.0f) && at(e.y0, 125.0f) && at(e.y1, 618.0f)) return 1;
  if (at(e.y0, 52.0f) && at(e.y1, 86.0f)) {
    if (at(e.x0, 187.0f) && at(e.x1, 188.0f)) return 2;
    if (at(e.x0, 1143.0f) && at(e.x1, 1144.0f)) return 4;
  }
  if (at(e.x0, 359.0f) && at(e.x1, 1535.0f) && at(e.y0, 51.0f) && at(e.y1, 94.0f)) return 8;
  if (at(e.x0, 1017.0f) && at(e.x1, 1018.0f) && at(e.y0, 92.0f) && at(e.y1, 653.0f)) return 16;
  return 0;
}

}  // namespace renderer::exec::dealership
