#include "app/text_entry.h"

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <imgui.h>
#include <imgui_internal.h>  // ImGuiContext::PlatformImeData: text input without an InputText

#include <rex/cvar.h>
#include <rex/input/input.h>
#include <rex/kernel/xam/xam_ui.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/string.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xio.h>
#include <rex/system/xthread.h>
#include <rex/ui/imgui_drawer.h>

#include "app/dev_tools.h"
#include "app/game_panel.h"
#include "app/host_input.h"
#include "app/pad_glyphs.h"
#include "app/text_entry_chars.h"
#include "game/ui_sound.h"

REXCVAR_DEFINE_STRING(fm4_text_entry_style, "game", "FM4",
                      "The text entry and message boxes the game asks the system for (naming "
                      "a replay, a tune, a livery): \"game\" = an on-screen keyboard in FM4's "
                      "style, \"sdk\" = the SDK's small dialogs (baseline)");
FM4_DEV_CVAR_STRING(fm4_text_entry_test, "", "FM4",
                    "Test: '<seconds>:<dialog>[,<dialog>...]' (keyboard, message) opens each "
                    "dialog in turn through the game's own system calls that many seconds after "
                    "the title starts, and logs what the game gets back");
REXCVAR_DECLARE(bool, mnk_mode);

using rex::X_RESULT;  // the X_ERROR_* macros cast to the unqualified name

namespace fm4::text_entry {
namespace {

using rex::kernel::xam::KeyboardUIRequest;
using rex::kernel::xam::MessageBoxUIRequest;
using Pad = pad_glyphs::Button;

using namespace fm4::panel;

using text_entry_chars::CodePoints;
using text_entry_chars::Typeable;

// ---------------------------------------------------------------------------------------------
// The on-screen keyboard.

class GameKeyboard final : public rex::kernel::xam::KeyboardUI {
 public:
  explicit GameKeyboard(const KeyboardUIRequest& request);
  bool Draw(ImGuiIO& io, std::string& text, bool& cancelled) override;

 private:
  enum class Action { kChar, kCursorLeft, kCursorRight, kSymbols, kAccents, kCaps, kDone,
                      kBackspace, kSpace };
  enum Page { kLetters, kSymbols, kAccents };
  // A key, in grid units: the 10 x 4 keys are one unit each, the side columns 1.8 wide.
  struct Cell {
    Action action;
    int row, column;  // kChar
    float x0, y0, x1, y1;
  };
  static constexpr float kSide = 1.8f;
  static constexpr float kGridWidth = kSide * 2.0f + 10.0f;

  char16_t KeyChar(const Cell& cell) const;
  bool Usable(int index) const;
  int Find(Action action) const;
  int Move(int from, int dx, int dy);
  int Nearest(int from) const;
  void Highlight(int index);
  void Activate(int index);
  void Insert(char16_t c);
  void HandleKeyboard(ImGuiIO& io);
  void HandlePad();
  void Render(ImGuiIO& io);
  void DrawCellContent(ImDrawList* draw, const Cell& cell, ImVec2 a, ImVec2 b, float p,
                       ImU32 colour);

  std::string title_, description_;
  std::u16string text_;
  size_t cursor_ = 0;
  uint32_t max_length_ = 0;
  Page page_ = kLetters;
  bool caps_ = false;
  std::vector<Cell> cells_;
  int highlight_ = 0;
  float preferred_x_ = 0.0f, preferred_y_ = 0.0f;  // where vertical / horizontal moves aim
  PadReader pad_{true};  // typed keys are text here, not the keyboard's pad
  FontFollower fonts_;
  Repeat direction_repeat_, backspace_repeat_, left_repeat_, right_repeat_;
  int held_dx_ = 0, held_dy_ = 0;
  bool first_frame_ = true;
  double now_ = 0.0;
  double edit_time_ = 0.0;   // the caret stays lit for a moment after an edit
  int flash_cell_ = -1;      // the key just pressed shows red
  double flash_until_ = 0.0;
  double full_until_ = 0.0;  // the counter shows red when the limit stops a character
  float scroll_ = 0.0f;      // the field's horizontal scroll, in pixels
  float logged_pitch_ = 0.0f;
  bool done_ = false, cancelled_ = false;
};

GameKeyboard::GameKeyboard(const KeyboardUIRequest& request)
    : title_(request.title), description_(request.description), max_length_(request.max_length) {
  if (title_.empty()) std::swap(title_, description_);
  if (title_.empty()) title_ = "Enter text";
  std::u16string preset;
  for (const unsigned c : CodePoints(request.default_text)) {
    if (Typeable(c)) preset.push_back(char16_t(c));
  }
  text_ = std::move(preset);
  if (text_.size() > max_length_) text_.resize(max_length_);
  cursor_ = text_.size();
  for (int row = 0; row < 4; ++row) {
    for (int column = 0; column < 10; ++column) {
      const float x = kSide + float(column);
      cells_.push_back({Action::kChar, row, column, x, float(row), x + 1.0f, float(row + 1)});
    }
  }
  constexpr float third = 5.0f / 3.0f;
  const float right = kSide + 10.0f;
  cells_.push_back({Action::kCursorLeft, 0, 0, 0.0f, 0.0f, kSide, third});
  cells_.push_back({Action::kSymbols, 0, 0, 0.0f, third, kSide, third * 2.0f});
  cells_.push_back({Action::kCaps, 0, 0, 0.0f, third * 2.0f, kSide, 5.0f});
  cells_.push_back({Action::kCursorRight, 0, 0, right, 0.0f, kGridWidth, third});
  cells_.push_back({Action::kAccents, 0, 0, right, third, kGridWidth, third * 2.0f});
  cells_.push_back({Action::kDone, 0, 0, right, third * 2.0f, kGridWidth, 5.0f});
  cells_.push_back({Action::kBackspace, 0, 0, kSide, 4.0f, kSide + 5.0f, 5.0f});
  cells_.push_back({Action::kSpace, 0, 0, kSide + 5.0f, 4.0f, kSide + 10.0f, 5.0f});
  Highlight(10);  // q
}

char16_t GameKeyboard::KeyChar(const Cell& cell) const {
  // Kept small: the letters page as the 360's; symbols the game's fonts are sure to have; the
  // accented letters of the game's European languages (Caps gives their capitals).
  static constexpr std::u16string_view kPages[3][4] = {
      {u"1234567890", u"qwertyuiop", u"asdfghjkl-", u"zxcvbnm_@."},
      {u"!?\"'#$%&*+", u"()[]{}<>=^", u",;:/\\|`~-_",
       u"\u00A3\u00A5\u00A2\u00A9\u00AE\u00B0\u00A1\u00BF\u00AB\u00BB"},
      {u"\u00E0\u00E1\u00E2\u00E4\u00E3\u00E5\u00E6\u00E7\u00E8\u00E9",
       u"\u00EA\u00EB\u00EC\u00ED\u00EE\u00EF\u00F1\u00F2\u00F3\u00F4",
       u"\u00F6\u00F5\u00F8\u0153\u00F9\u00FA\u00FB\u00FC\u00FD\u00FF", u"\u00DF\u00F0\u00FE"},
  };
  if (cell.action != Action::kChar) return 0;
  const std::u16string_view row = kPages[page_][cell.row];
  if (size_t(cell.column) >= row.size()) return 0;
  const char16_t c = row[cell.column];
  return caps_ ? Upper(c) : c;
}

bool GameKeyboard::Usable(int index) const {
  const Cell& cell = cells_[index];
  return cell.action != Action::kChar || KeyChar(cell) != 0;
}

int GameKeyboard::Find(Action action) const {
  for (int i = 0; i < int(cells_.size()); ++i) {
    if (cells_[i].action == action) return i;
  }
  return -1;
}

void GameKeyboard::Highlight(int index) {
  highlight_ = index;
  preferred_x_ = (cells_[index].x0 + cells_[index].x1) * 0.5f;
  preferred_y_ = (cells_[index].y0 + cells_[index].y1) * 0.5f;
}

// The next key in a direction: the nearest one beyond this key's edge, weighting how far it is off
// the line the highlight travels (which remembers the row or column it came from, so going
// through a large key and back returns to the same row or column); past the edge it wraps round.
int GameKeyboard::Move(int from, int dx, int dy) {
  const Cell& c = cells_[from];
  auto off_line = [](float v, float lo, float hi) { return v < lo ? lo - v : (v > hi ? v - hi : 0.0f); };
  int best = -1;
  float best_score = FLT_MAX;
  for (int i = 0; i < int(cells_.size()); ++i) {
    if (i == from || !Usable(i)) continue;
    const Cell& o = cells_[i];
    float ahead, off;
    if (dx) {
      ahead = dx > 0 ? o.x0 - c.x1 : c.x0 - o.x1;
      off = off_line(preferred_y_, o.y0, o.y1);
    } else {
      ahead = dy > 0 ? o.y0 - c.y1 : c.y0 - o.y1;
      off = off_line(preferred_x_, o.x0, o.x1);
    }
    if (ahead < -0.01f) continue;
    // Staying on the line wins: past the last letter of a short row the highlight goes on to
    // the side column, not up a row.
    const float score = ahead + 20.0f * off;
    if (score < best_score) {
      best_score = score;
      best = i;
    }
  }
  if (best < 0) {
    // Wrap: the key on the far side, on the same line.
    float best_off = FLT_MAX, best_edge = FLT_MAX;
    for (int i = 0; i < int(cells_.size()); ++i) {
      if (!Usable(i)) continue;
      const Cell& o = cells_[i];
      const float off = dx ? off_line(preferred_y_, o.y0, o.y1) : off_line(preferred_x_, o.x0, o.x1);
      const float edge = dx > 0 ? o.x0 : dx < 0 ? -o.x1 : dy > 0 ? o.y0 : -o.y1;
      if (off < best_off - 0.01f || (off < best_off + 0.01f && edge < best_edge)) {
        best_off = off;
        best_edge = edge;
        best = i;
      }
    }
  }
  if (best < 0) return from;
  // The line remembered across the move, kept inside the new key, off its edges so it never sits
  // on the border between two rows or columns.
  const Cell& n = cells_[best];
  auto inside = [](float v, float lo, float hi) { return std::clamp(v, lo + 0.05f, hi - 0.05f); };
  if (dx) {
    preferred_x_ = (n.x0 + n.x1) * 0.5f;
    preferred_y_ = inside(preferred_y_, n.y0, n.y1);
  } else {
    preferred_y_ = (n.y0 + n.y1) * 0.5f;
    preferred_x_ = inside(preferred_x_, n.x0, n.x1);
  }
  return best;
}

int GameKeyboard::Nearest(int from) const {
  const float x = (cells_[from].x0 + cells_[from].x1) * 0.5f;
  const float y = (cells_[from].y0 + cells_[from].y1) * 0.5f;
  int best = from;
  float best_distance = FLT_MAX;
  for (int i = 0; i < int(cells_.size()); ++i) {
    if (!Usable(i)) continue;
    const float ox = (cells_[i].x0 + cells_[i].x1) * 0.5f - x;
    const float oy = (cells_[i].y0 + cells_[i].y1) * 0.5f - y;
    if (ox * ox + oy * oy < best_distance) {
      best_distance = ox * ox + oy * oy;
      best = i;
    }
  }
  return best;
}

void GameKeyboard::Insert(char16_t c) {
  if (text_.size() >= max_length_) {
    full_until_ = now_ + 0.6;
    return;
  }
  text_.insert(cursor_, 1, c);
  ++cursor_;
  edit_time_ = now_;
}

// A key pressed (the pad, or a click): FM4's accept sound, or its error sound when the key can do nothing (the
// field full, nothing before the cursor to delete, the cursor already at that end).
void GameKeyboard::Activate(int index) {
  if (index < 0 || !Usable(index)) return;
  flash_cell_ = index;
  flash_until_ = now_ + 0.12;
  const Cell& cell = cells_[index];
  const size_t length = text_.size(), cursor = cursor_;
  bool did = true;
  switch (cell.action) {
    case Action::kChar: Insert(KeyChar(cell)); did = text_.size() != length; break;
    case Action::kSpace: Insert(u' '); did = text_.size() != length; break;
    case Action::kBackspace:
      if (cursor_ > 0) {
        text_.erase(--cursor_, 1);
        edit_time_ = now_;
      }
      did = cursor_ != cursor;
      break;
    case Action::kCursorLeft:
      if (cursor_ > 0) --cursor_;
      edit_time_ = now_;
      did = cursor_ != cursor;
      break;
    case Action::kCursorRight:
      if (cursor_ < text_.size()) ++cursor_;
      edit_time_ = now_;
      did = cursor_ != cursor;
      break;
    case Action::kSymbols: page_ = page_ == kSymbols ? kLetters : kSymbols; break;
    case Action::kAccents: page_ = page_ == kAccents ? kLetters : kAccents; break;
    case Action::kCaps: caps_ = !caps_; break;
    case Action::kDone: done_ = true; break;
  }
  ui_sound::Play(did ? ui_sound::Sound::kAccept : ui_sound::Sound::kError);
  if (!Usable(highlight_)) Highlight(Nearest(highlight_));
}

void GameKeyboard::HandleKeyboard(ImGuiIO& io) {
  for (int i = 0; i < io.InputQueueCharacters.Size; ++i) {
    const unsigned c = io.InputQueueCharacters[i];
    if (Typeable(c)) Insert(char16_t(c));
  }
  if (ImGui::IsKeyPressed(ImGuiKey_Backspace) && cursor_ > 0) {
    text_.erase(--cursor_, 1);
    edit_time_ = now_;
  }
  if (ImGui::IsKeyPressed(ImGuiKey_Delete) && cursor_ < text_.size()) {
    text_.erase(cursor_, 1);
    edit_time_ = now_;
  }
  if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) && cursor_ > 0) {
    --cursor_;
    edit_time_ = now_;
  }
  if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) && cursor_ < text_.size()) {
    ++cursor_;
    edit_time_ = now_;
  }
  if (ImGui::IsKeyPressed(ImGuiKey_Home, false)) cursor_ = 0;
  if (ImGui::IsKeyPressed(ImGuiKey_End, false)) cursor_ = text_.size();
  if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false)) {
    // The clipboard's characters one by one, as typed: what the field cannot hold is left out.
    if (const char* clip = ImGui::GetClipboardText()) {
      for (const unsigned c : CodePoints(clip)) {
        if (Typeable(c)) Insert(char16_t(c));
      }
    }
  }
  // Typing on a keyboard is silent; Enter and Escape sound as A and B.
  if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
    done_ = true;
    ui_sound::Accept();
  }
  if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    done_ = true;
    cancelled_ = true;
    ui_sound::Back();
  }
}

void GameKeyboard::HandlePad() {
  using namespace rex::input;
  pad_.Update(now_);
  int dx = 0, dy = 0;
  PadDirection(pad_.state(), &dx, &dy);
  if (dx != held_dx_ || dy != held_dy_) direction_repeat_.held = false;
  held_dx_ = dx;
  held_dy_ = dy;
  const bool backspace = pad_.Held(X_INPUT_GAMEPAD_X);
  const bool left = pad_.Held(X_INPUT_GAMEPAD_LEFT_SHOULDER);
  const bool right = pad_.Held(X_INPUT_GAMEPAD_RIGHT_SHOULDER);
  if (!pad_.armed()) {
    // Held when the keyboard opened: wait for a fresh press.
    direction_repeat_.held = dx || dy;
    backspace_repeat_.held = backspace;
    left_repeat_.held = left;
    right_repeat_.held = right;
    return;
  }
  if (direction_repeat_.Update(dx || dy, now_)) {
    const int was = highlight_;
    if (dx) highlight_ = Move(highlight_, dx, 0);
    if (dy) highlight_ = Move(highlight_, 0, dy);
    if (highlight_ != was) ui_sound::Focus(true);  // the keys wrap round: no end sound
  }
  if (pad_.Pressed(X_INPUT_GAMEPAD_A)) Activate(highlight_);
  if (backspace_repeat_.Update(backspace, now_)) Activate(Find(Action::kBackspace));
  if (pad_.Pressed(X_INPUT_GAMEPAD_Y)) Activate(Find(Action::kSpace));
  if (left_repeat_.Update(left, now_)) Activate(Find(Action::kCursorLeft));
  if (right_repeat_.Update(right, now_)) Activate(Find(Action::kCursorRight));
  if (pad_.LeftTriggerPressed()) Activate(Find(Action::kSymbols));
  if (pad_.RightTriggerPressed()) Activate(Find(Action::kAccents));
  if (pad_.Pressed(X_INPUT_GAMEPAD_LEFT_THUMB)) Activate(Find(Action::kCaps));
  if (pad_.Pressed(X_INPUT_GAMEPAD_START)) Activate(Find(Action::kDone));
  if (pad_.Pressed(X_INPUT_GAMEPAD_B)) {
    done_ = true;
    cancelled_ = true;
    ui_sound::Back();
  }
}

void GameKeyboard::DrawCellContent(ImDrawList* draw, const Cell& cell, ImVec2 a, ImVec2 b,
                                   float p, ImU32 colour) {
  const ImVec2 centre((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
  if (cell.action == Action::kChar) {
    const char16_t c = KeyChar(cell);
    if (!c) return;
    CentredText(draw, FaceAt(kFaceHeading, p), centre, colour,
                rex::string::to_utf8(std::u16string(1, c)));
    return;
  }
  Pad button = Pad::kA;
  const char* label = "";
  switch (cell.action) {
    case Action::kCursorLeft: button = Pad::kLB, label = "CURSOR"; break;
    case Action::kCursorRight: button = Pad::kRB, label = "CURSOR"; break;
    case Action::kSymbols: button = Pad::kLT, label = "SYMBOLS"; break;
    case Action::kAccents: button = Pad::kRT, label = "ACCENTS"; break;
    case Action::kCaps: button = Pad::kLeftStick, label = "CAPS"; break;
    case Action::kDone: button = Pad::kStart, label = "DONE"; break;
    case Action::kBackspace: button = Pad::kX, label = "BACKSPACE"; break;
    case Action::kSpace: button = Pad::kY, label = "SPACE"; break;
    default: break;
  }
  const float glyph = p * 0.38f;
  const float glyph_width = pad_glyphs::Width(button, glyph);
  const Font label_font = FaceAt(kFaceLabel, p);
  const ImVec2 label_extent = Measure(label_font, label);
  ImFont* glyph_font = label_font.font;
  if (cell.action == Action::kBackspace || cell.action == Action::kSpace) {
    // Picture and label side by side.
    const float gap = p * 0.15f, total = glyph_width + gap + label_extent.x;
    const float x = centre.x - total * 0.5f;
    pad_glyphs::Draw(draw, glyph_font, ImVec2(x, centre.y), glyph, button);
    Text(draw, label_font, ImVec2(x + glyph_width + gap, centre.y - label_extent.y * 0.5f), colour,
         label);
    return;
  }
  // Picture over label; the cursor keys' pictures with the arrow of their way.
  const float stack = glyph + p * 0.12f + label_extent.y;
  const float glyph_y = centre.y - stack * 0.5f + glyph * 0.5f;
  const float arrow = glyph * 0.36f, arrow_gap = p * 0.08f;
  float x = centre.x - glyph_width * 0.5f;
  if (cell.action == Action::kCursorLeft || cell.action == Action::kCursorRight) {
    const bool left = cell.action == Action::kCursorLeft;
    x = centre.x - (glyph_width + arrow_gap + arrow) * 0.5f + (left ? arrow + arrow_gap : 0.0f);
    const float ax = left ? x - arrow_gap - arrow : x + glyph_width + arrow_gap;
    const float h = arrow * 0.6f;
    if (left) {
      draw->AddTriangleFilled(ImVec2(ax, glyph_y), ImVec2(ax + arrow, glyph_y - h),
                              ImVec2(ax + arrow, glyph_y + h), colour);
    } else {
      draw->AddTriangleFilled(ImVec2(ax + arrow, glyph_y), ImVec2(ax, glyph_y + h),
                              ImVec2(ax, glyph_y - h), colour);
    }
  }
  pad_glyphs::Draw(draw, glyph_font, ImVec2(x, glyph_y), glyph, button);
  Text(draw, label_font,
       ImVec2(centre.x - label_extent.x * 0.5f, centre.y + stack * 0.5f - label_extent.y), colour,
       label);
}

void GameKeyboard::Render(ImGuiIO& io) {
  const ImVec2 display = io.DisplaySize;
  const float p = Pitch(display);
  fonts_.Update(p, now_, first_frame_);
  const float pad = p * 0.5f, width = p * kGridWidth;
  const float row = p * 0.74f, gap = std::max(1.0f, p * 0.07f);
  const float field_height = p * 0.82f, counter_height = p * 0.38f, prompts_height = p * 0.62f;
  const float panel_w = width + pad * 2.0f;
  const float panel_h = pad + HeadingHeight(description_, width, p) + field_height +
                        counter_height + row * 5.0f + p * 0.25f + prompts_height + pad * 0.5f;
  const ImVec2 a((display.x - panel_w) * 0.5f, (display.y - panel_h) * 0.5f);
  const ImVec2 b(a.x + panel_w, a.y + panel_h);

  const bool open = BeginScreen("##fm4_text_entry", display, first_frame_);
  ImDrawList* draw = ImGui::GetWindowDrawList();
  draw->AddRectFilled(ImVec2(0.0f, 0.0f), display, kDim);
  DrawPanel(draw, a, b, p);
  const float x = a.x + pad;
  float y = DrawHeading(draw, title_, description_, x, a.y + pad, width, p);

  // The text field.
  const ImVec2 fa(x, y), fb(x + width, y + field_height);
  draw->AddRectFilled(fa, fb, kFieldBg);
  draw->AddRect(fa, fb, kFieldEdge, 0.0f, 0, std::max(1.0f, p * 0.015f));
  draw->AddRectFilled(ImVec2(fa.x, fb.y - std::max(1.0f, p * 0.04f)), fb, kRed);
  const Font field = FaceAt(kFaceField, p);
  const float text_size = field.size, inset = p * 0.22f, room = width - inset * 2.0f;
  const std::string utf8 = rex::string::to_utf8(text_);
  auto width_to = [&](size_t n) {
    return Measure(field, rex::string::to_utf8(std::u16string_view(text_).substr(0, n))).x;
  };
  const float caret_x = width_to(cursor_);
  const float text_w = Measure(field, utf8).x;
  if (caret_x - scroll_ > room) scroll_ = caret_x - room;
  if (caret_x - scroll_ < 0.0f) scroll_ = caret_x;
  scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, text_w - room));
  const float text_x = fa.x + inset - scroll_, text_y = (fa.y + fb.y) * 0.5f - text_size * 0.55f;
  draw->PushClipRect(ImVec2(fa.x + inset * 0.5f, fa.y), ImVec2(fb.x - inset * 0.5f, fb.y), true);
  Text(draw, field, ImVec2(text_x, text_y), kTitle, utf8);
  const bool caret_lit = now_ - edit_time_ < 0.5 || std::fmod(now_, 1.0) < 0.6;
  const ImVec2 caret(text_x + caret_x, text_y);
  if (caret_lit) {
    draw->AddRectFilled(ImVec2(caret.x, caret.y + text_size * 0.08f),
                        ImVec2(caret.x + std::max(1.0f, p * 0.03f), caret.y + text_size * 1.08f),
                        kTitle);
  }
  draw->PopClipRect();
  WantTextInput(caret, text_size);
  // A click in the field moves the caret there.
  if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::IsMouseHoveringRect(fa, fb)) {
    const float target = io.MousePos.x - text_x;
    size_t best = 0;
    float best_distance = FLT_MAX;
    for (size_t n = 0; n <= text_.size(); ++n) {
      const float distance = std::abs(width_to(n) - target);
      if (distance < best_distance) {
        best_distance = distance;
        best = n;
      }
    }
    cursor_ = best;
    edit_time_ = now_;
  }
  y = fb.y;
  {
    const Font label = FaceAt(kFaceLabel, p);
    const std::string count = std::to_string(text_.size()) + " / " + std::to_string(max_length_);
    const ImVec2 extent = Measure(label, count);
    Text(draw, label, ImVec2(fb.x - extent.x, y + p * 0.06f), now_ < full_until_ ? kRed : kBody,
         count);
  }
  y += counter_height;
  if (std::abs(p - logged_pitch_) > 0.5f) {  // on opening, and when the window is resized
    logged_pitch_ = p;
    REXLOG_INFO("[fm4] text entry: keys at {:.0f},{:.0f} pitch {:.1f} row {:.1f} (display {}x{})", x,
                y, p, row, display.x, display.y);
  }

  // The keys.
  const bool mouse_moved = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f;
  for (int i = 0; i < int(cells_.size()); ++i) {
    const Cell& cell = cells_[i];
    const ImVec2 ka(x + cell.x0 * p + gap * 0.5f, y + cell.y0 * row + gap * 0.5f);
    const ImVec2 kb(x + cell.x1 * p - gap * 0.5f, y + cell.y1 * row - gap * 0.5f);
    const bool usable = Usable(i);
    ImGui::SetCursorScreenPos(ka);
    ImGui::PushID(i);
    const bool clicked = ImGui::InvisibleButton("##key", ImVec2(kb.x - ka.x, kb.y - ka.y));
    const bool hovered = ImGui::IsItemHovered();
    ImGui::PopID();
    if (usable && hovered && mouse_moved) Highlight(i);
    if (usable && clicked) {
      Highlight(i);
      Activate(i);
    }
    const bool highlighted = i == highlight_;
    const bool flash = i == flash_cell_ && now_ < flash_until_;
    const bool lamp = (cell.action == Action::kCaps && caps_) ||
                      (cell.action == Action::kSymbols && page_ == kSymbols) ||
                      (cell.action == Action::kAccents && page_ == kAccents);
    DrawKey(draw, ka, kb, p, highlighted, flash, cell.action == Action::kDone, lamp, !usable);
    if (usable) DrawCellContent(draw, cell, ka, kb, p, KeyTextColour(highlighted, flash));
  }
  y += row * 5.0f + p * 0.25f;

  DrawPrompts(draw, x, y, width, p, {{Pad::kA, "SELECT"}, {Pad::kB, "CANCEL"}});
  ImGui::End();
  (void)open;
}

bool GameKeyboard::Draw(ImGuiIO& io, std::string& text, bool& cancelled) {
  now_ = ImGui::GetTime();
  if (first_frame_) edit_time_ = now_;
  HandleKeyboard(io);
  if (!done_) HandlePad();
  Render(io);
  first_frame_ = false;
  if (!done_) return false;
  cancelled = cancelled_;
  if (!cancelled_) text = rex::string::to_utf8(text_);
  REXLOG_INFO("[fm4] text entry: {} ({} characters)", cancelled_ ? "cancelled" : "done",
              text_.size());
  return true;
}

// ---------------------------------------------------------------------------------------------
// The message box: FM4's menu bars, one per button.

class GameMessageBox final : public rex::kernel::xam::MessageBoxUI {
 public:
  explicit GameMessageBox(const MessageBoxUIRequest& request)
      : title_(request.title), text_(request.text), buttons_(request.buttons) {
    if (title_.empty()) std::swap(title_, text_);
    if (buttons_.empty()) buttons_.push_back("OK");
    highlight_ = int(std::min<size_t>(request.active_button, buttons_.size() - 1));
  }

  bool Draw(ImGuiIO& io, uint32_t& button) override {
    using namespace rex::input;
    now_ = ImGui::GetTime();
    const int count = int(buttons_.size());
    // The pad: up / down (or left / right) moves, A picks. B is not a choice here: the SDK's
    // dialog has no cancel either, so the game gets one of its buttons as before.
    pad_.Update(now_);
    int dx = 0, dy = 0;
    PadDirection(pad_.state(), &dx, &dy);
    const int step = dy ? dy : dx;
    if (step != held_step_) repeat_.held = false;
    held_step_ = step;
    const int was = highlight_;
    if (!pad_.armed()) {
      repeat_.held = step != 0;
    } else if (repeat_.Update(step != 0, now_)) {
      highlight_ = (highlight_ + step + count) % count;
    }
    bool chosen = pad_.Pressed(X_INPUT_GAMEPAD_A);
    // The arrows and Enter as such only without the keyboard's pad (with it, the D-pad's and A's keys reach the pad
    // by the bindings, read above).
    if (FixedKeys()) {
      if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) || ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
        highlight_ = (highlight_ + count - 1) % count;
      }
      if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
        highlight_ = (highlight_ + 1) % count;
      }
      if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
        chosen = true;
      }
    }
    // FM4's menu sounds: a move (the buttons wrap round: no end sound); the choice below.
    if (highlight_ != was) ui_sound::Focus(true);

    const ImVec2 display = io.DisplaySize;
    const float p = Pitch(display);
    fonts_.Update(p, now_, first_frame_);
    const float pad = p * 0.5f, width = p * 8.6f;
    const float bar = p * 0.62f, bar_gap = p * 0.1f;
    const Font body = FaceAt(kFaceBody, p), label_font = FaceAt(kFaceLabel, p);
    const float text_h = text_.empty() ? 0.0f : Measure(body, text_, width).y + p * 0.3f;
    const float panel_w = width + pad * 2.0f;
    const float panel_h = pad + HeadingHeight("", width, p) + text_h + count * (bar + bar_gap) +
                          p * 0.2f + p * 0.62f + pad * 0.5f;
    const ImVec2 a((display.x - panel_w) * 0.5f, (display.y - panel_h) * 0.5f);
    const ImVec2 b(a.x + panel_w, a.y + panel_h);
    BeginScreen("##fm4_message_box", display, first_frame_);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(ImVec2(0.0f, 0.0f), display, kDim);
    DrawPanel(draw, a, b, p);
    const float x = a.x + pad;
    float y = DrawHeading(draw, title_, "", x, a.y + pad, width, p);
    if (!text_.empty()) {
      Text(draw, body, ImVec2(x, y), kBody, text_, width);
      y += text_h;
    }
    const bool mouse_moved = io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f;
    for (int i = 0; i < count; ++i) {
      const ImVec2 ka(x, y), kb(x + width, y + bar);
      ImGui::SetCursorScreenPos(ka);
      ImGui::PushID(i);
      const bool clicked = ImGui::InvisibleButton("##button", ImVec2(kb.x - ka.x, kb.y - ka.y));
      if (ImGui::IsItemHovered() && mouse_moved) highlight_ = i;
      ImGui::PopID();
      if (clicked) {
        highlight_ = i;
        chosen = true;
      }
      const bool highlighted = i == highlight_;
      DrawKey(draw, ka, kb, p, highlighted, chosen && highlighted, false, false, false);
      const std::string label = UpperUtf8(buttons_[i]);
      const ImVec2 extent = Measure(label_font, label);
      Text(draw, label_font, ImVec2(ka.x + p * 0.3f, (ka.y + kb.y) * 0.5f - extent.y * 0.5f),
           KeyTextColour(highlighted, false), label);
      y += bar + bar_gap;
    }
    y += p * 0.2f;
    DrawPrompts(draw, x, y, width, p, {{Pad::kA, "SELECT"}});
    ImGui::End();
    first_frame_ = false;
    if (!chosen) return false;
    ui_sound::Accept();
    button = uint32_t(highlight_);
    REXLOG_INFO("[fm4] message box: button {} chosen", highlight_);
    return true;
  }

 private:
  std::string title_, text_;
  std::vector<std::string> buttons_;
  int highlight_ = 0;
  keyboard_input::MenuKeysPage menu_keys_;  // the keyboard is the menus' while the box shows
  PadReader pad_;
  FontFollower fonts_;
  Repeat repeat_;
  int held_step_ = 0;
  bool first_frame_ = true;
  double now_ = 0.0;
};

// ---------------------------------------------------------------------------------------------
// The test: the game's own system calls, from a kernel thread with guest memory (the development
// build only).
#if FM4EVER_DEV_TOOLS

void WriteGuestString(uint8_t* host, std::u16string_view text) {
  for (size_t i = 0; i < text.size(); ++i) {
    rex::memory::store_and_swap<uint16_t>(host + i * 2, uint16_t(text[i]));
  }
  rex::memory::store_and_swap<uint16_t>(host + text.size() * 2, 0);
}

mapped_wstring GuestString(uint8_t* host, uint32_t guest, uint32_t offset) {
  return mapped_wstring(reinterpret_cast<char16_t*>(host + offset), guest + offset);
}

// Waits for the dialog's overlapped completion; returns its result.
uint32_t WaitOverlapped(uint8_t* overlapped) {
  while (rex::system::XOverlappedGetResult(overlapped) == X_ERROR_IO_PENDING) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  return rex::system::XOverlappedGetResult(overlapped);
}

void TestKeyboard() {
  auto* memory = REX_KERNEL_MEMORY();
  // As naming a replay: up to 15 characters (a 16-character buffer with its terminator).
  constexpr uint32_t kBufferLength = 16;
  constexpr uint32_t kTitle = 0x000, kDescription = 0x080, kDefault = 0x200, kBuffer = 0x280,
                     kOverlapped = 0x300, kSize = 0x400;
  const uint32_t guest = memory->SystemHeapAlloc(kSize);
  uint8_t* host = memory->TranslateVirtual(guest);
  std::memset(host, 0, kSize);
  WriteGuestString(host + kTitle, u"Save Replay");
  WriteGuestString(host + kDescription,
                   u"Enter a name for your replay. Names can be up to 15 characters long.");
  WriteGuestString(host + kDefault, u"M3replay");
  std::memset(host + kBuffer, 0xEE, kBufferLength * 2);  // to see the buffer is written whole
  const u32 call = rex::kernel::xam::XamShowKeyboardUI_entry(
      0, 0, GuestString(host, guest, kDefault), GuestString(host, guest, kTitle),
      GuestString(host, guest, kDescription), GuestString(host, guest, kBuffer), kBufferLength,
      mapped_void(host + kOverlapped, guest + kOverlapped));
  const uint32_t result = WaitOverlapped(host + kOverlapped);
  const uint32_t extended =
      rex::memory::load_and_swap<uint32_t>(host + kOverlapped + 24);  // X_OVERLAPPED.dwExtendedError
  std::u16string text;
  size_t n = 0;
  for (; n < kBufferLength; ++n) {
    const char16_t c = char16_t(rex::memory::load_and_swap<uint16_t>(host + kBuffer + n * 2));
    if (!c) break;
    text.push_back(c);
  }
  bool zero_after = true;
  for (size_t i = (n + 1) * 2; i < kBufferLength * 2; ++i) zero_after &= host[kBuffer + i] == 0;
  REXLOG_INFO(
      "[fm4] text entry test: XamShowKeyboardUI returned {:08X}; completed with result {:08X}, "
      "extended error {:08X}; buffer '{}' ({} characters, terminated: {}, zeros after: {})",
      uint32_t(call), result, extended, rex::string::to_utf8(text), text.size(), n < kBufferLength,
      zero_after);
  memory->SystemHeapFree(guest);
}

void TestMessageBox() {
  auto* memory = REX_KERNEL_MEMORY();
  constexpr uint32_t kTitle = 0x000, kText = 0x080, kButtons = 0x200, kButtonText = 0x210,
                     kResult = 0x2F0, kOverlapped = 0x300, kSize = 0x400;
  const uint32_t guest = memory->SystemHeapAlloc(kSize);
  uint8_t* host = memory->TranslateVirtual(guest);
  std::memset(host, 0, kSize);
  WriteGuestString(host + kTitle, u"Overwrite Replay");
  WriteGuestString(host + kText, u"A replay with this name already exists. Overwrite it?");
  const char16_t* labels[] = {u"Yes", u"No"};
  for (uint32_t i = 0; i < 2; ++i) {
    const uint32_t offset = kButtonText + i * 0x20;
    WriteGuestString(host + offset, labels[i]);
    rex::memory::store_and_swap<uint32_t>(host + kButtons + i * 4, guest + offset);
  }
  rex::memory::store_and_swap<uint32_t>(host + kResult, 0xFFFFFFFF);
  const u32 call = rex::kernel::xam::XamShowMessageBoxUI_entry(
      0, GuestString(host, guest, kTitle), GuestString(host, guest, kText), 2,
      mapped_u32(reinterpret_cast<be_u32*>(host + kButtons), guest + kButtons), 1, 0,
      mapped_u32(reinterpret_cast<be_u32*>(host + kResult), guest + kResult),
      mapped_void(host + kOverlapped, guest + kOverlapped));
  const uint32_t result = WaitOverlapped(host + kOverlapped);
  REXLOG_INFO(
      "[fm4] text entry test: XamShowMessageBoxUI returned {:08X}; completed with result {:08X}; "
      "button {}",
      uint32_t(call), result, rex::memory::load_and_swap<uint32_t>(host + kResult));
  memory->SystemHeapFree(guest);
}

void RunTest(const std::string& spec) {
  const size_t colon = spec.find(':');
  const double seconds = std::strtod(spec.c_str(), nullptr);
  std::this_thread::sleep_for(std::chrono::milliseconds(int64_t(seconds * 1000.0)));
  std::string_view dialogs =
      colon == std::string::npos ? std::string_view("keyboard") : std::string_view(spec).substr(colon + 1);
  while (!dialogs.empty()) {
    const size_t comma = dialogs.find(',');
    const std::string_view dialog = dialogs.substr(0, comma);
    REXLOG_INFO("[fm4] text entry test: opening {}", dialog);
    if (dialog == "keyboard") {
      TestKeyboard();
    } else if (dialog == "message") {
      TestMessageBox();
    } else {
      REXLOG_WARN("[fm4] text entry test: unknown dialog '{}'", dialog);
    }
    if (comma == std::string_view::npos) break;
    dialogs.remove_prefix(comma + 1);
    std::this_thread::sleep_for(std::chrono::seconds(1));
  }
  REXLOG_INFO("[fm4] text entry test: finished");
}
#endif  // FM4EVER_DEV_TOOLS

}  // namespace

void ConfigureFonts(ImFontAtlas* atlas) {
  // At start for a nominal pitch; again (the SDK rebuilding the atlas) for the window's.
  for (int face = 0; face < kFaceCount; ++face) {
    const bool bold = face == kFaceHeading || face == kFaceLabel || face == kFaceBig;
    const float size = std::max(6.0f, kFaceSize[face] * g_font_pitch);
    g_faces[face] = bold ? AddSystemFont(atlas, {"arialbd.ttf", "segoeuib.ttf"}, size)
                         : AddSystemFont(atlas, {"arial.ttf", "segoeui.ttf"}, size);
  }
}

void Install() {
  rex::kernel::xam::SetKeyboardUIFactory(
      [](const KeyboardUIRequest& request) -> std::unique_ptr<rex::kernel::xam::KeyboardUI> {
        // (The default text is the player's own name for a replay, tune or livery: its length only.)
        REXLOG_INFO("[fm4] text entry: '{}' / '{}', default of {} bytes, {} characters at most, flags "
                    "{:08X}",
                    request.title, request.description, request.default_text.size(), request.max_length,
                    request.flags);
        if (REXCVAR_GET(fm4_text_entry_style) == "sdk") return nullptr;
        return std::make_unique<GameKeyboard>(request);
      });
  rex::kernel::xam::SetMessageBoxUIFactory(
      [](const MessageBoxUIRequest& request) -> std::unique_ptr<rex::kernel::xam::MessageBoxUI> {
        REXLOG_INFO("[fm4] message box: '{}', {} buttons, flags {:08X}", request.title,
                    request.buttons.size(), request.flags);
        if (REXCVAR_GET(fm4_text_entry_style) == "sdk") return nullptr;
        return std::make_unique<GameMessageBox>(request);
      });
}

void StartTest() {
#if FM4EVER_DEV_TOOLS
  const std::string spec = REXCVAR_GET(fm4_text_entry_test);
  if (spec.empty()) return;
  static rex::system::object_ref<rex::system::XHostThread> thread;
  thread = rex::system::object_ref<rex::system::XHostThread>(
      new rex::system::XHostThread(REX_KERNEL_STATE(), 128 * 1024, 0, [spec]() {
        RunTest(spec);
        return 0;
      }));
  thread->set_name("FM4 text entry test");
  thread->Create();
#endif
}

}  // namespace fm4::text_entry
