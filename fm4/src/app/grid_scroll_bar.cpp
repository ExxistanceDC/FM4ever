// The pre-race STARTING GRID's scroll marker (the follow-up); see grid_scroll_bar.h. Drawn as the mode
// select's OPTIONS prompt is (app\options_prompt.cpp): an ImGui window of its own over the game that takes no input,
// opened while the guest asks for it and closed once it has not for a moment.
#include "app/grid_scroll_bar.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>

#include <imgui.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/windowed_app_context.h>

#include "app/grid_scroll_bar_layout.h"
#include "app/guide.h"
#include "app/popup_look.h"
#include "game/aspect.h"
#include "game/grid_size_rules.h"

REXCVAR_DECLARE(bool, present_letterbox);  // the SDK presenter's

namespace fm4::grid_scroll_bar {
namespace {

namespace look = fm4::popup_look;

rex::ui::WindowedAppContext* g_context = nullptr;
std::atomic<bool> g_showing{false};

// The marker the guest asked for last, and when (game thread -> UI thread).
std::mutex g_mutex;
Rect g_rect, g_track;
bool g_wanted = false;
long long g_asked_ms = 0;

long long NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// Shown while asked for within this long (the screen's input runs every frame it has the controller); the window
// closes after kCloseMs without.
constexpr long long kStaleMs = 150, kCloseMs = 1000;

class Marker final : public rex::ui::ImGuiDialog {
 public:
  explicit Marker(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer), art_(drawer) {}

 protected:
  void OnClose() override {
    art_.Release();
    g_showing = false;
  }

  void OnDraw(ImGuiIO& io) override {
    const long long now = NowMs();
    Rect r, t;
    bool show = false, gone = false;
    {
      std::lock_guard lock(g_mutex);
      r = g_rect;
      t = g_track;
      const long long age = now - g_asked_ms;
      show = g_wanted && age <= kStaleMs;
      gone = !g_wanted || age > kCloseMs;
    }
    if (gone) {
      Close();
      return;
    }
    const ImVec2 display = io.DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(display);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##fm4_grid_scroll_bar", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar(2);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    // Under the in-game guide it fades out with the game behind.
    const float behind = fm4::guide::BehindVisibility();
    const int first_vertex = draw->VtxBuffer.Size;
    if (show && behind > 0.0f) {
      const float factor = fm4::aspect::Factor();
      const bool letterbox = REXCVAR_GET(present_letterbox);
      // Whole pixels, at least one wide (the game's 5 units at 720 lines are 5 pixels, its line 1).
      auto fill = [&](const Rect& guest, const unsigned (&colour)[3]) {
        const Rect w = ToWindow(guest, display.x, display.y, factor, letterbox);
        const float x1 = std::round(w.x1), x0 = std::min(x1 - 1.0f, std::round(w.x0));
        const float y0 = std::round(w.y0), y1 = std::max(y0 + 1.0f, std::round(w.y1));
        draw->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), IM_COL32(colour[0], colour[1], colour[2], 255));
        return Rect{x0, y0, x1, y1};
      };
      // The line first, the marker over it (the pause scene's POINTER is in front of its BODY), both right-aligned
      // so the marker's right column covers the line as the game's does.
      fill(t, fm4::grid_size::kTrackColour);
      const Rect m = fill(r, fm4::grid_size::kMarkerColour);
      const float x0 = m.x0, x1 = m.x1, y0 = m.y0, y1 = m.y1;
      if (!logged_) {
        logged_ = true;
        REXLOG_INFO("[starting grid] scroll marker shown: x {:.0f}-{:.0f}, y {:.0f}-{:.0f} of {:.0f}x{:.0f} "
                    "(the game's frame x {:.1f}-{:.1f}, y {:.1f}-{:.1f})",
                    x0, x1, y0, y1, display.x, display.y, r.x0, r.x1, r.y0, r.y1);
      }
    }
    fm4::guide::FadeBehind(draw, first_vertex);
    if (behind > 0.0f) art_.Capture(draw, display);
    ImGui::End();
  }

 private:
  look::Art art_;  // for F12's copy (Capture)
  bool logged_ = false;
};

}  // namespace

void Initialize(rex::ui::WindowedAppContext* context) { g_context = context; }

void Show(float x0, float y0, float x1, float y1, float track_x0, float track_y0, float track_x1, float track_y1) {
  {
    std::lock_guard lock(g_mutex);
    g_rect = {x0, y0, x1, y1};
    g_track = {track_x0, track_y0, track_x1, track_y1};
    g_wanted = true;
    g_asked_ms = NowMs();
  }
  if (!g_context || g_showing.exchange(true)) return;
  const bool queued = g_context->CallInUIThread([] {
    auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
    if (!drawer) {
      g_showing = false;
      return;
    }
    new Marker(drawer);  // deletes itself when closed
  });
  if (!queued) g_showing = false;
}

void Hide() {
  std::lock_guard lock(g_mutex);
  g_wanted = false;
}

}  // namespace fm4::grid_scroll_bar
