// FM4's pop-up look for FM4ever's own dialogs: QUIT GAME? (quit_dialog.cpp), the paint room's
// ROOM list (room_dialog.cpp) and Quick Race / Hot Lap's RACE SETTINGS (laps_dialog.cpp).
// Measured on the game's own pop-ups (the player's F12 of SETUP MANAGER at 4183x2160, BUY CAR?
// at 2560x1440), in the game's 1280x720 frame (16:9, as large as the window holds, centred):
//   - the window dimmed to about a fifth (the game also blurs it; these dialogs are drawn over the finished frame);
//   - the title in FM4's font D at an em of 40 (capitals 26.7), white;
//   - under it a rule 7 tall: light edges (137, 130, 118), between them (72, 69, 63);
//   - list rows 35 apart, their text in font A at an em of 16 (capitals 10.65), the focused row a bar with red
//     edges 2 tall (212, 44, 17) and a grey falling from 55 to black between them, white text; other rows grey
//     (171); a 1-wide line beside the list;
//   - a message in font B at an em of 17.3 (capitals 11.55);
//   - a light rule 1 tall, the button bar under it right-aligned: the buttons' pictures (balls 22 across) and the
//     labels in font B at an em of 13.4 (capitals 8.9), grey (150).
// The fonts are the game's own (game_font, read from the player's Fonts.zip); without them the text is drawn in
// quit_dialog::RenderTitle's face (Bahnschrift Bold Condensed on Windows).
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <imgui.h>

#include "app/game_font.h"
#include "app/game_ui_art.h"
#include "app/pad_glyphs.h"

namespace rex::ui {
class ImGuiDrawer;
class ImmediateTexture;
}  // namespace rex::ui

namespace fm4::popup_look {

// The faces of the look and their capitals' heights (16:9 units).
enum class Face { kTitle, kRow, kNote, kMessage, kLabel };
float CapOf(Face face);

inline constexpr ImU32 kDim = IM_COL32(0, 0, 0, 196);
inline constexpr ImU32 kWhite = IM_COL32(255, 255, 255, 255);
inline constexpr ImU32 kRowGrey = IM_COL32(171, 171, 171, 255);
inline constexpr ImU32 kLabelGrey = IM_COL32(150, 150, 150, 255);
inline constexpr ImU32 kNoteLit = IM_COL32(150, 150, 150, 255);
inline constexpr ImU32 kNoteGrey = IM_COL32(120, 120, 120, 255);
inline constexpr ImU32 kArrowEnd = IM_COL32(85, 85, 85, 255);

inline constexpr float kRowPitch = 35.0f;      // rows, and a focused row's bar, 35 tall
inline constexpr float kRuleToRows = 37.0f;    // from the title's rule's top to the first row's
inline constexpr float kTitleToRule = 44.5f;   // from the title's capitals' top to its rule's
inline constexpr float kRowsToThin = 30.0f;    // from the list's bottom to the light rule
inline constexpr float kThinToBall = 9.0f, kThinToLabel = 14.7f, kBall = 22.0f;
inline constexpr float kBallToLabel = 11.4f, kLabelToBall = 18.0f;
inline constexpr float kRowBarInset = 43.0f;   // a row's bar ends this far left of the column's right edge
inline constexpr float kRowTextIn = 16.5f, kRowCapDown = 11.2f, kNoteCapDown = 13.7f, kNoteIn = 16.0f;
inline constexpr float kTitleIn = 1.3f;
// A list pop-up's height from its title's capitals' top to its button row's bottom, for `rows` rows.
inline float ListHeight(int rows) {
  return kTitleToRule + kRuleToRows + kRowPitch * float(rows) + kRowsToThin + 9.5f + kBall;
}

// The game's 1280x720 frame in the window: x' = origin.x + x s.
struct Frame {
  ImVec2 origin;
  float s = 1.0f;
  static Frame Of(const ImVec2& display);
  float X(float x) const { return origin.x + x * s; }
  float Y(float y) const { return origin.y + y * s; }
};

// The pictures of text (the face's coverage, white) and of the buttons (A, B, and any other a prompt names: the
// mode select's START), made on the UI thread and kept while the dialog shows. One per dialog.
class Art {
 public:
  explicit Art(rex::ui::ImGuiDrawer* drawer);
  ~Art();
  Art(const Art&) = delete;
  Art& operator=(const Art&) = delete;
  // Lets the pictures go (the dialog's close).
  void Release();
  // Called at each frame before drawing: drops what was made for another size or another controller style.
  void BeginFrame(float s);
  // Text whose ink starts at x (align 0), ends at x (align 1), or is centred on it (0.5), its capitals' top at
  // cap_top (pixels); returns its ink width in pixels.
  float Text(ImDrawList* draw, Face face, std::string_view text, float x, float cap_top, ImU32 colour,
             float align = 0.0f);
  float Width(Face face, std::string_view text);
  // Text in one of FM4's faces at any size (the in-game guide): `cap` its capitals' height in the units
  // of BeginFrame's scale, `text` UTF-8 (a character the face lacks is left out). As Text otherwise.
  float TextAt(ImDrawList* draw, game_font::Face font, float cap, std::string_view text, float x, float cap_top,
               ImU32 colour, float align = 0.0f);
  float WidthAt(game_font::Face font, float cap, std::string_view text);
  // While set, TextAt draws only between these display x, on screen and in screenshots (a text scrolling in its
  // box: the guide's song names). NoClipX clears it.
  void ClipX(float x0, float x1);
  void NoClipX();
  // A button's picture with its round button `ball` pixels across, its ball's top-left at (left, ball_top), in its
  // own shape (a keyboard key or a shoulder button wider); returns the width it takes from left.
  float Ball(ImDrawList* draw, pad_glyphs::Button button, float left, float ball_top, float ball);
  float BallWidth(pad_glyphs::Button button, float ball);
  // A picture of the dialog's own (made with the drawer: a logo, a cover) that screenshots show too; kept until
  // Release or Forget.
  void Keep(const rex::ui::ImmediateTexture* texture, std::shared_ptr<const game_ui_art::Image> image);
  void Forget(const rex::ui::ImmediateTexture* texture);
  // The button bar right-aligned to `right`, the balls' top at ball_top, labels' capitals at label_top (pixels).
  struct Prompt {
    pad_glyphs::Button button;
    const char* label;
  };
  void Prompts(ImDrawList* draw, const Prompt* prompts, int count, float right, float ball_top, float label_top);
  // A button's whole picture (the style in use) `height` pixels tall from (left, top), in its own shape; returns its
  // width. As the game draws its bar's icons: the picture fills the icon's quad (the mode select's START).
  float Picture(ImDrawList* draw, pad_glyphs::Button button, float left, float top, float height);
  // Called once the dialog has drawn its window (before ImGui::End), `draw` its window's draw list: while a
  // screenshot (F12) is waiting, keeps what was drawn for it, so the screenshot shows the dialog as on screen
  // (drawn into it on the CPU, shot_raster).
  void Capture(ImDrawList* draw, const ImVec2& display);

 private:
  struct Piece {
    std::unique_ptr<rex::ui::ImmediateTexture> texture;
    int width = 0, height = 0, ink_left = 0, ink_right = 0, cap_top = 0;  // pixels in the picture
    // For screenshots: the picture's pixels, and the text again (in FM4's font: its glyphs' origin and baseline
    // in the picture, its capitals' height in pixels; font null when drawn in the fallback face).
    std::shared_ptr<const game_ui_art::Image> image;
    const game_font::Font* font = nullptr;
    std::u16string chars;
    float origin_x = 0.0f, baseline = 0.0f, cap = 0.0f;
    uint64_t used = 0;  // the frame (frame_) that last drew it
  };
  const Piece* Get(Face face, std::string_view text);
  // `key` the face's (Face, or 100 + a game_font face), `cap` its capitals in pixels, `utf8` whether the text is
  // UTF-8 (else Latin-1).
  const Piece* Get(int key, const game_font::Font* font, float cap, std::string_view text, bool utf8);
  rex::ui::ImGuiDrawer* drawer_;
  float s_ = 0.0f;
  uint32_t generation_ = 0;
  bool first_ = true;
  std::map<std::tuple<int, int, std::string>, Piece> pieces_;
  uint64_t frame_ = 0;  // BeginFrame's count
  static constexpr size_t kPieceCache = 256;  // texts kept past it only while the last frame drew them
  std::map<const rex::ui::ImmediateTexture*, std::shared_ptr<const game_ui_art::Image>> kept_;
  // The buttons' pictures, made at the first use of each in the style in use (A and B at every BeginFrame).
  struct ButtonArt {
    std::unique_ptr<rex::ui::ImmediateTexture> texture;
    pad_glyphs::Picture picture;                       // (its pixels belong to pad_glyphs)
    std::shared_ptr<const game_ui_art::Image> image;  // its copy, for screenshots
  };
  const ButtonArt& ButtonOf(pad_glyphs::Button button);
  std::map<int, ButtonArt> buttons_;
  // The texts drawn this frame (display pixels), for a screenshot to draw again at its size.
  struct TextCall {
    const Piece* piece;
    float x, baseline;
    ImU32 colour;
    float clip_x0 = -1.0e9f, clip_x1 = 1.0e9f;
    uint32_t order = UINT32_MAX;  // the draw list's index count when it was drawn (its place among the shapes)
  };
  bool clip_ = false;
  float clip_x0_ = 0.0f, clip_x1_ = 0.0f;
  std::vector<TextCall> frame_texts_;
};

// The pieces of the look, in the frame's units.
void Dim(ImDrawList* draw, const ImVec2& display);
void TitleRule(ImDrawList* draw, const Frame& f, float x0, float x1, float top);
void ThinRule(ImDrawList* draw, const Frame& f, float x0, float x1, float top);
void ListLine(ImDrawList* draw, const Frame& f, float x, float top, float bottom);
// A focused row's bar: x0 .. x1, kRowPitch tall from top.
void RowBar(ImDrawList* draw, const Frame& f, float x0, float x1, float top);
// The game's spinner end (its LAPS row in Split Screen's GAME OPTIONS): a flat box 53 wide ending at x1 with two
// open arrows; an arrow at the end of the choices greys.
void Arrows(ImDrawList* draw, const Frame& f, float x1, float top, bool left_lit, bool right_lit);
inline constexpr float kArrowsBox = 53.0f;

}  // namespace fm4::popup_look
