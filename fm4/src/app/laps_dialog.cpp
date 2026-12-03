// Quick Race and Hot Lap's RACE OPTIONS dialog; see laps_dialog.h.
//
// The look is FM4's own pop-up (app\popup_look.h, mocked up from the game's
// SETUP MANAGER): the window dimmed, the column x 305-975 of the game's 1280x720 frame centred in the window
// (an ultrawide window keeps it in the middle), the title RACE OPTIONS, its rule, one row LAPS - the focused
// row's red-edged bar holding LAPS, the count and the game's spinner arrows (the box at the bar's end; an arrow
// greys at an end: FM4's own lists do not wrap), DEFAULT beside the track's own count - the line beside the
// list, the light rule and A SELECT, B CANCEL with the controller style's button pictures (pad_glyphs).
// Left / right (D-pad, left stick, the arrow keys; held, they repeat) change the count. A (Enter) keeps it, B
// (Escape) leaves the count as it was. The game's pad is blocked while the dialog shows; what is still held when
// it closes stays hidden from the game until released (host_input).
#include "app/laps_dialog.h"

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

namespace fm4::laps_dialog {
namespace {

using namespace fm4::panel;
namespace look = fm4::popup_look;

rex::ui::WindowedAppContext* g_context = nullptr;
std::atomic<bool> g_showing{false};

// The column in the game's 720-tall frame (the game's pop-up column, as its SETUP MANAGER's).
constexpr float kColumnLeft = 305.0f, kColumnRight = 975.0f;
constexpr int kRows = 1;

class LapsDialog final : public rex::ui::ImGuiDialog {
 public:
  LapsDialog(rex::ui::ImGuiDrawer* drawer, int own, int current)
      : ImGuiDialog(drawer), own_(own), choices_(fm4::quick_race_laps::Choices(own)), art_(drawer) {
    host_input::BlockGuest();
    index_ = fm4::quick_race_laps::IndexOf(choices_, current);
  }

 protected:
  void OnClose() override {
    art_.Release();
    host_input::UnblockGuest();
    fm4::quick_race_laps::DialogClosed();
    g_showing = false;
  }

  void OnDraw(ImGuiIO& io) override {
    using namespace rex::input;
    const double now = ImGui::GetTime();
    pad_.Update(now);
    const bool keys = !first_frame_;
    int dx = 0, dy = 0;
    PadDirection(pad_.state(), &dx, &dy);
    if (keys && ImGui::IsKeyDown(ImGuiKey_LeftArrow)) dx = -1;
    if (keys && ImGui::IsKeyDown(ImGuiKey_RightArrow)) dx = 1;
    if (repeat_left_.Update(pad_.armed() && dx < 0, now)) {
      index_ = fm4::quick_race_laps::Step(choices_, index_, -1);
    }
    if (repeat_right_.Update(pad_.armed() && dx > 0, now)) {
      index_ = fm4::quick_race_laps::Step(choices_, index_, 1);
    }
    const bool keep = pad_.Pressed(X_INPUT_GAMEPAD_A) ||
                      (keys && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                                ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)));
    const bool back = pad_.Pressed(X_INPUT_GAMEPAD_B) || (keys && ImGui::IsKeyPressed(ImGuiKey_Escape, false));
    if (back) {
      REXLOG_INFO("[quick race laps] dialog: back");
      Close();
      return;
    }
    if (keep) {
      const int laps = choices_[size_t(index_)];
      fm4::quick_race_laps::Keep(laps);
      REXLOG_INFO("[quick race laps] dialog: {} laps kept", laps);
      Close();
      return;
    }
    Render(io.DisplaySize);
    first_frame_ = false;
  }

 private:
  void Render(const ImVec2& display) {
    const look::Frame f = look::Frame::Of(display);
    art_.BeginFrame(f.s);
    BeginScreen("##fm4_laps_dialog", display, first_frame_);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    look::Dim(draw, display);
    const float title = std::round(360.0f - look::ListHeight(kRows) * 0.5f);
    art_.Text(draw, look::Face::kTitle, "RACE OPTIONS", f.X(kColumnLeft + look::kTitleIn), f.Y(title), look::kWhite);
    const float rule = title + look::kTitleToRule;
    look::TitleRule(draw, f, kColumnLeft, kColumnRight, rule);

    // The row: LAPS, then DEFAULT beside the track's own count, the count and the arrows at the bar's end.
    const float row = rule + look::kRuleToRows;
    const float bar_right = kColumnRight - look::kRowBarInset;
    look::RowBar(draw, f, kColumnLeft, bar_right, row);
    const float cap_top = f.Y(row + look::kRowCapDown);
    art_.Text(draw, look::Face::kRow, "LAPS", f.X(kColumnLeft + look::kRowTextIn), cap_top, look::kWhite);
    const int last = int(choices_.size()) - 1;
    look::Arrows(draw, f, bar_right, row, index_ > 0, index_ < last);
    const int laps = choices_[size_t(index_)];
    const float value_right = f.X(bar_right - look::kArrowsBox - 16.0f);
    const float value = art_.Text(draw, look::Face::kRow, std::to_string(laps), value_right, cap_top, look::kWhite, 1.0f);
    if (laps == own_) {
      art_.Text(draw, look::Face::kNote, "DEFAULT", value_right - value - 14.0f * f.s, f.Y(row + look::kNoteCapDown),
                look::kNoteLit, 1.0f);
    }
    const float bottom = row + look::kRowPitch * float(kRows);
    look::ListLine(draw, f, kColumnRight, row, bottom);

    // The light rule and the button bar.
    const float thin = bottom + look::kRowsToThin;
    look::ThinRule(draw, f, kColumnLeft, kColumnRight, thin);
    static constexpr look::Art::Prompt kPrompts[] = {{Pad::kA, "SELECT"}, {Pad::kB, "CANCEL"}};
    art_.Prompts(draw, kPrompts, 2, f.X(kColumnRight - 1.0f), f.Y(thin + look::kThinToBall),
                 f.Y(thin + look::kThinToLabel));
    art_.Capture(draw, display);
    ImGui::End();
  }

  int own_ = 0;
  std::vector<int> choices_;
  int index_ = 0;
  PadReader pad_;
  Repeat repeat_left_, repeat_right_;
  bool first_frame_ = true;
  look::Art art_;
};

}  // namespace

void Initialize(rex::ui::WindowedAppContext* context) { g_context = context; }

void Open(int own, int current) {
  if (!g_context || g_showing.exchange(true)) {
    if (!g_showing) fm4::quick_race_laps::DialogClosed();
    return;
  }
  pad_glyphs::PictureOf(pad_glyphs::Button::kA);
  pad_glyphs::PictureOf(pad_glyphs::Button::kB);
  const bool queued = g_context->CallInUIThread([own, current] {
    auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
    if (!drawer) {
      g_showing = false;
      fm4::quick_race_laps::DialogClosed();
      return;
    }
    new LapsDialog(drawer, own, current);  // deletes itself when closed
    REXLOG_INFO("[quick race laps] dialog open");
  });
  if (!queued) {
    g_showing = false;
    fm4::quick_race_laps::DialogClosed();
  }
}

}  // namespace fm4::laps_dialog
