// The in-game guide's card (layout B, compact). Laid out in its
// own units: one unit is one unit of the game's 1280 x 720 frame (popup_look::Frame)
// times the card's zoom. Pure numbers, no ImGui (guide_chord_test.cpp checks the sizes).
#pragma once

#include <algorithm>
#include <cmath>

namespace fm4::guide_layout {

// The card: half the 16:9 frame's width, 59 % of its height, centred; the same size on 21:9 (the frame keeps 16:9).
inline constexpr float kCardW = 640.0f, kCardH = 426.0f;
inline constexpr float kPad = 18.0f;  // the card's margin

// Small frames grow the card: a zoom of at least 1 keeps a list row's capitals (kRowCap units) at kMinRowPx pixels
// or more (the Steam Deck: x1.30; a small window on a PC alike).
inline constexpr float kRowCap = 11.5f;
inline constexpr float kMinRowPx = 15.0f;

// The zoom for a frame scale `frame_s` (pixels per 16:9 unit), and the card's scale (pixels per card unit).
inline float Zoom(float frame_s) { return frame_s > 0.0f ? std::max(1.0f, kMinRowPx / (kRowCap * frame_s)) : 1.0f; }
inline float Scale(float frame_s) { return frame_s * Zoom(frame_s); }

// The 16:9 frame's scale in a display (popup_look::Frame::Of's).
inline float FrameScale(float display_w, float display_h) { return std::min(display_w / 1280.0f, display_h / 720.0f); }

// The header: the logo, GUIDE, the pages with LB / RB, the clock (and battery) over the two-tone rule.
inline constexpr float kLogoTop = 18.0f, kLogoH = 24.0f;
inline constexpr float kTitleCapTop = 21.0f, kTitleCap = 17.0f;
inline constexpr float kTabCap = 10.5f, kTabGap = 22.0f, kTabBase = 38.0f;
inline constexpr float kClockCapTop = 9.0f, kClockCap = 8.0f;
inline constexpr float kHeaderRule = 51.0f;

// The panels between the header and the button bar.
inline constexpr float kTop = 66.0f, kBottom = kCardH - 48.0f;
inline constexpr float kListW = 350.0f, kPanelGap = 10.0f;  // the list (SETTINGS / GAME) and the description
inline constexpr float kHeadCap = 8.5f, kHeadCapTop = 10.0f, kHeadRule = 28.0f;
inline constexpr float kRowsTop = 36.0f, kRowH = 32.0f;
inline constexpr float kDescCap = 9.5f, kDescLine = 17.0f, kDescTop = 40.0f;

// The volume bars: ten segments with nine gaps, about kLevelW card units wide. In
// whole pixels for the card's scale `s` (pixels a card unit): every segment and
// every gap the same; the bar's width comes out within a few pixels of kLevelW * s.
inline constexpr float kLevelW = 116.0f, kLevelGap = 0.9f;
struct LevelSegments {
  float segment, gap, total;  // pixels
};
inline LevelSegments LevelSegmentsAt(float s) {
  const float target = kLevelW * s;
  const float gap0 = std::max(1.0f, std::round(kLevelGap * s));
  LevelSegments best{0.0f, 0.0f, 0.0f};
  float best_off = 1.0e9f;
  for (const float gap : {gap0, gap0 + 1.0f}) {
    const float exact = (target - 9.0f * gap) / 10.0f;
    for (const float segment : {std::floor(exact), std::ceil(exact)}) {
      if (segment < 1.0f) continue;
      const float total = 10.0f * segment + 9.0f * gap;
      if (std::fabs(total - target) < best_off) {
        best_off = std::fabs(total - target);
        best = {segment, gap, total};
      }
    }
  }
  return best;
}

// The MUSIC page: the PLAYING pane (left), the SONGS list (right).
inline constexpr float kPlayingW = 280.0f;
inline constexpr float kSongRowH = 28.0f, kSongRowsTop = 34.0f, kSongCap = 10.5f;
inline constexpr int kSongRows = 8;
inline constexpr float kButton = 32.0f, kButtonGap = 6.0f, kButtonsTop = 40.0f;
// PREVIOUS, PLAY / PAUSE, STOP, NEXT, SHUFFLE, REPEAT (the sixth).
inline constexpr int kMusicButtonCount = 6;
// The focused button's name: under the row (six leave no room beside it), its capitals kButtonNameCap high,
// kButtonNameTop under the buttons; the song's block starts kSongTop under them.
inline constexpr float kButtonNameCap = 9.0f, kButtonNameTop = 7.0f, kSongTop = 26.0f;

// The MUSIC page's square buttons in screen pixels for a card of scale `s`
// whose top-left is at (ox, oy): one size, one gap and one top for all of
// them, whole pixels, worked out once. The row is centred across the PLAYING
// pane: its margins to the pane's edges within a pixel of each other.
struct ButtonRowPx {
  float left[kMusicButtonCount];
  float top, size, gap;
};
inline ButtonRowPx MusicButtonsPx(float s, float ox, float oy) {
  ButtonRowPx r{};
  r.size = std::max(1.0f, std::round(kButton * s));
  r.gap = std::max(1.0f, std::round(kButtonGap * s));
  r.top = std::round(oy + (kTop + kButtonsTop) * s);
  const float width = float(kMusicButtonCount) * r.size + float(kMusicButtonCount - 1) * r.gap;
  const float pane_left = ox + kPad * s, pane_right = ox + (kPad + kPlayingW) * s;
  const float left = std::round((pane_left + pane_right - width) * 0.5f);
  for (int i = 0; i < kMusicButtonCount; ++i) r.left[i] = left + float(i) * (r.size + r.gap);
  return r;
}

// The button bar's thin rule (card units).
inline constexpr float kBarRule = kBottom + 8.0f;

// Every button picture and prompt label is the size of FM4's own button bar on screen, so these are in the 16:9
// frame's units, not the card's (divided by the zoom where the card is grown). Measured on the player's F12 of
// My Profile > OPTIONS at 4306 x 2160 (frame scale 3.0): the A / B balls 67 px across (22.3 units), the labels'
// capitals 27 px (9.0), ball to label 34 px (11.3), label to the next ball 54 px (18) - popup_look's kBall,
// CapOf(kLabel), kBallToLabel and kLabelToBall (FM4's pop-ups, measured on SETUP MANAGER).
inline constexpr float kPromptBall = 22.0f, kPromptCap = 8.91f;
inline constexpr float kPromptBallToLabel = 11.4f, kPromptLabelToBall = 18.0f;
// The clear gap between two button pictures side by side (LT
// RT): 2 pixels on their 4306 x 2160 window (frame scale 3),
// in whole pixels, at least one (1080p and the Deck: 1).
inline constexpr float kPairGap = 2.0f / 3.0f;
inline float PairGapPx(float frame_s) { return std::max(1.0f, std::round(frame_s * kPairGap)); }
inline constexpr float kThinToBall = 9.0f, kThinToLabel = 14.7f;  // from the thin rule

}  // namespace fm4::guide_layout
