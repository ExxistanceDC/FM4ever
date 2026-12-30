// The notice of a new version on the mode select; see update_notice.h.
//
// The pictures are the achievement pop-up's (achievement_toast_art.h) with squarer corners, a motion of its own, another place
// and Setup's 4EVER logo for the badge. They are drawn once on a worker thread, and each frame only places them. The
// dialog is in the ImGui drawer only from the moment there is something to tell on the mode select until the notice has
// gone. F12 screenshots include it.
#include "app/update_notice.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <imgui.h>

#include <fm4setup/launch_check.h>
#include <fm4setup/update_check.h>
#include <fm4setup/update_record.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/immediate_drawer.h>
#include <rex/ui/windowed_app_context.h>

#include "app/achievement_toast.h"
#include "app/achievement_toast_art.h"
#include "app/dev_tools.h"
#include "app/guide.h"
#include "app/popup_look.h"
#include "app/quit_dialog.h"
#include "app/update_notice_layout.h"
#include "fm4ever_version.h"
#include "game/mode_select_options.h"
#include "gpu/screenshot.h"

#if FM4EVER_DEV_TOOLS
#include "../../../setup/tests/fake_https.h"
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <delayimp.h>
#endif

FM4_DEV_CVAR_STRING(fm4_debug_update_notice, "", "FM4",
                    "Test aid (development build): a version (\"1.0.6\"): the mode select's notice for that one at every "
                    "start, whatever Setup's answer is, with no check made and nothing kept. Empty: as for players");
FM4_DEV_CVAR_STRING(fm4_debug_update_check, "", "FM4",
                    "Test aid (development build): the check at the start asks a made-up server instead of GitHub, one "
                    "of setup\\tests\\fake_https.h's cases (\"answer:v9.9.9\", \"stuck\", \"silent\", \"drip\"...), or "
                    "\"no-internet\": the system says it is offline");
FM4_DEV_CVAR_STRING(fm4_debug_update_url, "", "FM4",
                    "Test aid (development build): the address the check at the start asks instead of GitHub's, with the "
                    "system's real HTTPS (a server on this PC that never answers)");
FM4_DEV_CVAR_BOOL(fm4_debug_update_notice_shot, false, "FM4",
                  "Test aid (development build): a screenshot (as F12) 2.4 s after the notice shows");

namespace fm4::movies {
bool Playing();  // game\movie_skip.cpp
}

namespace fm4::update_notice {
namespace {

namespace art = fm4::achievement_toast;
namespace look = fm4::popup_look;

rex::ui::WindowedAppContext* g_context = nullptr;
// The user folder and this launch's check. Never freed: a check that is stuck may outlive everything else.
const std::filesystem::path* g_user = nullptr;
const std::shared_ptr<const fm4setup::LaunchCheckRun>* g_run = nullptr;
std::atomic<bool> g_done{true};   // nothing (more) to do in this session
std::atomic<bool> g_open{false};  // the dialog is up
// Guest UI thread, then handed to the dialog by CallInUIThread.
std::string g_version;
bool g_keep = false;  // the version is noted as told

const art::Style& NoticeStyle() {
  static const art::Style style = [] {
    art::Style s;
    s.corner = kCorner;
    s.min_width = 0.0f;  // as wide as its text
    s.mark = true;
    return s;
  }();
  return style;
}

class Notice final : public rex::ui::ImGuiDialog {
 public:
  Notice(rex::ui::ImGuiDrawer* drawer, std::string version, bool keep)
      : ImGuiDialog(drawer), art_(drawer), version_(std::move(version)), keep_(keep) {}

 protected:
  void OnClose() override {
    art_.Release();
    texture_.reset();
    g_open = false;
  }

  void OnDraw(ImGuiIO& io) override {
    const double now = ImGui::GetTime();
    const ImVec2 display = io.DisplaySize;
    if (display.x < 1.0f || display.y < 1.0f) return;
    const int height = art::HeightFor(display.x, display.y);
    Timing::Now n;
    n.on_screen = fm4::mode_select_options::Up() && !fm4::quit_dialog::Active();
    n.free = n.on_screen && fm4::mode_select_options::Offered() && !fm4::movies::Playing() && !fm4::guide::Showing() &&
             !fm4::achievement_toast::Showing();
    n.ready = Prepare(height);
    const Timing::Phase before = phase_;
    phase_ = timing_.Step(now, n, art::kSeconds);
    if (phase_ == Timing::Phase::kWaiting) {
      // Away from the mode select before it could show: back at the next visit.
      if (n.on_screen) {
        away_since_ = -1.0;
      } else if (away_since_ < 0.0) {
        away_since_ = now;
      } else if (now - away_since_ > 0.5) {
        Close();
      }
      return;
    }
    if (before == Timing::Phase::kWaiting) {
      g_done = true;  // once in a session
      REXLOG_INFO("[update] notice: {} is now available (window {:.0f}x{:.0f}, {} px tall)", version_, display.x,
                  display.y, height);
    }
    if (!told_ && timing_.Told(now)) {
      told_ = true;
      if (keep_) KeepTold();
    }
    if (REXCVAR_GET(fm4_debug_update_notice_shot) && !shot_ && timing_.Age(now) > 2.4) {
      shot_ = true;
      fm4::gpu::RequestScreenshot();
    }
    if (phase_ == Timing::Phase::kOver) {
      REXLOG_INFO("[update] notice gone after {:.1f} s{}", timing_.Age(now), told_ ? "" : ", too soon to count as told");
      Close();
      return;
    }
    // Under the in-game guide it fades out with the game behind.
    const float alpha = timing_.Alpha(now) * fm4::guide::BehindVisibility();
    if (!texture_ || alpha <= 0.0f) return;
    // A window of its own that takes no input, for F12's copy of it (as the OPTIONS prompt's).
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(display);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##fm4_update_notice", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleVar(2);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    art_.BeginFrame(display.y / 720.0f);
    art::Style style = NoticeStyle();
    style.top = TopOf(display.x, display.y, float(layers_.height));
    art::Quad quads[art::kMaxQuads];
    // The whole box, as the achievement pop-up has it halfway through its time, opened and closed about its middle.
    const int count = art::Frame(layers_, art::kSeconds * 0.5f, display.x, display.y, quads, style);
    const float open = Openness(timing_.Age(now), art::kSeconds);
    const float middle = style.top + float(layers_.height) * 0.5f;
    const ImTextureRef texture(reinterpret_cast<ImTextureID>(texture_.get()));
    for (int i = 0; i < count; ++i) {
      const art::Quad& q = quads[i];
      const float a = q.alpha * alpha;
      if (a <= 0.0f) continue;
      const art::Place& p = places_[int(q.layer)];
      draw->AddImage(texture, ImVec2(q.x0, middle + (q.y0 - middle) * open),
                     ImVec2(q.x1, middle + (q.y1 - middle) * open),
                     ImVec2(p.u0 + (p.u1 - p.u0) * q.u0, p.v0 + (p.v1 - p.v0) * q.v0),
                     ImVec2(p.u0 + (p.u1 - p.u0) * q.u1, p.v0 + (p.v1 - p.v0) * q.v1),
                     IM_COL32(255, 255, 255, int(a * 255.0f + 0.5f)));
    }
    art_.Capture(draw, display);
    ImGui::End();
  }

 private:
  struct Drawn {
    art::Layers layers;
    art::Atlas atlas;
  };

  // The pictures at `height`, drawn on a worker thread; their texture made here once they are there. True with a
  // texture in place (an older size's until the new one is ready).
  bool Prepare(int height) {
    if (height != wanted_height_ && !pending_.valid()) {
      wanted_height_ = height;
      pending_ = std::async(std::launch::async, [height, version = version_] {
        Drawn drawn;
        art::Image logo;
        if (const auto mark = fm4::guide::LogoImage()) logo = {mark->width, mark->height, mark->rgba};
        art::Render(NoticeText(version), kSecondLine, height, &drawn.layers, &logo, NoticeStyle());
        drawn.atlas = art::Pack(drawn.layers);
        return drawn;
      });
    }
    if (pending_.valid() && pending_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      Drawn drawn = pending_.get();
      auto image = std::make_shared<fm4::game_ui_art::Image>();
      image->width = drawn.atlas.image.width;
      image->height = drawn.atlas.image.height;
      image->rgba = std::move(drawn.atlas.image.rgba);
      if (texture_) art_.Forget(texture_.get());
      texture_ = imgui_drawer()->CreateTexture(image->width, image->height, image->rgba.data());
      art_.Keep(texture_.get(), std::move(image));
      layers_ = std::move(drawn.layers);
      for (int i = 0; i < 4; ++i) places_[i] = drawn.atlas.places[i];
    }
    return texture_ != nullptr;
  }

  // Off this thread: a slow disk never holds up a frame.
  void KeepTold() {
    try {
      std::thread([user = *g_user, version = version_]() noexcept {
        try {
          fm4setup::SaveShownVersion(user, version);
        } catch (...) {
        }
      }).detach();
    } catch (...) {
    }
  }

  static std::string NoticeText(const std::string& version) { return version + " is now available!"; }
  static constexpr const char* kSecondLine = "Check Setup";

  look::Art art_;  // the screenshots' copy of it
  const std::string version_;
  const bool keep_;
  Timing timing_;
  Timing::Phase phase_ = Timing::Phase::kWaiting;
  double away_since_ = -1.0;
  bool told_ = false, shot_ = false;
  int wanted_height_ = 0;
  std::future<Drawn> pending_;
  art::Layers layers_;
  art::Place places_[4];
  std::unique_ptr<rex::ui::ImmediateTexture> texture_;
};

#if defined(_WIN32)
// winhttp.dll and each function used from it, before the first call: it is loaded when needed (fm4/CMakeLists.txt),
// and a Windows without it only has no check. A function of its own: __try allows no C++ objects beside it.
bool LoadWinHttp() {
  if (!LoadLibraryExW(L"winhttp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) return false;
  __try {
    return SUCCEEDED(__HrLoadAllImportsForDll("WINHTTP.dll"));
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}
#endif

std::unique_ptr<fm4setup::DownloadTransport> Transport(std::string* why) {
#if defined(_WIN32)
  if (!LoadWinHttp()) {
    *why = "winhttp.dll can't be used";
    return nullptr;
  }
#endif
  auto transport = fm4setup::MakeHttpsTransport("FM4ever");
  if (!transport) *why = "no libcurl on this system";
  return transport;
}

}  // namespace

void Initialize(rex::ui::WindowedAppContext* context, const std::filesystem::path& user) {
  g_context = context;
  g_user = new std::filesystem::path(user);
  const std::string debug = REXCVAR_GET(fm4_debug_update_notice);
  if (!debug.empty()) {
    if (!fm4setup::ParseVersion(debug, nullptr)) return;
    g_version = debug;
    g_done = false;
    REXLOG_INFO("[update] test aid: the notice for {}", debug);
    return;
  }
  if (!kOn) return;
  fm4setup::LaunchCheckOptions o;
  o.user = user;
  o.current_version = FM4EVER_VERSION;
  o.transport = Transport;
#if FM4EVER_DEV_TOOLS
  o.api_url = REXCVAR_GET(fm4_debug_update_url);
  if (const std::string server = REXCVAR_GET(fm4_debug_update_check); server == "no-internet") {
    o.online = [](std::string* how) {
      *how = "test aid: no internet";
      return fm4setup::OnlineState::kOffline;
    };
  } else if (!server.empty()) {
    o.online = [](std::string* how) {
      *how = "test aid: a made-up server";
      return fm4setup::OnlineState::kUnknown;
    };
    o.transport = [server](std::string*) { return std::make_unique<fm4setup::fake_https::Server>(server); };
  }
#endif
  auto run = fm4setup::StartLaunchCheck(std::move(o));
  if (!run) {
    REXLOG_INFO("[update] no check: its thread could not be started");
    return;
  }
  g_run = new std::shared_ptr<const fm4setup::LaunchCheckRun>(std::move(run));
  g_keep = true;
  g_done = false;
}

void OnModeSelect() {
  if (g_done.load(std::memory_order_relaxed) || g_open.load(std::memory_order_relaxed)) return;
  if (g_version.empty()) {
    const fm4setup::LaunchCheckResult* r = g_run ? (*g_run)->Result() : nullptr;
    if (!r) return;  // not finished: nothing to show yet
    REXLOG_INFO("[update] check at the start: {} in {} ms, {} request(s){}{}{}{}", fm4setup::LaunchCheckEndName(r->end),
                r->ms, r->requests, r->latest.empty() ? "" : ", the newest is ", r->latest, r->note.empty() ? "" : ": ",
                r->note);
    if (r->tell.empty()) {
      g_done = true;
      return;
    }
    g_version = r->tell;
  }
  if (!g_context) return;
  g_open = true;
  const bool queued = g_context->CallInUIThread([version = g_version, keep = g_keep] {
    auto* drawer = REX_KERNEL_STATE()->emulator()->imgui_drawer();
    if (!drawer) {
      g_open = false;
      return;
    }
    new Notice(drawer, version, keep);  // deletes itself when closed
  });
  if (!queued) g_open = false;
}

}  // namespace fm4::update_notice
