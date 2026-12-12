// The one-off re-rate's percentage in the storage screen's spinner ring; see rerate_percent.h.
// Drawn as GAMEPLAY's credit line is (app\gameplay_credit.cpp): FM4's own face through popup_look, in a window of its
// own that takes no input, kept for F12's screenshots.
#include "app/rerate_percent.h"

#include <atomic>
#include <cstdio>

#include <imgui.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/windowed_app_context.h>

#include "app/game_font.h"
#include "app/guide.h"
#include "app/popup_look.h"
#include "app/rerate_percent_layout.h"
#include "exec/wide_art.h"
#include "game/rerate.h"

REXCVAR_DECLARE(bool, present_letterbox);  // the SDK presenter's

namespace fm4::rerate_percent {
namespace {

namespace look = fm4::popup_look;

rex::ui::WindowedAppContext* g_context = nullptr;
std::atomic<bool> g_showing{false};  // the dialog exists

// The ring's light grey (190 on the ring's 160 segments).
constexpr ImU32 kGrey = IM_COL32(190, 190, 190, 255);

class Percentage final : public rex::ui::ImGuiDialog {
 public:
  explicit Percentage(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer), art_(drawer) {}

 protected:
  void OnClose() override {
    art_.Release();
    g_showing = false;
  }

  void OnDraw(ImGuiIO& io) override {
    const fm4::rerate::Progress progress = fm4::rerate::GetProgress();
    if (!progress.active) {
      REXLOG_INFO("[ratings] percentage gone with the storage screen (last shown {}%)", last_);
      Close();
      return;
    }
    renderer::exec::SpinnerAnchor ring;
    if (!renderer::exec::LastSpinnerAnchor(&ring)) return;  // the frame shows no ring (yet)
    const ImVec2 display = io.DisplaySize;
    const Place place = PlaceOf(ring.x0, ring.y0, ring.x1, ring.y1, ring.frame_aspect, display.x, display.y,
                                REXCVAR_GET(present_letterbox));
    const float behind = fm4::guide::BehindVisibility();
    if (!place.ok || behind <= 0.0f) return;
    const int percent = Percent(progress.fraction);
    char text[8];
    std::snprintf(text, sizeof(text), "%d%%", percent);
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(display);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##fm4_rerate_percent", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar(2);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    art_.BeginFrame(1.0f);
    const ImU32 grey = (kGrey & 0x00FFFFFFu) | (ImU32(float(kGrey >> IM_COL32_A_SHIFT) * behind + 0.5f)
                                                << IM_COL32_A_SHIFT);
    // A little heavier than the face's own ink (0.5 px more ink on every side at
    // 15.5 px capitals): the text four times, moved that much left, right, up and down.
    const float d = 0.5f * place.cap / 15.5f;
    const float offsets[4][2] = {{-d, 0.0f}, {d, 0.0f}, {0.0f, -d}, {0.0f, d}};
    for (const auto& o : offsets) {
      art_.TextAt(draw, fm4::game_font::Face::kB, place.cap, text, place.centre_x + o[0], place.cap_top + o[1], grey,
                  0.5f);
    }
    art_.Capture(draw, display);
    ImGui::End();
    if (!logged_) {
      logged_ = true;
      REXLOG_INFO("[ratings] percentage shown in the ring: centred at x {:.1f}, capitals {:.1f} px from y {:.1f} "
                  "(the ring {:.4f}-{:.4f} x {:.4f}-{:.4f} of a {:.3f}:1 frame; window {:.0f}x{:.0f})",
                  place.centre_x, place.cap, place.cap_top, ring.x0, ring.x1, ring.y0, ring.y1, ring.frame_aspect,
                  display.x, display.y);
    }
    last_ = percent;
  }

 private:
  look::Art art_;
  bool logged_ = false;
  int last_ = 0;
};

}  // namespace

void Initialize(rex::ui::WindowedAppContext* context) { g_context = context; }

void Show() {
  if (!g_context || g_showing.exchange(true)) return;
  const bool queued = g_context->CallInUIThread([] {
    auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
    if (!drawer) {
      g_showing = false;
      return;
    }
    new Percentage(drawer);  // deletes itself when closed
  });
  if (!queued) g_showing = false;
}

}  // namespace fm4::rerate_percent
