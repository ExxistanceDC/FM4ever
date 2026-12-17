// The benchmark's results page; see benchmark_results.h.
//
// The main view: four big figures -
// AVERAGE frame rate with its frame time, 1% LOW, WORST FRAME, and LOAD (the busier of GPU and CPU as
// a share of the frame's time: the measured frame, the run being uncapped) - the
// frame-time graph (lines at the run's limit and half of it, or at 60 and 120 fps without one), one
// line of the settings that matter with the frame rate and VSync it ran at, and under
// a limit how to measure without one. Y shows the details (percentiles, per-thread times, the start
// window, every setting, the previous run); everything is also in the results file. X (SAVE
// RESULTS) writes them with the PC's details to the screenshots folder.
#include "app/benchmark_results.h"
#include "app/dev_tools.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>  // PostMessageW: RequestQuit closes the window as its own close does
#else
#include <SDL3/SDL.h>  // the Linux build's close request
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

#include <fmt/format.h>
#include <imgui.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/window.h>
#include <rex/ui/windowed_app_context.h>

#include "app/benchmark_report.h"
#include "app/game_panel.h"
#include "app/game_ui_art.h"
#include "app/host_input.h"

FM4_DEV_CVAR_INT32(fm4_debug_benchmark_close, 0, "FM4",
                   "Test runs: the benchmark results page closes by itself this many seconds after "
                   "it opens (0 = only on A, B, Enter or Escape)");
FM4_DEV_CVAR_INT32(fm4_debug_benchmark_save, 0, "FM4",
                   "Test runs: the benchmark results page presses its SAVE RESULTS by itself this "
                   "many seconds after it opens (0 = only on X)");

FM4_DEV_CVAR_BOOL(fm4_debug_benchmark_no_cover, false, "FM4",
                  "Test runs: the benchmark walks through the menus without its LOADING screen, "
                  "to see what the game shows");

namespace fm4::benchmark_results {
namespace {

using namespace fm4::panel;

std::atomic<bool> g_showing{false};
rex::ui::WindowedAppContext* g_context = nullptr;

constexpr ImU32 kGraphLine = IM_COL32(236, 236, 236, 255);
constexpr ImU32 kGraphBudget = IM_COL32(206, 26, 32, 200);  // the frame's time at the game's rate
constexpr ImU32 kGraphHalf = IM_COL32(120, 120, 124, 200);  // twice that
constexpr ImU32 kBetter = IM_COL32(96, 200, 110, 255);

// The page is 15 pitches wide and about 9 tall; on a wider screen it keeps to the middle 16:9.
constexpr float kWidth = 15.0f, kHeight = 8.6f;
float PagePitch(const ImVec2& display) {
  const float width = std::min(display.x, display.y * 16.0f / 9.0f);
  return std::min(width * 0.95f / kWidth, display.y * 0.95f / kHeight);
}

// One line of text, drawn smaller when it would be wider than `room` (never past its box).
void TextFit(ImDrawList* draw, const Font& f, ImVec2 pos, ImU32 colour, std::string_view text,
             float room) {
  const float w = Measure(f, text).x;
  Text(draw, w > room && w > 0 ? Font{f.font, f.size * room / w} : f, pos, colour, text);
}

std::string Ms(double ms) { return ms > 0 ? fmt::format("{:.1f}", ms) : std::string("-"); }
std::string Fps(double fps) { return fps > 0 ? fmt::format("{:.1f}", fps) : std::string("-"); }

class Page final : public rex::ui::ImGuiDialog {
 public:
  Page(rex::ui::ImGuiDrawer* drawer, Results results)
      : ImGuiDialog(drawer), r_(std::move(results)) {
    host_input::BlockGuest();
  }

 protected:
  void OnClose() override {
    host_input::UnblockGuest();
    g_showing = false;
    REXLOG_INFO("[benchmark] results page closed");
  }

  void OnDraw(ImGuiIO& io) override {
    using namespace rex::input;
    const double now = ImGui::GetTime();
    if (first_frame_) opened_ = now;
    pad_.Update(now);
    const int32_t auto_close = REXCVAR_GET(fm4_debug_benchmark_close);
    // Enter and Esc as such only without the keyboard's pad (with it, A's and B's keys reach the pad by the
    // bindings); the Y and X letters, the page's own keys, while the menus' bindings leave them free.
    const bool keys = !first_frame_ && FixedKeys();
    if ((auto_close > 0 && now - opened_ > auto_close) || pad_.Pressed(X_INPUT_GAMEPAD_A) ||
        pad_.Pressed(X_INPUT_GAMEPAD_B) ||
        (keys && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                  ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) ||
                  ImGui::IsKeyPressed(ImGuiKey_Escape, false)))) {
      Close();
      return;
    }
    if (pad_.Pressed(X_INPUT_GAMEPAD_Y) || (!first_frame_ && OwnKeyPressed('Y', false))) {
      details_ = !details_;
    }
    // SAVE RESULTS: once; the confirmation names the file alone, never its folder.
    const int32_t auto_save = REXCVAR_GET(fm4_debug_benchmark_save);
    if (save_message_.empty() &&
        ((auto_save > 0 && now - opened_ > auto_save) || pad_.Pressed(X_INPUT_GAMEPAD_X) ||
         (!first_frame_ && OwnKeyPressed('X', false)))) {
      const std::string name = benchmark_report::Save(r_);
      save_message_ = name.empty() ? std::string("The results could not be saved.")
                                   : "Saved to your Screenshots folder: " + name;
    }
    const ImVec2 display = io.DisplaySize;
    const float p = PagePitch(display);
    fonts_.Update(p, now, first_frame_);
    Render(display, p);
    first_frame_ = false;
  }

 private:
  void Render(const ImVec2& display, float p) {
    const float pad = p * 0.5f, width = p * (kWidth - 1.0f);
    const ImVec2 a((display.x - p * kWidth) * 0.5f, (display.y - p * kHeight) * 0.5f);
    const ImVec2 b(a.x + p * kWidth, a.y + p * kHeight);
    BeginScreen("##fm4_benchmark_results", display, first_frame_);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    // Black behind it, not the game: the replay is paused under the page.
    draw->AddRectFilled(ImVec2(0.0f, 0.0f), display, IM_COL32(0, 0, 0, 255));
    DrawPanel(draw, a, b, p);
    const float x = a.x + pad;
    float y = DrawHeading(draw, "Benchmark results", r_.summary, x, a.y + pad, width, p);
    if (details_) {
      RenderDetails(draw, x, y, width, b.y - pad * 0.5f - p * 0.8f, p);
    } else {
      RenderMain(draw, x, y, width, p);
    }
    const float prompts_y = b.y - pad * 0.5f - p * 0.62f;
    const char* view = details_ ? "RESULTS" : "DETAILS";
    DrawPrompts(draw, x, prompts_y, width, p,
                {{Pad::kX, "SAVE RESULTS"}, {Pad::kY, view}, {Pad::kA, "CLOSE"}});
    if (!save_message_.empty()) {
      // Left of the prompts (as DrawPrompts measures them), on the bar's line.
      const Font label = FaceAt(kFaceLabel, p), body = FaceAt(kFaceBody, p);
      const float glyph = p * 0.36f;
      float prompts = 0.0f;
      for (const auto& [button, text] : {std::pair{Pad::kX, "SAVE RESULTS"}, std::pair{Pad::kY, view},
                                         std::pair{Pad::kA, "CLOSE"}}) {
        prompts += pad_glyphs::Width(button, glyph) + p * 0.12f + Measure(label, text).x + p * 0.45f;
      }
      const float centre_y = prompts_y + p * 0.36f;
      TextFit(draw, body, ImVec2(x, centre_y - body.size * 0.55f), kTitle, save_message_,
              std::max(p, width - prompts - p * 0.2f));
    }
    ImGui::End();
  }

  void RenderMain(ImDrawList* draw, float x, float y, float width, float p) {
    const Font big = FaceAt(kFaceBig, p), field = FaceAt(kFaceField, p);
    const Font label = FaceAt(kFaceLabel, p), body = FaceAt(kFaceBody, p);
    const float column = width / 4.0f, room = column - p * 0.25f;
    // A figure: its name, the number large with its unit, and up to two short notes under it (the
    // second in its own colour), each made smaller if it would not fit its column.
    auto figure = [&](int i, const char* name, const std::string& value, const char* unit,
                      const std::string& note, const std::string& note2 = {},
                      ImU32 note2_colour = kBody) {
      const float fx = x + column * float(i);
      TextFit(draw, label, ImVec2(fx, y), kBody, name, room);
      const float vy = y + label.size * 1.3f;
      const float unit_gap = p * 0.1f;
      const float wide = Measure(big, value).x + unit_gap + Measure(field, unit).x;
      const float k = wide > room ? room / wide : 1.0f;
      const Font v{big.font, big.size * k}, u{field.font, field.size * k};
      Text(draw, v, ImVec2(fx, vy + big.size * (1.0f - k)), kTitle, value);
      const ImVec2 extent = Measure(v, value);
      Text(draw, u, ImVec2(fx + extent.x + unit_gap * k, vy + big.size - u.size * 1.2f), kBody, unit);
      const float ny = vy + big.size * 1.1f;
      const std::string gap = note.empty() || note2.empty() ? "" : "   ";
      const float total = Measure(body, note + gap + note2).x;
      const Font n{body.font, total > room ? body.size * room / total : body.size};
      if (!note.empty()) Text(draw, n, ImVec2(fx, ny), kBody, note);
      if (!note2.empty()) {
        Text(draw, n, ImVec2(fx + Measure(n, note + gap).x, ny), note2_colour, note2);
      }
    };
    std::string change;
    ImU32 change_colour = kBody;
    if (r_.has_previous && r_.previous_frame_ms > 0 && r_.frame_ms_mean > 0) {
      // Faster (a shorter frame time) is better: shown as the gain in frames a second.
      double pct = 100.0 * (r_.previous_frame_ms / r_.frame_ms_mean - 1.0);
      if (std::abs(pct) < 0.05) pct = 0.0;  // no "-0.0 %"
      change = fmt::format("{:+.1f} %", pct);
      change_colour = pct >= 0.5 ? kBetter : (pct <= -0.5 ? kRed : kBody);
    }
    figure(0, "AVERAGE", Fps(r_.fps), "FPS", fmt::format("{} MS", Ms(r_.frame_ms_mean)), change,
           change_colour);
    figure(1, "1% LOW", Fps(r_.low1_fps), "FPS", fmt::format("{} MS", Ms(r_.low1_ms)),
           fmt::format("0.1% LOW {}", Fps(r_.low01_fps)));
    figure(2, "WORST FRAME", Ms(r_.max_ms), "MS", "");
    figure(3, "LOAD", fmt::format("{:.0f}", r_.load_pct), "%",
           fmt::format("{} BUSY OF {:.1f} MS", r_.load_by, r_.budget_ms));
    y += label.size * 1.3f + big.size * 1.1f + body.size * 1.4f + p * 0.15f;

    // The frame times, with the game's frame time (its rate) and twice that. (A little lower with
    // the maximum-performance line under it.)
    const float graph_h = r_.max_note.empty() ? p * 2.6f : p * 2.3f;
    const ImVec2 ga(x, y), gb(x + width, y + graph_h);
    draw->AddRectFilled(ga, gb, kFieldBg);
    draw->AddRect(ga, gb, kFieldEdge, 0.0f, 0, std::max(1.0f, p * 0.012f));
    const size_t n = r_.frame_ms.size();
    float top = std::max(float(r_.budget_ms) * 2.4f,
                         float(std::max(r_.graph_line_ms[0], r_.graph_line_ms[1])) * 1.15f);
    for (float ms : r_.frame_ms) top = std::max(top, std::min(ms * 1.1f, 150.0f));
    auto gy = [&](float ms) { return gb.y - (gb.y - ga.y) * std::min(ms, top) / top; };
    if (n > 1) {
      // One point per pixel column at most: the slowest frame of the column, so a hitch shows.
      const int columns = std::max(2, std::min(int(n), int(width)));
      std::vector<ImVec2> points;
      points.reserve(size_t(columns));
      for (int c = 0; c < columns; ++c) {
        const size_t i0 = size_t(double(c) * double(n) / columns);
        const size_t i1 = std::max(i0 + 1, size_t(double(c + 1) * double(n) / columns));
        float worst = 0.0f;
        for (size_t i = i0; i < std::min(i1, n); ++i) worst = std::max(worst, r_.frame_ms[i]);
        points.push_back(ImVec2(ga.x + width * float(c) / float(columns - 1), gy(worst)));
      }
      draw->PushClipRect(ga, gb, true);
      draw->AddPolyline(points.data(), int(points.size()), kGraphLine, 0, std::max(1.0f, p * 0.018f));
      draw->PopClipRect();
    }
    const float line = std::max(1.0f, p * 0.012f);
    // The reference lines: the frame time at the run's limit and twice it (a replay at 30: 30 and
    // 15; FRAME RATE 60: 60 and 30), or without a limit 60 and 120 fps.
    auto line_name = [](double ms) {
      return ms > 0 ? fmt::format("{:.1f} MS ({:.0f} FPS)", ms, 1000.0 / ms) : std::string();
    };
    const std::string first_name = line_name(r_.graph_line_ms[0]);
    const std::string second_name = line_name(r_.graph_line_ms[1]);
    for (const auto& [ms, colour, name] :
         {std::tuple{float(r_.graph_line_ms[0]), kGraphBudget, first_name.c_str()},
          std::tuple{float(r_.graph_line_ms[1]), kGraphHalf, second_name.c_str()}}) {
      if (ms <= 0.0f || ms > top) continue;
      draw->AddLine(ImVec2(ga.x, gy(ms)), ImVec2(gb.x, gy(ms)), colour, line);
      // The line's name at its right end, on a dark backing, readable over the frame times.
      const ImVec2 extent = Measure(label, name);
      const float w = std::min(extent.x, width * 0.45f);
      const ImVec2 la(gb.x - w - p * 0.16f, gy(ms) - extent.y - p * 0.05f);
      draw->AddRectFilled(la, ImVec2(gb.x - p * 0.04f, gy(ms) - line), IM_COL32(6, 6, 7, 200));
      TextFit(draw, label, ImVec2(la.x + p * 0.06f, la.y + p * 0.02f), kBody, name, width * 0.45f);
    }
    y = gb.y + p * 0.2f;
    TextFit(draw, body, ImVec2(x, y), kBody, r_.settings_line, width);
    // Under a limit: how to measure the most this PC can do.
    if (!r_.max_note.empty()) {
      TextFit(draw, body, ImVec2(x, y + body.size * 1.3f), kTitle, r_.max_note, width);
    }
  }

  void RenderDetails(ImDrawList* draw, float x, float y, float width, float bottom, float p) {
    const Font label = FaceAt(kFaceLabel, p);
    const float left_w = width * 0.58f, right_x = x + left_w + p * 0.4f;
    const float right_w = width - left_w - p * 0.4f;
    const float head = label.size * 1.2f + p * 0.08f;
    // The body text's size: as large as fits above the button bar (wrapping changes with the size,
    // so it is measured again at each step down).
    Font body = FaceAt(kFaceBody, p);
    for (int step = 0; step < 12; ++step) {
      float left = head, right = head + body.size * 1.18f * float(r_.settings.size());
      for (const std::string& text : r_.details) left += Measure(body, text, left_w).y + p * 0.06f;
      if (std::max(left, right) <= bottom - y) break;
      body.size *= 0.92f;
    }
    auto heading = [&](float hx, float& hy, const char* name, float hw) {
      TextFit(draw, label, ImVec2(hx, hy), kTitle, name, hw);
      hy += label.size * 1.2f;
      draw->AddRectFilled(ImVec2(hx, hy), ImVec2(hx + hw, hy + std::max(1.0f, p * 0.012f)), kRule);
      hy += p * 0.08f;
    };
    float ly = y;
    heading(x, ly, "DETAILS", left_w);
    for (const std::string& text : r_.details) {
      Text(draw, body, ImVec2(x, ly), kBody, text, left_w);
      ly += Measure(body, text, left_w).y + p * 0.06f;
    }
    float ry = y;
    heading(right_x, ry, "SETTINGS", right_w);
    const float value_x = right_x + right_w * 0.58f;
    for (const auto& [name, value] : r_.settings) {
      TextFit(draw, body, ImVec2(right_x, ry), kBody, name, value_x - right_x - p * 0.1f);
      TextFit(draw, body, ImVec2(value_x, ry), kTitle, value, right_x + right_w - value_x);
      ry += body.size * 1.18f;
    }
  }
  Results r_;
  PadReader pad_;
  FontFollower fonts_;
  bool first_frame_ = true;
  bool details_ = false;
  std::string save_message_;  // SAVE RESULTS' confirmation (or that it failed), once pressed
  double opened_ = 0.0;
};

std::atomic<bool> g_cover_wanted{false};
std::atomic<bool> g_cover_open{false};
std::mutex g_cover_mutex;
std::string g_cover_text;  // the line under the spinner

// FM4's loading screen as the game draws it when it goes back to the menus
// (CUnloading, scene 0xEC 6_C_INI_UNLOADING, 3440x1440): in a 1280x720 frame
// (16:9, centred, black around it) the picture UI4/Logos/Forza/
// FM_Loading_Logo.xds at its own 800x500 in the middle, the spinner UI4/Common/
// LOADING_SPINNER_RGB.xds at its own 50x50 centred 509 px down, and the line of
// text (Main.str "LOADING MENUS. PLEASE WAIT...", grey, small) centred 653 px
// down. The pictures are the game's, read from Textures.zip at run time; the
// text is drawn in Arial (the game's own font is a vector format of its own).
struct CoverArt {
  bool loaded = false, ok = false;
  game_ui_art::Image logo, spinner;
};
CoverArt& Art() {
  static CoverArt art;
  std::lock_guard lock(g_cover_mutex);
  if (!art.loaded) {
    art.loaded = true;
    art.ok = game_ui_art::LoadUiTexture("UI4/Logos/Forza/FM_Loading_Logo.xds", &art.logo) &&
             game_ui_art::LoadUiTexture("UI4/Common/LOADING_SPINNER_RGB.xds", &art.spinner);
  }
  return art;
}

class Cover final : public rex::ui::ImGuiDialog {
 public:
  explicit Cover(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer) {}

 protected:
  void OnClose() override {
    logo_.reset();
    spinner_.reset();
    g_cover_open = false;
    REXLOG_INFO("[benchmark] cover hidden");
    if (g_cover_wanted) ShowCover({});  // asked for again as it faded
  }

  void OnDraw(ImGuiIO& io) override {
    const double now = ImGui::GetTime();
    if (first_frame_) {
      start_ = now;
      const CoverArt& art = Art();
      if (art.ok) {
        logo_ = imgui_drawer()->CreateTexture(art.logo.width, art.logo.height, art.logo.rgba.data());
        spinner_ = imgui_drawer()->CreateTexture(art.spinner.width, art.spinner.height,
                                                 art.spinner.rgba.data());
      }
    }
    float alpha = 1.0f;
    if (!g_cover_wanted) {
      if (fade_from_ < 0.0) fade_from_ = now;
      alpha = 1.0f - float((now - fade_from_) / kFadeSeconds);
      if (alpha <= 0.0f) {
        Close();
        return;
      }
    } else {
      fade_from_ = -1.0;
    }
    const ImVec2 display = io.DisplaySize;
    // The game's 1280x720 frame, as large as the window holds at 16:9.
    const float s = std::min(display.y / 720.0f, display.x / 1280.0f);
    const ImVec2 frame(display.x * 0.5f - 640.0f * s, display.y * 0.5f - 360.0f * s);
    // The text face (Arial, kFaceBody) rasterized for its size here: 13 px in the 720 frame.
    const float text_px = 13.0f * s;
    fonts_.Update(text_px / kFaceSize[kFaceBody], now, first_frame_);
    BeginScreen("##fm4_benchmark_cover", display, first_frame_);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImU32 white = IM_COL32(255, 255, 255, int(255 * alpha + 0.5f));
    draw->AddRectFilled(ImVec2(0.0f, 0.0f), display, IM_COL32(0, 0, 0, int(255 * alpha + 0.5f)));
    if (logo_) {
      const ImVec2 a(frame.x + 240.0f * s, frame.y + 110.0f * s);
      draw->AddImage(ImTextureRef(reinterpret_cast<ImTextureID>(logo_.get())), a,
                     ImVec2(a.x + 800.0f * s, a.y + 500.0f * s), ImVec2(0, 0), ImVec2(1, 1), white);
    }
    // The spinner turns in eighths, as its eight dashes are drawn.
    const ImVec2 centre(frame.x + 640.0f * s, frame.y + 509.0f * s);
    const float angle = float(int((now - start_) * 10.0) % 8) * IM_PI / 4.0f;
    const float half = 25.0f * s, c = std::cos(angle), n = std::sin(angle);
    auto corner = [&](float x, float y) {
      return ImVec2(centre.x + x * c - y * n, centre.y + x * n + y * c);
    };
    if (spinner_) {
      draw->AddImageQuad(ImTextureRef(reinterpret_cast<ImTextureID>(spinner_.get())),
                         corner(-half, -half), corner(half, -half), corner(half, half),
                         corner(-half, half), ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1),
                         ImVec2(0, 1), white);
    } else {
      // Without the game's files: its ring of eight dashes, drawn.
      for (int i = 0; i < 8; ++i) {
        const float mid = -IM_PI * 0.5f + float(i) * IM_PI / 4.0f + angle;
        draw->PathArcTo(centre, 20.0f * s, mid - IM_PI / 12.0f, mid + IM_PI / 12.0f, 8);
        draw->PathStroke(i == 0 ? IM_COL32(206, 26, 32, int(255 * alpha))
                                : IM_COL32(170, 170, 170, int(255 * alpha)),
                         0, std::max(2.0f, 7.0f * s));
      }
    }
    std::string text;
    {
      std::lock_guard lock(g_cover_mutex);
      text = g_cover_text;
    }
    const Font face{FaceAt(kFaceBody, text_px / kFaceSize[kFaceBody]).font, text_px};
    CentredText(draw, face, ImVec2(centre.x, frame.y + 653.0f * s),
                IM_COL32(150, 150, 150, int(255 * alpha + 0.5f)), text);
    ImGui::End();
    first_frame_ = false;
  }

 private:
  static constexpr double kFadeSeconds = 0.3;
  std::unique_ptr<rex::ui::ImmediateTexture> logo_, spinner_;
  FontFollower fonts_;
  bool first_frame_ = true;
  double start_ = 0.0, fade_from_ = -1.0;
};

}  // namespace

void ShowCover(std::string_view text) {
  if (REXCVAR_GET(fm4_debug_benchmark_no_cover)) return;
  if (!text.empty()) {
    std::lock_guard lock(g_cover_mutex);
    g_cover_text = text;
  }
  Art();  // the game's pictures, read once (on the caller's thread, before the page needs them)
  g_cover_wanted = true;
  if (!g_context || g_cover_open.exchange(true)) return;
  const bool queued = g_context->CallInUIThread([] {
    auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
    if (!drawer || !g_cover_wanted) {
      g_cover_open = false;
      return;
    }
    new Cover(drawer);  // deletes itself when closed
    REXLOG_INFO("[benchmark] cover shown");
  });
  if (!queued) g_cover_open = false;
}

void HideCover() { g_cover_wanted = false; }

void Initialize(rex::ui::WindowedAppContext* context) { g_context = context; }

// WM_CLOSE to the game's window: SDL turns it into the close request the window's X makes, so the
// game ends by the one path that stops it (ReXApp::OnClosing: TerminateTitle, then the process exits
// with 0). Not the app context's RequestDeferredQuit: that only leaves the UI loop, and the teardown
// after it (ReXApp::OnDestroy) takes the window's presenter away and then joins the game's main
// thread, which nothing has stopped - the window stops presenting and answering, the guest runs on
// and the process never ends (the hang).
void RequestQuit() {
  if (!g_context) return;
  g_context->CallInUIThread([] {
#if defined(_WIN32)
    rex::Runtime* runtime = REX_KERNEL_STATE() ? REX_KERNEL_STATE()->emulator() : nullptr;
    rex::ui::Window* window = runtime ? runtime->display_window() : nullptr;
    const HWND hwnd = window ? static_cast<HWND>(window->GetNativeWindowHandle()) : nullptr;
    if (hwnd && PostMessageW(hwnd, WM_CLOSE, 0, 0)) {
      REXLOG_INFO("[fm4] closing the window");
    } else {
      REXLOG_ERROR("[fm4] no game window to close");
    }
#else
    // The Linux build: SDL's own close request for the game's window (the only SDL window), the event its
    // window manager's close button sends.
    int count = 0;
    SDL_Window** windows = SDL_GetWindows(&count);
    SDL_Event event{};
    event.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    event.window.windowID = windows && count > 0 ? SDL_GetWindowID(windows[0]) : 0;
    SDL_free(windows);
    if (event.window.windowID && SDL_PushEvent(&event)) {
      REXLOG_INFO("[fm4] closing the window");
    } else {
      REXLOG_ERROR("[fm4] no game window to close");
    }
#endif
  });
}

void Show(Results results) {
  if (!g_context || g_showing.exchange(true)) return;
  auto shared = std::make_shared<Results>(std::move(results));
  const bool queued = g_context->CallInUIThread([shared] {
    auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
    if (!drawer) {
      g_showing = false;
      return;
    }
    new Page(drawer, std::move(*shared));  // the dialog deletes itself when closed
    REXLOG_INFO("[benchmark] results page open");
  });
  if (!queued) g_showing = false;
}

bool Showing() { return g_showing; }

}  // namespace fm4::benchmark_results
