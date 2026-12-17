// Quick Race and Hot Lap's RACE SETTINGS dialog (the GRID row and the title); see laps_dialog.h.
//
// The look is FM4's own pop-up (app\popup_look.h, mocked up from the game's SETUP MANAGER): the window
// dimmed, the column x 305-975 of the game's 1280x720 frame centred in the window (an ultrawide window
// keeps it in the middle), the title RACE SETTINGS, its rule, the rows LAPS and (Quick Race only: Hot Lap
// has no other cars) GRID, named NUMBER OF OPPONENTS (the follow-up; it read GRID SIZE before) and
// showing the field less the player's car, 1 to 15 - the focused row's red-edged bar holding its name,
// its value and the game's spinner arrows (the box at the bar's end; an arrow greys at an end: FM4's own
// lists do not wrap), the other row's text grey; DEFAULT beside the track's own count and beside 11
// opponents (12 cars), MAX beside 15 (16) - the line beside the list, the light rule and A SELECT, B
// CANCEL, Y DEFAULTS (FM4's OPTIONS order: A SAVE, B CANCEL, Y RESET TO DEFAULT) with the controller
// style's button pictures (pad_glyphs). Up / down (D-pad, left stick, the arrow keys) move between the
// rows; left / right change the focused one (held, they repeat; LAPS speeds up to steps of five). On a
// point-to-point track (Quick Race only) LAPS shows 1 in the look's darker grey and cannot be chosen: the
// focus starts on GRID and stays there. A (Enter) keeps both, B (Escape) leaves both as they were. Y (the
// R key, the menus' Y) puts LAPS at its DEFAULT, the track's own count, and GRID at ENHANCEMENTS > GRID
// SIZE's field, the number the row opens on untouched; on a point-to-point track GRID only - and the
// dialog stays open. In Hot Lap LAPS starts with UNLIMITED (the 360's endless session), marked DEFAULT
// and where Y puts it; one step right is 1 lap. Each sounds as FM4's own lists and OPTIONS rows do
// (game\ui_sound.h; Y as RESET TO DEFAULT, every press). The game's pad is blocked while the dialog
// shows; what is still held when it closes stays hidden from the game until released (host_input).
#include "app/laps_dialog.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include <imgui.h>

#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/windowed_app_context.h>

#include "app/game_panel.h"
#include "app/host_input.h"
#include "app/pad_glyphs.h"
#include "app/popup_look.h"
#include "game/quick_race_laps.h"
#include "game/quick_race_laps_choices.h"
#include "game/ui_sound.h"

namespace fm4::laps_dialog {
namespace {

using namespace fm4::panel;
namespace look = fm4::popup_look;
namespace laps = fm4::quick_race_laps;

rex::ui::WindowedAppContext* g_context = nullptr;
std::atomic<bool> g_showing{false};

// The column in the game's 720-tall frame (the game's pop-up column, as its SETUP MANAGER's).
constexpr float kColumnLeft = 305.0f, kColumnRight = 975.0f;
constexpr int kLapsRow = 0, kGridRow = 1;

class LapsDialog final : public rex::ui::ImGuiDialog {
 public:
  LapsDialog(rex::ui::ImGuiDrawer* drawer, int own, int current, int grid, bool laps_fixed, int grid_setting,
             bool unlimited)
      : ImGuiDialog(drawer),
        own_(own),
        grid_setting_(grid_setting),
        unlimited_(unlimited && !laps_fixed),
        choices_(laps_fixed ? std::vector<int>{1} : laps::Choices(own, unlimited_)),
        rows_(grid >= 0 ? 2 : 1),
        first_row_(laps_fixed && grid >= 0 ? kGridRow : kLapsRow),
        laps_fixed_(laps_fixed),
        art_(drawer) {
    host_input::BlockGuest();
    index_ = laps::IndexOf(choices_, current);
    grid_ = grid >= 0 ? laps::GridIndexOf(grid) : 0;
    row_ = first_row_;
  }

 protected:
  void OnClose() override {
    art_.Release();
    host_input::UnblockGuest();
    laps::DialogClosed();
    g_showing = false;
  }

  void OnDraw(ImGuiIO& io) override {
    using namespace rex::input;
    const double now = ImGui::GetTime();
    pad_.Update(now);
    // The arrows, R, Enter and Esc as such only without the keyboard's pad (with it, the D-pad's, Y's, A's and B's keys
    // reach the pad by the bindings).
    const bool keys = !first_frame_ && FixedKeys();
    int dx = 0, dy = 0;
    PadDirection(pad_.state(), &dx, &dy);
    if (keys && ImGui::IsKeyDown(ImGuiKey_LeftArrow)) dx = -1;
    if (keys && ImGui::IsKeyDown(ImGuiKey_RightArrow)) dx = 1;
    if (keys && ImGui::IsKeyDown(ImGuiKey_UpArrow)) dy = -1;
    if (keys && ImGui::IsKeyDown(ImGuiKey_DownArrow)) dy = 1;
    // FM4's list sounds between the rows: a move, or the end sound at the first / last row.
    // A point-to-point track's LAPS (greyed) is not one of them.
    for (const int direction : {-1, 1}) {
      Repeat& repeat = direction < 0 ? repeat_up_ : repeat_down_;
      if (!repeat.Update(pad_.armed() && dy == direction, now)) continue;
      const int to = laps::StepRow(row_, direction, first_row_, rows_ - 1);
      ui_sound::Focus(to != row_);
      row_ = to;
    }
    // FM4's spinner sounds: a step, or its end sound at an end, every press and repeat.
    if (const int size = held_left_.Update(pad_.armed() && dx < 0, now)) Change(-1, size);
    if (const int size = held_right_.Update(pad_.armed() && dx > 0, now)) Change(1, size);
    // Y DEFAULTS: on the press (the pad's Y; R, the menus' default Y key, also when the keyboard is not the pad).
    const bool y_down = pad_.Held(X_INPUT_GAMEPAD_Y) || (keys && ImGui::IsKeyDown(ImGuiKey_R));
    if (pad_.armed() && y_down && !y_was_down_) Defaults();
    y_was_down_ = y_down;
    const bool keep = pad_.Pressed(X_INPUT_GAMEPAD_A) ||
                      (keys && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                                ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)));
    const bool back = pad_.Pressed(X_INPUT_GAMEPAD_B) || (keys && ImGui::IsKeyPressed(ImGuiKey_Escape, false));
    if (back) {
      REXLOG_INFO("[quick race laps] dialog: back");
      ui_sound::Back();
      Close();
      return;
    }
    if (keep) {
      ui_sound::Accept();
      const int count = choices_[size_t(index_)];
      const int grid = rows_ > 1 ? laps::kGridChoices[grid_] : -1;
      laps::Keep(count, grid);
      REXLOG_INFO("[quick race laps] dialog: {} laps, {} cars ({} opponents) kept", LapsName(count), grid,
                  grid > 0 ? laps::Opponents(grid) : -1);
      Close();
      return;
    }
    Render(io.DisplaySize);
    first_frame_ = false;
  }

 private:
  // LAPS at its DEFAULT (left alone when fixed), GRID at GRID SIZE's field; FM4's RESET TO DEFAULT sound on every
  // press, as its OPTIONS pages, whether or not a row changed. The focus stays where it is.
  void Defaults() {
    const laps::RowValues d = laps::Defaults(choices_, own_, index_, laps_fixed_, grid_setting_, unlimited_);
    index_ = d.laps;
    grid_ = d.grid;
    ui_sound::Reset();
    if (rows_ > 1) {
      REXLOG_INFO("[quick race laps] dialog: defaults ({} laps, {} opponents: GRID SIZE's)",
                  LapsName(choices_[size_t(index_)]), laps::Opponents(laps::kGridChoices[grid_]));
    } else {
      REXLOG_INFO("[quick race laps] dialog: defaults ({} laps)", LapsName(choices_[size_t(index_)]));
    }
  }

  // A count as the log writes it.
  static std::string LapsName(int count) {
    return count == laps::kUnlimited ? std::string("unlimited") : std::to_string(count);
  }

  // The focused row's value stepped `direction` by `size` (LAPS; GRID always by one).
  void Change(int direction, int size) {
    if (row_ == kGridRow) {
      const int was = grid_;
      grid_ = std::clamp(grid_ + direction, 0, laps::kGridCount - 1);
      ui_sound::Change(grid_ != was);
      return;
    }
    const int was = index_;
    index_ = laps::StepBy(choices_, index_, direction, size);
    ui_sound::Change(index_ != was);
  }

  void Render(const ImVec2& display) {
    const look::Frame f = look::Frame::Of(display);
    art_.BeginFrame(f.s);
    BeginScreen("##fm4_laps_dialog", display, first_frame_);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    look::Dim(draw, display);
    const float title = std::round(360.0f - look::ListHeight(rows_) * 0.5f);
    art_.Text(draw, look::Face::kTitle, "RACE SETTINGS", f.X(kColumnLeft + look::kTitleIn), f.Y(title), look::kWhite);
    const float rule = title + look::kTitleToRule;
    look::TitleRule(draw, f, kColumnLeft, kColumnRight, rule);

    // The rows: the name, then the note, the value and (the focused row) the arrows at the bar's end.
    const float top = rule + look::kRuleToRows;
    const float bar_right = kColumnRight - look::kRowBarInset;
    const float value_right = f.X(bar_right - look::kArrowsBox - 16.0f);
    for (int i = 0; i < rows_; ++i) {
      const float row = top + look::kRowPitch * float(i);
      const bool lit = i == row_;
      // A row that cannot be chosen (a point-to-point track's LAPS) in the look's darker note grey.
      const bool fixed = i < first_row_;
      const ImU32 text = lit ? look::kWhite : fixed ? look::kNoteGrey : look::kRowGrey;
      const float cap_top = f.Y(row + look::kRowCapDown);
      std::string value;
      const char* note = nullptr;
      bool more_left = false, more_right = false;
      if (i == kLapsRow) {
        const int count = choices_[size_t(index_)];
        // Hot Lap's UNLIMITED: the 360's endless session, its DEFAULT.
        value = unlimited_ && count == laps::kUnlimited ? std::string("UNLIMITED") : std::to_string(count);
        if (count == laps::DefaultLaps(own_, unlimited_) && !fixed) note = "DEFAULT";
        more_left = index_ > 0;
        more_right = index_ < int(choices_.size()) - 1;
      } else {
        // NUMBER OF OPPONENTS (the follow-up): the field less the player's car, 1 to 15 (MAX, 16 cars);
        // DEFAULT beside 11, the Xbox 360's 12-car field.
        const int cars = laps::kGridChoices[grid_];
        value = std::to_string(laps::Opponents(cars));
        if (cars == laps::kGridDefaultCars) note = "DEFAULT";
        if (grid_ == laps::kGridCount - 1) note = "MAX";
        more_left = grid_ > 0;
        more_right = grid_ < laps::kGridCount - 1;
      }
      if (lit) {
        look::RowBar(draw, f, kColumnLeft, bar_right, row);
        look::Arrows(draw, f, bar_right, row, more_left, more_right);
      }
      art_.Text(draw, look::Face::kRow, i == kLapsRow ? "LAPS" : "NUMBER OF OPPONENTS", f.X(kColumnLeft + look::kRowTextIn),
                cap_top, text);
      const float width = art_.Text(draw, look::Face::kRow, value, value_right, cap_top, text, 1.0f);
      if (note) {
        art_.Text(draw, look::Face::kNote, note, value_right - width - 14.0f * f.s, f.Y(row + look::kNoteCapDown),
                  lit ? look::kNoteLit : look::kNoteGrey, 1.0f);
      }
    }
    const float bottom = top + look::kRowPitch * float(rows_);
    look::ListLine(draw, f, kColumnRight, top, bottom);

    // The light rule and the button bar.
    const float thin = bottom + look::kRowsToThin;
    look::ThinRule(draw, f, kColumnLeft, kColumnRight, thin);
    static constexpr look::Art::Prompt kPrompts[] = {{Pad::kA, "SELECT"}, {Pad::kB, "CANCEL"}, {Pad::kY, "DEFAULTS"}};
    art_.Prompts(draw, kPrompts, 3, f.X(kColumnRight - 1.0f), f.Y(thin + look::kThinToBall),
                 f.Y(thin + look::kThinToLabel));
    art_.Capture(draw, display);
    ImGui::End();
  }

  int own_ = 0;
  int grid_setting_ = 12;  // ENHANCEMENTS > GRID SIZE's field (Y)
  bool unlimited_ = false;  // Hot Lap: UNLIMITED first in LAPS and its DEFAULT
  std::vector<int> choices_;
  int index_ = 0;  // LAPS: in choices_
  int grid_ = 0;   // GRID: in laps::kGridChoices
  int rows_ = 1;
  int first_row_ = kLapsRow;  // the first row that can be chosen
  bool laps_fixed_ = false;   // a point-to-point track: LAPS 1, greyed
  int row_ = kLapsRow;        // the focused row
  bool y_was_down_ = false;   // Y (or R) held last frame
  PadReader pad_;
  Repeat repeat_up_, repeat_down_;
  laps::HeldSteps held_left_, held_right_;
  bool first_frame_ = true;
  look::Art art_;
};

}  // namespace

void Initialize(rex::ui::WindowedAppContext* context) { g_context = context; }

void Open(int own, int current, int grid, bool laps_fixed, int grid_setting, bool unlimited) {
  if (!g_context || g_showing.exchange(true)) {
    if (!g_showing) laps::DialogClosed();
    return;
  }
  pad_glyphs::PictureOf(pad_glyphs::Button::kA);
  pad_glyphs::PictureOf(pad_glyphs::Button::kB);
  pad_glyphs::PictureOf(pad_glyphs::Button::kY);
  const bool queued = g_context->CallInUIThread([own, current, grid, laps_fixed, grid_setting, unlimited] {
    auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
    if (!drawer) {
      g_showing = false;
      laps::DialogClosed();
      return;
    }
    // Deletes itself when closed.
    new LapsDialog(drawer, own, current, grid, laps_fixed, grid_setting, unlimited);
    REXLOG_INFO("[quick race laps] dialog open");
  });
  if (!queued) {
    g_showing = false;
    laps::DialogClosed();
  }
}

}  // namespace fm4::laps_dialog
