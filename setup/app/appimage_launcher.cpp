// FM4ever Setup (Linux): the AppImage's start (see appimage_launcher.h and fm4setup/program_copy.h).
//
// A small window of its own before setup proper: setup's pages read and write the program folder, which inside the
// AppImage is read-only, so they only run from the install. The steps:
//   1. the installs found (FindInstalls): one is updated; several: the player picks one; none: Normal or Portable;
//   2. FM4ever running from it: wait until it closes;
//   3. the files that differ copied (CopyProgram), on a thread, with a progress bar; portable.txt for a Portable one;
//   4. the menu entries written; the installed FM4ever-Setup run in this process's place (execv).
// With one install found and nothing to copy, no window opens: setup starts at once.
#include "appimage_launcher.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlgpu3.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "fm4setup/desktop_entry.h"
#include "fm4setup/install_layout.h"
#include "fm4setup/layout.h"
#include "fm4setup/process.h"
#include "fm4setup/program_copy.h"
#include "theme.h"

#ifndef FM4EVER_VERSION_STRING
#define FM4EVER_VERSION_STRING ""
#endif

namespace fm4setup {

namespace fs = std::filesystem;
using namespace theme;

namespace {

const char kNormalText[] = "Saves and packs go in your home folder, so they survive updates and reinstalls.";
const char kPortableText[] = "Everything goes in a folder you choose, saves included. Good for a second drive.";
const char kCantHold[] =
    "This drive can't hold FM4ever. Choose a folder on this PC's own storage or a Linux-formatted drive.";
const char kPortableMarkerText[] = "This FM4ever install is portable: everything stays in this folder.\n";

std::string SizeText(uint64_t bytes) {
  char buf[32];
  if (bytes >= 1000000000ull) std::snprintf(buf, sizeof(buf), "%.2f GB", double(bytes) / 1e9);
  else std::snprintf(buf, sizeof(buf), "%.0f MB", double(bytes) / 1e6);
  return buf;
}

fs::path Home() {
  const char* h = std::getenv("HOME");
  return h && *h ? PathFromUtf8(h) : fs::path();
}

fs::path AppImageFile() {
  const char* a = std::getenv("APPIMAGE");
  return a && *a ? PathFromUtf8(a) : fs::path();
}

// What a copy did, for the log and the failure screen.
struct CopyOutcome {
  bool ok = false;
  std::string error;
  size_t copied = 0, touched = 0, removed = 0;
};

// Copies the image into the install folder (portable: with portable.txt) and makes the menu entries.
CopyOutcome Deliver(const fs::path& image, const fs::path& target, bool new_portable,
                    const std::function<void(uint64_t, uint64_t)>& progress, const std::atomic<bool>* cancel) {
  CopyOutcome o;
  ProgramCopyPlan plan;
  if (!PlanProgramCopy(image, target, &plan, &o.error)) return o;
  if (!CopyProgram(image, target, plan, progress, cancel, &o.error)) return o;
  o.copied = plan.copy.size();
  o.touched = plan.touch.size();
  o.removed = plan.remove.size();
  std::error_code ec;
  if (new_portable && !fs::exists(target / kPortableMarker, ec)) {
    std::ofstream(target / kPortableMarker, std::ios::binary) << kPortableMarkerText;
  }
  std::string why;
  if (!WriteMenuEntries(target, target / "art" / "linux" / "fm4ever.png", XdgDataHome(), &why)) {
    SDL_Log("AppImage: menu entries not written: %s", why.c_str());  // not a reason to stop: setup still runs
  }
  o.ok = true;
  SDL_Log("AppImage: %zu files copied, %zu the same, %zu removed, into %s", o.copied, o.touched, o.removed,
          PathToUtf8(target).c_str());
  return o;
}

// Runs the installed setup in this process's place. Returns only when it couldn't.
std::string HandOver(const fs::path& target, int argc, char** argv) {
  const std::string exe = PathToUtf8(target / kSetupExeName);
  std::vector<std::string> args{exe};
  for (int i = 1; i < argc; ++i) {
    if (std::strncmp(argv[i], "--fm4ever-", 10) != 0) args.push_back(argv[i]);
  }
  std::vector<char*> av;
  for (std::string& a : args) av.push_back(a.data());
  av.push_back(nullptr);
  // The installed setup isn't the AppImage's: without these it runs as from the tar.gz, and so does what it starts.
  for (const char* v : {"APPIMAGE", "APPDIR", "ARGV0", "OWD"}) unsetenv(v);
  execv(exe.c_str(), av.data());
  return std::string("couldn't start ") + exe + ": " + std::strerror(errno);
}

class Launcher {
 public:
  enum class Step { kChoose, kPick, kWait, kCopy, kFailed, kDone };

  Launcher(SDL_Window* window, float scale, fs::path image, std::vector<fs::path> installs)
      : window_(window), scale_(scale), image_(std::move(image)), installs_(std::move(installs)) {
    LoadFonts();
    if (installs_.size() == 1) Begin(installs_[0], false);
    else if (installs_.size() > 1) step_ = Step::kPick;
  }
  ~Launcher() {
    cancel_ = true;
    if (worker_.joinable()) worker_.join();
  }

  Step step() const { return step_; }
  const fs::path& target() const { return target_; }
  bool quit() const { return quit_; }
  void OnFolderPicked(fs::path p) {
    std::lock_guard<std::mutex> lock(mu_);
    picked_ = std::move(p);
    have_pick_ = true;
  }

  void Frame() {
    ImGuiIO& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::Begin("##appimage", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::SetCursorPos(ImVec2(S(32), S(28)));
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(io.DisplaySize.x - S(32));
    switch (step_) {
      case Step::kChoose: Choose(); break;
      case Step::kPick: Pick(); break;
      case Step::kWait: Wait(); break;
      case Step::kCopy: Copying(); break;
      case Step::kFailed: Failed(); break;
      case Step::kDone: break;
    }
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
    ImGui::End();
  }

 private:
  float S(float v) const { return v * scale_ * 1.3f; }

  void LoadFonts() {
    ImGuiIO& io = ImGui::GetIO();
    const std::string fonts = PathToUtf8(image_ / "fonts") + "/";
    auto load = [&](const char* name, bool merge_into = false, ImFont* dst = nullptr) -> ImFont* {
      std::error_code ec;
      if (!fs::exists(fonts + name, ec)) return nullptr;
      ImFontConfig cfg;
      if (merge_into) {
        cfg.MergeMode = true;
        cfg.DstFont = dst;
      }
      return io.Fonts->AddFontFromFileTTF((fonts + name).c_str(), 15.0f, &cfg);
    };
    body_ = load("selawk.ttf");
    if (!body_) body_ = io.Fonts->AddFontDefault();
    bold_ = load("selawkb.ttf");
    if (!bold_) bold_ = body_;
    head_ = load("Barlow-Regular.ttf");
    if (!head_) head_ = bold_;
    // DejaVu behind each face: the characters they lack (the ellipsis among them, as setup's own fonts do).
    if (body_) load("DejaVuSans.ttf", true, body_);
    if (bold_ != body_) load("DejaVuSans-Bold.ttf", true, bold_);
    if (head_ != body_ && head_ != bold_) load("DejaVuSans.ttf", true, head_);
    ImGuiStyle& style = ImGui::GetStyle();
    ImGui::StyleColorsDark(&style);
    style.WindowRounding = 0;
    style.FrameRounding = 6;
    style.WindowBorderSize = 0;
    style.FrameBorderSize = 1;
    style.FramePadding = ImVec2(16, 8);
    style.ItemSpacing = ImVec2(10, 8);
    style.Colors[ImGuiCol_WindowBg] = V(kBackground);
    style.Colors[ImGuiCol_Text] = V(kText);
    style.Colors[ImGuiCol_Border] = V(kLine2);
    style.Colors[ImGuiCol_NavCursor] = V(kAccent);
    style.ScaleAllSizes(scale_ * 1.3f);
    style.FontScaleDpi = scale_;
    style.FontScaleMain = 1.3f;
    style.FontSizeBase = 15.0f;
  }

  void Heading(const char* text) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushFont(head_, 30.0f);
    const float h = ImGui::GetFontSize();
    dl->AddRectFilled(p, ImVec2(p.x + S(5), p.y + h), kAccent);
    ImGui::SetCursorScreenPos(ImVec2(p.x + S(17), p.y));
    ImGui::TextUnformatted(text);
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, S(8)));
  }

  void Paragraph(const std::string& text, ImU32 color) {
    ImGui::PushFont(body_, 15.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
    ImGui::PopFont();
  }

  bool Button(const char* label, bool primary, bool enabled = true) {
    ImGui::PushFont(bold_, 15.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, primary && enabled ? kAccent : kButton);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, primary && enabled ? Rgb(0xFF3A2E) : Rgb(0x2E2E33));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, primary && enabled ? kDeepRed : Rgb(0x38383E));
    if (!enabled) ImGui::BeginDisabled();
    const bool pressed = ImGui::Button(label);
    if (!enabled) ImGui::EndDisabled();
    ImGui::PopStyleColor(3);
    ImGui::PopFont();
    return pressed && enabled;
  }

  // One of the two install types, as setup's Install type page draws them.
  bool Card(const char* id, const char* title, const char* text, const char* badge, bool on, float w) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float text_h = body_->CalcTextSizeA(S(14), FLT_MAX, w - S(40), text).y;
    const float h = S(52) + text_h + S(18);
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(w, h));
    if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    dl->AddRectFilled(at, ImVec2(at.x + w, at.y + h), on ? kSelected : kPanel, S(10));
    dl->AddRect(at, ImVec2(at.x + w, at.y + h), on ? kAccent : kLine2, S(10), 0, S(2));
    const ImVec2 rc(at.x + S(28), at.y + S(28));
    dl->AddCircle(rc, S(10), on ? kAccent : kMuted, 24, S(2));
    if (on) dl->AddCircleFilled(rc, S(5.5f), kAccent);
    dl->AddText(head_, S(18), ImVec2(at.x + S(48), at.y + S(17)), kText, title);
    if (badge) {
      const float tw = head_->CalcTextSizeA(S(18), FLT_MAX, 0, title).x;
      const ImVec2 bs = bold_->CalcTextSizeA(S(11), FLT_MAX, 0, badge);
      const float bx = at.x + S(48) + tw + S(12), by = at.y + S(19);
      dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bs.x + S(12), by + bs.y + S(4)), kDeepRed, S(3));
      dl->AddText(bold_, S(11), ImVec2(bx + S(6), by + S(2)), kText, badge);
    }
    dl->AddText(body_, S(14), ImVec2(at.x + S(20), at.y + S(52)), kMuted, text, nullptr, w - S(40));
    return clicked;
  }

  void Choose() {
    Heading("INSTALL FM4EVER");
    const float avail = ImGui::GetContentRegionAvail().x;
    const bool stacked = (avail - S(16)) / 2 < S(300);
    const float w = stacked ? avail : (avail - S(16)) / 2;
    if (Card("##normal", "NORMAL INSTALL", kNormalText, "RECOMMENDED", !portable_, w)) portable_ = false;
    if (!stacked) ImGui::SameLine(0, S(16));
    if (Card("##portable", "PORTABLE INSTALL", kPortableText, nullptr, portable_, w)) portable_ = true;
    ImGui::Dummy(ImVec2(0, S(8)));
    {
      std::lock_guard<std::mutex> lock(mu_);
      if (have_pick_) {
        have_pick_ = false;
        folder_ = PortableTarget(picked_);
        std::string why;
        folder_ok_ = CanHoldProgram(picked_, &why);
        if (!folder_ok_) SDL_Log("AppImage: %s can't hold the program: %s", PathToUtf8(picked_).c_str(), why.c_str());
        portable_ = true;
      }
    }
    if (portable_) {
      if (Button("Choose folder\xE2\x80\xA6", false)) {
        const std::string start = PathToUtf8(Home());
        SDL_ShowOpenFolderDialog(
            [](void* self, const char* const* list, int) {
              if (list && list[0]) static_cast<Launcher*>(self)->OnFolderPicked(PathFromUtf8(list[0]));
            },
            this, window_, start.empty() ? nullptr : start.c_str(), false);
      }
      if (!folder_.empty()) {
        ImGui::SameLine();
        ImGui::PushFont(body_, 15.0f);
        ImGui::TextUnformatted(PathToUtf8(folder_).c_str());
        ImGui::PopFont();
        if (!folder_ok_) Paragraph(kCantHold, kRed);
      }
      ImGui::Dummy(ImVec2(0, S(8)));
    }
    const bool can = !portable_ || (!folder_.empty() && folder_ok_);
    if (Button("Install", true, can)) {
      const fs::path target = portable_ ? folder_ : NormalProgramFolder();
      if (!target.empty()) Begin(target, portable_);
    }
  }

  void Pick() {
    Heading("FM4EVER SETUP");
    Paragraph("FM4ever is installed in more than one place. Choose the one to update.", kMuted);
    ImGui::Dummy(ImVec2(0, S(6)));
    for (size_t i = 0; i < installs_.size(); ++i) {
      ImGui::PushID(int(i));
      if (Button(PathToUtf8(installs_[i]).c_str(), false)) Begin(installs_[i], false);
      ImGui::PopID();
    }
  }

  void Wait() {
    Heading("FM4EVER SETUP");
    Paragraph(wait_text_, kText);
    const uint64_t now = SDL_GetTicks();
    if (now - wait_checked_ > 1000) {
      wait_checked_ = now;
      Begin(target_, new_portable_);
    }
  }

  void Copying() {
    uint64_t done = 0, total = 0;
    {
      std::lock_guard<std::mutex> lock(mu_);
      done = done_;
      total = total_;
    }
    Heading("FM4EVER SETUP");
    Paragraph(first_ ? "Copying FM4ever\xE2\x80\xA6" : "Updating FM4ever\xE2\x80\xA6", kText);
    ImGui::Dummy(ImVec2(0, S(6)));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 a = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 b(a.x + w, a.y + S(14));
    dl->AddRectFilled(a, b, Rgb(0x060606), S(7));
    const float frac = total ? std::min(1.0f, float(double(done) / double(total))) : 0.0f;
    if (frac > 0) dl->AddRectFilled(a, ImVec2(a.x + w * frac, b.y), kAccent, S(7));
    ImGui::Dummy(ImVec2(w, S(20)));
    Paragraph(SizeText(done) + " of " + SizeText(total), kMuted);
    if (worker_done_ && worker_.joinable()) {
      worker_.join();
      std::lock_guard<std::mutex> lock(mu_);
      step_ = outcome_.ok ? Step::kDone : Step::kFailed;
    }
  }

  void Failed() {
    Heading("FM4EVER SETUP");
    Paragraph("FM4ever couldn't be copied.", kRed);
    Paragraph(outcome_.error, kDim);
    ImGui::Dummy(ImVec2(0, S(8)));
    if (Button("Copy details", false)) SDL_SetClipboardText(outcome_.error.c_str());
    ImGui::SameLine();
    if (Button("Try again", false)) Begin(target_, new_portable_);
    ImGui::SameLine();
    if (Button("Close", true)) quit_ = true;
  }

  void Begin(const fs::path& target, bool new_portable) {
    target_ = target;
    new_portable_ = new_portable;
    // Never over a newer install or a half-done update: its own setup starts instead.
    const std::string refused = ProgramCopyRefusal(target, FM4EVER_VERSION_STRING);
    if (!refused.empty()) {
      SDL_Log("AppImage: not copied into %s: %s", PathToUtf8(target).c_str(), refused.c_str());
      step_ = Step::kDone;
      return;
    }
    if (ProcessRunningFrom(target / kGameExeName)) {
      wait_text_ = "Close FM4ever to update it.";
      step_ = Step::kWait;
      return;
    }
    if (ProcessRunningFrom(target / kSetupExeName, true)) {
      wait_text_ = "Close the other FM4ever Setup window first.";
      step_ = Step::kWait;
      return;
    }
    first_ = !LooksLikeInstall(target);
    step_ = Step::kCopy;
    worker_done_ = false;
    {
      std::lock_guard<std::mutex> lock(mu_);
      done_ = total_ = 0;
    }
    if (worker_.joinable()) worker_.join();
    worker_ = std::thread([this] {
      CopyOutcome o = Deliver(image_, target_, new_portable_, [this](uint64_t d, uint64_t t) {
        std::lock_guard<std::mutex> lock(mu_);
        done_ = d;
        total_ = t;
      }, &cancel_);
      {
        std::lock_guard<std::mutex> lock(mu_);
        outcome_ = std::move(o);
      }
      worker_done_ = true;
    });
  }

  SDL_Window* window_;
  float scale_;
  fs::path image_;
  std::vector<fs::path> installs_;
  ImFont* body_ = nullptr;
  ImFont* bold_ = nullptr;
  ImFont* head_ = nullptr;
  Step step_ = Step::kChoose;
  bool portable_ = false;
  fs::path folder_;
  bool folder_ok_ = false;
  fs::path target_;
  bool new_portable_ = false;
  bool first_ = false;
  std::string wait_text_;
  uint64_t wait_checked_ = 0;
  bool quit_ = false;
  std::mutex mu_;
  fs::path picked_;     // under mu_ (the folder dialog's thread)
  bool have_pick_ = false;
  uint64_t done_ = 0, total_ = 0;  // under mu_
  CopyOutcome outcome_;            // under mu_ until the worker is joined
  std::thread worker_;
  std::atomic<bool> worker_done_{true};
  std::atomic<bool> cancel_{false};
};

int Headless(const fs::path& image, const std::string& mode, bool find_only) {
  const std::vector<fs::path> installs = FindInstalls(AppImageFile(), Home(), XdgDataHome());
  if (find_only) {
    for (const fs::path& p : installs) std::printf("%s\n", PathToUtf8(p).c_str());
    return 0;
  }
  fs::path target;
  bool portable = false;
  if (mode == "normal") {
    target = NormalProgramFolder();
  } else if (mode == "found") {
    if (installs.empty()) {
      std::printf("no install found\n");
      return 1;
    }
    target = installs[0];
  } else {
    const fs::path picked = PathFromUtf8(mode);
    std::string why;
    std::error_code ec;
    fs::create_directories(picked, ec);
    if (!CanHoldProgram(picked, &why)) {
      std::printf("can't hold the program: %s\n", why.c_str());
      return 1;
    }
    target = PortableTarget(picked);
    portable = true;
  }
  if (ProcessRunningFrom(target / kGameExeName)) {
    std::printf("FM4ever is running from %s\n", PathToUtf8(target).c_str());
    return 1;
  }
  if (const std::string refused = ProgramCopyRefusal(target, FM4EVER_VERSION_STRING); !refused.empty()) {
    std::printf("not copied: %s: %s\n", PathToUtf8(target).c_str(), refused.c_str());
    return 0;
  }
  const CopyOutcome o = Deliver(image, target, portable, nullptr, nullptr);
  std::printf("%s: %s, %zu files copied, %zu the same, %zu removed%s%s\n", o.ok ? "done" : "failed",
              PathToUtf8(target).c_str(), o.copied, o.touched, o.removed, o.error.empty() ? "" : ": ", o.error.c_str());
  return o.ok ? 0 : 1;
}

}  // namespace

bool RunningFromAppImage() {
  const char* appimage = std::getenv("APPIMAGE");
  const char* appdir = std::getenv("APPDIR");
  if (!appimage || !*appimage || !appdir || !*appdir) return false;
  std::error_code ec;
  const fs::path dir = fs::weakly_canonical(PathFromUtf8(appdir), ec);
  const fs::path exe = fs::weakly_canonical(ExecutableFolder(), ec);
  return exe == dir || PathToUtf8(exe).rfind(PathToUtf8(dir) + "/", 0) == 0;
}

int AppImageMain(int argc, char** argv) {
  const fs::path image = ExecutableFolder();
  std::string mode;
  bool find_only = false;
  for (int i = 1; i < argc; ++i) {
    if (std::strncmp(argv[i], "--fm4ever-install=", 18) == 0) mode = argv[i] + 18;
    if (std::strcmp(argv[i], "--fm4ever-find") == 0) find_only = true;
  }
  SDL_Log("FM4ever Setup %s (AppImage %s)", FM4EVER_VERSION_STRING, PathToUtf8(AppImageFile()).c_str());
  if (find_only || !mode.empty()) return Headless(image, mode, find_only);

  std::vector<fs::path> installs = FindInstalls(AppImageFile(), Home(), XdgDataHome());
  // One install with nothing to copy and nothing running: straight into setup, no window. Likewise one this file must
  // not copy into: newer than it, or with an update to finish.
  if (installs.size() == 1 && !ProcessRunningFrom(installs[0] / kGameExeName)) {
    ProgramCopyPlan plan;
    std::string error;
    const std::string refused = ProgramCopyRefusal(installs[0], FM4EVER_VERSION_STRING);
    if (!refused.empty()) SDL_Log("AppImage: not copied into %s: %s", PathToUtf8(installs[0]).c_str(), refused.c_str());
    if (!refused.empty() || (PlanProgramCopy(image, installs[0], &plan, &error, false) && plan.UpToDate())) {
      std::string why;
      WriteMenuEntries(installs[0], installs[0] / "art" / "linux" / "fm4ever.png", XdgDataHome(), &why);
      const std::string failed = HandOver(installs[0], argc, argv);
      SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "FM4ever Setup", failed.c_str(), nullptr);
      return 1;
    }
  }

  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
    std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
    return 1;
  }
  const float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay()) > 0
                          ? SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay())
                          : 1.0f;
  const std::string title = std::string("FM4ever Setup ") + FM4EVER_VERSION_STRING;
  SDL_Window* window = SDL_CreateWindow(title.c_str(), int(860 * scale), int(520 * scale),
                                        SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
  SDL_GPUDevice* gpu = window ? SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV, false, nullptr) : nullptr;
  if (!window || !gpu || !SDL_ClaimWindowForGPUDevice(gpu, window)) {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "FM4ever Setup", SDL_GetError(), window);
    return 1;
  }
  SDL_SetGPUSwapchainParameters(gpu, window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, SDL_GPU_PRESENTMODE_VSYNC);
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
  io.IniFilename = nullptr;
  ImGui_ImplSDL3_InitForSDLGPU(window);
  ImGui_ImplSDLGPU3_InitInfo init = {};
  init.Device = gpu;
  init.ColorTargetFormat = SDL_GetGPUSwapchainTextureFormat(gpu, window);
  init.MSAASamples = SDL_GPU_SAMPLECOUNT_1;
  ImGui_ImplSDLGPU3_Init(&init);

  fs::path target;
  {
    Launcher launcher(window, scale, image, std::move(installs));
    bool done = false;
    while (!done) {
      SDL_Event event;
      while (SDL_PollEvent(&event)) {
        ImGui_ImplSDL3_ProcessEvent(&event);
        // Closing while files are copied waits for the current file (the next run finishes the copy).
        if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) done = true;
      }
      ImGui_ImplSDLGPU3_NewFrame();
      ImGui_ImplSDL3_NewFrame();
      ImGui::NewFrame();
      launcher.Frame();
      if (launcher.quit()) done = true;
      if (launcher.step() == Launcher::Step::kDone) {
        target = launcher.target();
        done = true;
      }
      ImGui::Render();
      ImDrawData* draw = ImGui::GetDrawData();
      SDL_GPUCommandBuffer* cb = SDL_AcquireGPUCommandBuffer(gpu);
      SDL_GPUTexture* swapchain = nullptr;
      SDL_WaitAndAcquireGPUSwapchainTexture(cb, window, &swapchain, nullptr, nullptr);
      if (swapchain && draw->DisplaySize.x > 0 && draw->DisplaySize.y > 0) {
        ImGui_ImplSDLGPU3_PrepareDrawData(draw, cb);
        SDL_GPUColorTargetInfo t = {};
        t.texture = swapchain;
        const ImVec4 bg = V(kBackground);
        t.clear_color = SDL_FColor{bg.x, bg.y, bg.z, 1.0f};
        t.load_op = SDL_GPU_LOADOP_CLEAR;
        t.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPURenderPass* pass = SDL_BeginGPURenderPass(cb, &t, 1, nullptr);
        ImGui_ImplSDLGPU3_RenderDrawData(draw, cb, pass);
        SDL_EndGPURenderPass(pass);
      }
      SDL_SubmitGPUCommandBuffer(cb);
    }
  }
  SDL_WaitForGPUIdle(gpu);
  ImGui_ImplSDL3_Shutdown();
  ImGui_ImplSDLGPU3_Shutdown();
  ImGui::DestroyContext();
  SDL_ReleaseWindowFromGPUDevice(gpu, window);
  SDL_DestroyGPUDevice(gpu);
  SDL_DestroyWindow(window);
  SDL_Quit();  // before the hand-over: nothing of this window goes into the installed setup
  if (target.empty()) return 0;
  const std::string failed = HandOver(target, argc, argv);
  std::fprintf(stderr, "%s\n", failed.c_str());
  SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "FM4ever Setup", failed.c_str(), nullptr);
  return 1;
}

}  // namespace fm4setup
