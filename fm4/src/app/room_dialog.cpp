// The paint room's ROOM list; see room_dialog.h.
//
// The look is FM4's own pop-up (app\popup_look.h): the window dimmed as the game's
// game's pop-ups dim it, a column 560 wide (x 360-920 of the game's 1280x720 frame, centred in
// the window: narrower than the game's 670, so more of the car shows), the title ROOM, its rule,
// the rooms in rows 35 apart - the focused one the game's red-edged bar with white text, the
// others grey - THE SPOTLIGHT marked XBOX 360 (the original room), the line beside the list, the
// light rule and A SELECT, B CANCEL with the controller style's button pictures (pad_glyphs). The
// list is centred on the screen (the player kept that place over one above the paint screen's
// tabs). Up / down (D-pad, left stick, the arrow keys) move the cursor; the room follows once the
// cursor has rested kPreviewRest on a row, so scrolling past rooms does not load each. A (Enter)
// keeps the room, B (Escape) goes back to the room shown before the list opened; each sounds as
// FM4's own lists do (game\ui_sound.h). The game's pad is blocked while the list shows; what is
// still held when it closes stays hidden from the game until released (host_input).
#include "app/room_dialog.h"

#include <atomic>
#include <cmath>
#include <string>
#include <vector>

#include <imgui.h>

#include <rex/cvar.h>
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
#include "app/user_settings.h"
#include "game/paint_room.h"
#include "game/ui_sound.h"

namespace fm4::room_dialog {
namespace {

using namespace fm4::panel;
namespace look = fm4::popup_look;

rex::ui::WindowedAppContext* g_context = nullptr;
std::atomic<bool> g_showing{false};

// The column in the game's 720-tall frame (see the header comment).
constexpr float kColumnLeft = 360.0f, kColumnRight = 920.0f;
constexpr double kPreviewRest = 0.25;  // s on a row before its room loads

class RoomList final : public rex::ui::ImGuiDialog {
 public:
  RoomList(rex::ui::ImGuiDrawer* drawer, int kept)
      : ImGuiDialog(drawer), rooms_(fm4::paint_room::Offered()), art_(drawer) {
    host_input::BlockGuest();
    for (size_t i = 0; i < rooms_.size(); ++i) {
      if (rooms_[i].room == kept) cursor_ = int(i);
    }
    shown_ = kept;
  }

 protected:
  void OnClose() override {
    art_.Release();
    host_input::UnblockGuest();
    fm4::paint_room::ListClosed();
    g_showing = false;
  }

  void OnDraw(ImGuiIO& io) override {
    using namespace rex::input;
    const double now = ImGui::GetTime();
    pad_.Update(now);
    // The arrows, Enter and Esc as such only without the keyboard's pad (with it, the D-pad's, A's and B's keys reach
    // the pad by the bindings).
    const bool keys = !first_frame_ && FixedKeys();
    if (rooms_.empty()) {
      Close();
      return;
    }
    int dx = 0, dy = 0;
    PadDirection(pad_.state(), &dx, &dy);
    if (keys && ImGui::IsKeyDown(ImGuiKey_UpArrow)) dy = -1;
    if (keys && ImGui::IsKeyDown(ImGuiKey_DownArrow)) dy = 1;
    const bool up = repeat_up_.Update(pad_.armed() && dy < 0, now);
    const bool down = repeat_down_.Update(pad_.armed() && dy > 0, now);
    const int last = int(rooms_.size()) - 1;
    // FM4's list sounds: a move, or the end sound at the first / last room, every press and repeat.
    if (up) {
      ui_sound::Focus(cursor_ > 0);
      if (cursor_ > 0) {
        --cursor_;
        moved_at_ = now;
      }
    }
    if (down) {
      ui_sound::Focus(cursor_ < last);
      if (cursor_ < last) {
        ++cursor_;
        moved_at_ = now;
      }
    }
    const int room = rooms_[size_t(cursor_)].room;
    const bool keep = pad_.Pressed(X_INPUT_GAMEPAD_A) ||
                      (keys && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                                ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)));
    const bool back = pad_.Pressed(X_INPUT_GAMEPAD_B) || (keys && ImGui::IsKeyPressed(ImGuiKey_Escape, false));
    if (back) {
      REXLOG_INFO("[paint room] list: back");
      ui_sound::Back();
      fm4::paint_room::Cancel();
      Close();
      return;
    }
    if (keep) {
      ui_sound::Accept();
      fm4::paint_room::Keep(room);
      rex::cvar::SetFlagByName("fm4_paint_room", std::to_string(room));
      static constexpr const char* kKeys[] = {"fm4_paint_room"};
      fm4::settings::SaveKeys(kKeys);
      REXLOG_INFO("[paint room] list: {} kept", rooms_[size_t(cursor_)].label);
      Close();
      return;
    }
    if (room != shown_ && now - moved_at_ >= kPreviewRest) {
      shown_ = room;
      fm4::paint_room::Preview(room);
    }
    Render(io.DisplaySize);
    first_frame_ = false;
  }

 private:
  void Render(const ImVec2& display) {
    const look::Frame f = look::Frame::Of(display);
    art_.BeginFrame(f.s);
    BeginScreen("##fm4_room_list", display, first_frame_);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    look::Dim(draw, display);
    const int rows = int(rooms_.size());
    const float title = std::round(360.0f - look::ListHeight(rows) * 0.5f);
    art_.Text(draw, look::Face::kTitle, "ROOM", f.X(kColumnLeft + look::kTitleIn), f.Y(title), look::kWhite);
    const float rule = title + look::kTitleToRule;
    look::TitleRule(draw, f, kColumnLeft, kColumnRight, rule);
    const float top = rule + look::kRuleToRows;
    const float bar_right = kColumnRight - look::kRowBarInset;
    for (int i = 0; i < rows; ++i) {
      const float row = top + look::kRowPitch * float(i);
      const bool lit = i == cursor_;
      if (lit) look::RowBar(draw, f, kColumnLeft, bar_right, row);
      art_.Text(draw, look::Face::kRow, rooms_[size_t(i)].label, f.X(kColumnLeft + look::kRowTextIn),
                f.Y(row + look::kRowCapDown), lit ? look::kWhite : look::kRowGrey);
      if (rooms_[size_t(i)].room == 0) {
        art_.Text(draw, look::Face::kNote, "XBOX 360", f.X(bar_right - look::kNoteIn), f.Y(row + look::kNoteCapDown),
                  lit ? look::kNoteLit : look::kNoteGrey, 1.0f);
      }
    }
    const float bottom = top + look::kRowPitch * float(rows);
    look::ListLine(draw, f, kColumnRight, top, bottom);
    // The light rule and the button bar.
    const float thin = bottom + look::kRowsToThin;
    look::ThinRule(draw, f, kColumnLeft, kColumnRight, thin);
    static constexpr look::Art::Prompt kPrompts[] = {{Pad::kA, "SELECT"}, {Pad::kB, "CANCEL"}};
    art_.Prompts(draw, kPrompts, 2, f.X(kColumnRight - 1.0f), f.Y(thin + look::kThinToBall),
                 f.Y(thin + look::kThinToLabel));
    art_.Capture(draw, display);
    ImGui::End();
  }

  std::vector<fm4::paint_room::Entry> rooms_;
  int cursor_ = 0;
  int shown_ = 0;  // the room shown behind the list now
  double moved_at_ = -1.0;
  PadReader pad_;
  Repeat repeat_up_, repeat_down_;
  bool first_frame_ = true;
  look::Art art_;
};

}  // namespace

void Initialize(rex::ui::WindowedAppContext* context) { g_context = context; }

void Open(int kept) {
  if (!g_context || g_showing.exchange(true)) {
    if (!g_showing) fm4::paint_room::ListClosed();
    return;
  }
  pad_glyphs::PictureOf(pad_glyphs::Button::kA);
  pad_glyphs::PictureOf(pad_glyphs::Button::kB);
  const bool queued = g_context->CallInUIThread([kept] {
    auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
    if (!drawer) {
      g_showing = false;
      fm4::paint_room::ListClosed();
      return;
    }
    new RoomList(drawer, kept);  // deletes itself when closed
    REXLOG_INFO("[paint room] list open");
  });
  if (!queued) {
    g_showing = false;
    fm4::paint_room::ListClosed();
  }
}

}  // namespace fm4::room_dialog
