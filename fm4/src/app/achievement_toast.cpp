// The achievement pop-up; see achievement_toast.h.
//
// Drawn in the port rather than by an SDK patch: the SDK lets the app replace its notification
// dialog (ReXApp::CreateAchievementNotificationDialog), so no SDK change is needed. The pictures are
// drawn once per toast at the display's size, on a worker thread (achievement_toast_art.cpp), and each
// frame only placed
// and faded: four textured quads in ImGui's foreground list, no ImGui window (nothing takes input).
// The player's optional files, in the art folder: a logo for the badge's centre and a sound played
// as the toast pops (see kLogoFile, kSoundFile).
#include "app/achievement_toast.h"

#if defined(_WIN32)
// WIC (the logo) and PlaySound (the sound); first, so no header brings in min/max macros.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#include <wincodec.h>
#include <wrl/client.h>
#else
// Linux: the logo through the art folder's PNG reader (stb_image), the sound through SDL's audio.
#include <SDL3/SDL.h>
#include "app/sdl_sound.h"
#include "gpu/wide_art.h"
#endif

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <cstdint>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <imgui.h>

#include <fm4setup/install_layout.h>
#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/achievement_manager.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xthread.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/immediate_drawer.h>
#include <rex/ui/overlay/achievement_notification.h>
#include <rex/ui/window.h>
#include <rex/ui/windowed_app_context.h>

#include "app/achievement_toast_art.h"
#include "app/path_text.h"

REXCVAR_DECLARE(std::string, fm4_wide_art_dir);  // the art folder (gpu\wide_art.cpp)
REXCVAR_DECLARE(bool, audio_mute);               // the SDK's

REXCVAR_DEFINE_INT32(fm4_achievement_sound_volume, 100, "FM4",
                     "The achievement pop-up's sound (achievement\\unlock.wav in the art folder, when "
                     "there is one): its volume, 0-100 (0 = silent); silent while audio_mute is on")
    .range(0, 100);
REXCVAR_DEFINE_BOOL(fm4_mute_achievements, false, "FM4",
                    "ENHANCEMENTS > MUTE ACHIEVEMENTS: no achievement pop-up and no sound (the "
                    "SDK's own pop-up neither); achievements still unlock and are recorded. Only "
                    "this pop-up: the game's own badge and level pop-ups are untouched");

#if FM4EVER_DEV_TOOLS
REXCVAR_DEFINE_INT32(fm4_debug_achievement_toast, 0, "FM4",
                     "Test aid (development build): shows the achievement pop-up every this "
                     "many seconds (at least 8) from the start, 5 times, a different achievement of the "
                     "game's each time; nothing is unlocked (0 = off)");
#endif

namespace fm4::achievement_toast {
namespace {

using Clock = std::chrono::steady_clock;

class ToastDialog;
std::mutex g_dialog_mutex;
ToastDialog* g_dialog = nullptr;  // under g_dialog_mutex: the test toast's way in without a catalog

ImTextureRef Ref(const std::unique_ptr<rex::ui::ImmediateTexture>& texture) {
  return ImTextureRef(reinterpret_cast<ImTextureID>(texture.get()));
}

// The player's own files for the pop-up, in the art folder (fm4_wide_art_dir: art\ beside the exe in
// a release, data\art\ultrawide\ in the dev tree), read again for each toast (a file dropped in shows
// on the next one). Both optional: without the logo the badge shows the drawn X, without the sound
// it is silent.
constexpr const char* kLogoFile = "achievement/badge-logo.png";
constexpr const char* kSoundFile = "achievement/unlock.wav";

std::filesystem::path ArtFile(const char* name) {
  const std::filesystem::path dir =
      fm4setup::ResolveSetting(rex::filesystem::GetExecutableFolder(), REXCVAR_GET(fm4_wide_art_dir));
  if (dir.empty()) return {};
  return (dir / name).lexically_normal();
}

#if !defined(_WIN32)
// A picture as 8-bit RGBA rows: a PNG of the art folder (kLogoFile; `path` is its full name, for the log).
bool LoadLogo(const std::filesystem::path& path, Image* out) {
  std::error_code ec;
  if (path.empty() || !std::filesystem::is_regular_file(path, ec)) return false;
  const bool ok = fm4::gpu::LoadArtImage(kLogoFile, &out->width, &out->height, &out->rgba) && out->width &&
                  out->height && out->width <= 4096 && out->height <= 4096;
  if (!ok) REXLOG_WARN("[achievement] cannot read the badge logo {}: the drawn X instead", fm4::PathText(path));
  return ok;
}

// The toast's sound through SDL (one at a time): the WAV file in memory, at the volume LoadSound gave it. Safe across
// the audio driver's restarts of SDL's audio (app/sdl_sound.h).
fm4::SdlSound g_sound;

void StopToastSound() { g_sound.Stop(); }

void PlayToastSound(const std::vector<uint8_t>& wav) {
  if (!g_sound.Play(wav.data(), wav.size())) REXLOG_WARN("[achievement] no sound: {}", SDL_GetError());
}
#else
void StopToastSound() { PlaySoundW(nullptr, nullptr, 0); }
void PlayToastSound(const std::vector<uint8_t>& wav) {
  PlaySoundW(reinterpret_cast<LPCWSTR>(wav.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

// A picture as 8-bit RGBA rows (WIC: PNG and the other formats Windows reads).
bool LoadLogo(const std::filesystem::path& path, Image* out) {
  using Microsoft::WRL::ComPtr;
  std::error_code ec;
  if (path.empty() || !std::filesystem::is_regular_file(path, ec)) return false;
  const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  bool ok = false;
  {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    UINT w = 0, h = 0;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                     WICDecodeMetadataCacheOnDemand, &decoder)) &&
        SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(factory->CreateFormatConverter(&converter)) &&
        SUCCEEDED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                        nullptr, 0.0, WICBitmapPaletteTypeCustom)) &&
        SUCCEEDED(converter->GetSize(&w, &h)) && w && h && w <= 4096 && h <= 4096) {
      out->width = w;
      out->height = h;
      out->rgba.resize(size_t(w) * h * 4);
      ok = SUCCEEDED(converter->CopyPixels(nullptr, w * 4, UINT(out->rgba.size()), out->rgba.data()));
    }
  }
  if (SUCCEEDED(com)) CoUninitialize();
  if (!ok) REXLOG_WARN("[achievement] cannot read the badge logo {}: the drawn X instead", fm4::PathText(path));
  return ok;
}
#endif

// A WAV file for PlaySound, at `volume` percent: 16-bit and 32-bit float PCM are scaled; another
// format plays as it is. Empty when the file is missing, unreadable or not a WAV.
std::vector<uint8_t> LoadSound(const std::filesystem::path& path, int volume) {
  std::error_code ec;
  if (path.empty() || !std::filesystem::is_regular_file(path, ec)) return {};
  const auto size = std::filesystem::file_size(path, ec);
  if (ec || size < 44 || size > (32u << 20)) {
    REXLOG_WARN("[achievement] the sound {} is empty or over 32 MB: not played", fm4::PathText(path));
    return {};
  }
  std::vector<uint8_t> wav(static_cast<size_t>(size));
  {
    std::ifstream in(path, std::ios::binary);
    if (!in.read(reinterpret_cast<char*>(wav.data()), std::streamsize(wav.size()))) return {};
  }
  auto u32 = [&](size_t at) {
    uint32_t v;
    std::memcpy(&v, &wav[at], 4);
    return v;
  };
  auto u16 = [&](size_t at) {
    uint16_t v;
    std::memcpy(&v, &wav[at], 2);
    return v;
  };
  if (std::memcmp(&wav[0], "RIFF", 4) != 0 || std::memcmp(&wav[8], "WAVE", 4) != 0) {
    REXLOG_WARN("[achievement] the sound {} is not a WAV file: not played", fm4::PathText(path));
    return {};
  }
  uint16_t format = 0, bits = 0;
  size_t data = 0, data_size = 0;
  for (size_t at = 12; at + 8 <= wav.size();) {
    const uint32_t chunk = u32(at + 4);
    if (std::memcmp(&wav[at], "fmt ", 4) == 0 && chunk >= 16 && at + 8 + 16 <= wav.size()) {
      format = u16(at + 8);
      bits = u16(at + 22);
      // WAVE_FORMAT_EXTENSIBLE: the sub-format's first two bytes are the format.
      if (format == 0xFFFE && chunk >= 40 && at + 8 + 26 <= wav.size()) format = u16(at + 8 + 24);
    } else if (std::memcmp(&wav[at], "data", 4) == 0) {
      data = at + 8;
      data_size = std::min<size_t>(chunk, wav.size() - data);
    }
    at += 8 + chunk + (chunk & 1);
  }
  if (!data) {
    REXLOG_WARN("[achievement] the sound {} has no data: not played", fm4::PathText(path));
    return {};
  }
  // A cut-short file: the sizes in its headers are set to what is there, so the player (PlaySound
  // reads the memory the headers describe) never reads past the end of the buffer.
  if (u32(4) > wav.size() - 8) {
    const uint32_t riff = uint32_t(wav.size() - 8);
    std::memcpy(&wav[4], &riff, 4);
  }
  if (u32(data - 4) > data_size) {
    const uint32_t fitted = uint32_t(data_size);
    std::memcpy(&wav[data - 4], &fitted, 4);
  }
  if (volume < 100) {
    const float gain = float(volume) / 100.0f;
    if (format == 1 && bits == 16) {
      for (size_t i = data; i + 2 <= data + data_size; i += 2) {
        int16_t s;
        std::memcpy(&s, &wav[i], 2);
        s = int16_t(std::lround(float(s) * gain));
        std::memcpy(&wav[i], &s, 2);
      }
    } else if (format == 3 && bits == 32) {
      for (size_t i = data; i + 4 <= data + data_size; i += 4) {
        float s;
        std::memcpy(&s, &wav[i], 4);
        s *= gain;
        std::memcpy(&wav[i], &s, 4);
      }
    } else {
      REXLOG_WARN("[achievement] the sound {} is {}-bit format {}: played at full volume (16-bit or "
                  "32-bit float PCM follows fm4_achievement_sound_volume)",
                  fm4::PathText(path), bits, format);
    }
  }
  return wav;
}

class ToastDialog final : public rex::ui::AchievementNotificationDialog {
 public:
  explicit ToastDialog(rex::ui::ImGuiDrawer* drawer)
      : AchievementNotificationDialog(drawer), handle_(std::make_shared<ToastDialog*>(this)) {
    // Nothing to show yet: out of the drawer until the first toast (UI thread).
    imgui_drawer()->RemoveDialog(this);
    std::lock_guard lock(g_dialog_mutex);
    g_dialog = this;
  }

  ~ToastDialog() override {
    if (!sound_.empty()) StopToastSound();  // its memory goes with the dialog
    *handle_ = nullptr;
    std::lock_guard lock(g_dialog_mutex);
    if (g_dialog == this) g_dialog = nullptr;
  }

  // Any thread, the guest's among them. With MUTE ACHIEVEMENTS on nothing is queued: no pop-up, no
  // sound (the unlock itself is the SDK's and is recorded all the same). The test toasts
  // (fm4_debug_achievement_toast) come this way too, so they follow the setting. This is the setting's
  // one reader, and the only way here is the SDK's achievement notification (the XAM unlock,
  // XGIUserWriteAchievements): the game's own badge and level pop-ups are drawn by its UI scenes and
  // never pass here.
  void Push(const rex::system::AchievementEvent& event) override {
    if (REXCVAR_GET(fm4_mute_achievements)) {
      REXLOG_INFO("[achievement] {:08X} '{}': no pop-up (MUTE ACHIEVEMENTS)", event.achievement.id,
                  event.achievement.label);
      return;
    }
    bool attach;
    {
      std::lock_guard lock(mutex_);
      queue_.push_back({event, ++serial_, std::nullopt});
      attach = !attach_requested_;
      attach_requested_ = true;
    }
    if (attach) {
      imgui_drawer()->window()->app_context().CallInUIThread([handle = handle_] {
        if (*handle) (*handle)->imgui_drawer()->AddDialog(*handle);
      });
    }
  }

 protected:
  void OnDraw(ImGuiIO& io) override {
    const auto now = Clock::now();
    const float display_w = io.DisplaySize.x, display_h = io.DisplaySize.y;
    const int height = HeightFor(std::max(display_w, 1.0f), std::max(display_h, 1.0f));
    Toast toast;
    float age = 0.0f;
    bool empty, play = false;
    {
      std::lock_guard lock(mutex_);
      while (!queue_.empty()) {
        // A toast's time starts once its pictures are ready.
        if (!queue_.front().shown_since) {
          if (queue_.front().serial != drawn_serial_ || height != layers_.height) {
            age = 0.0f;
            break;
          }
          queue_.front().shown_since = now;
          play = true;  // the toast pops: its sound starts
        }
        age = std::chrono::duration<float>(now - *queue_.front().shown_since).count();
        if (age < kSeconds) break;
        queue_.pop_front();
      }
      empty = queue_.empty();
      if (empty) {
        attach_requested_ = false;
      } else {
        toast = queue_.front();
      }
    }
    if (empty) {
      // The last toast is gone: its pictures go, and the dialog leaves the drawer until the next
      // Push (removing the dialog being drawn is allowed; the drawer detaches after its loop).
      if (pending_.valid()) pending_.wait();
      pending_ = {};
      if (!sound_.empty()) StopToastSound();  // a sound longer than the toast ends
      sound_.clear();
      sound_serial_ = 0;
      texture_.reset();
      layers_ = {};
      drawn_serial_ = 0;
      imgui_drawer()->RemoveDialog(this);
      return;
    }
    if (play && !sound_.empty() && sound_serial_ == toast.serial) {
      PlayToastSound(sound_);
    }
    if (display_w < 1.0f || display_h < 1.0f) return;
    if (toast.serial != drawn_serial_ || height != layers_.height) {
      if (!Prepare(toast, height)) return;  // not ready yet: nothing drawn this frame
    }
    Quad quads[kMaxQuads];
    const int count = Frame(layers_, age, display_w, display_h, quads);
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    if (!texture_) return;
    for (int i = 0; i < count; ++i) {
      const Quad& q = quads[i];
      if (q.alpha <= 0.0f) continue;
      // The layer's own coordinates to the atlas's.
      const Place& p = places_[int(q.layer)];
      const ImVec2 uv0(p.u0 + (p.u1 - p.u0) * q.u0, p.v0 + (p.v1 - p.v0) * q.v0);
      const ImVec2 uv1(p.u0 + (p.u1 - p.u0) * q.u1, p.v0 + (p.v1 - p.v0) * q.v1);
      draw->AddImage(Ref(texture_), ImVec2(q.x0, q.y0), ImVec2(q.x1, q.y1), uv0, uv1,
                     IM_COL32(255, 255, 255, int(q.alpha * 255.0f + 0.5f)));
    }
  }

 private:
  struct Toast {
    rex::system::AchievementEvent event;
    uint64_t serial = 0;
    std::optional<Clock::time_point> shown_since;
  };

  // A layer's rectangle in the atlas, as texture coordinates.
  struct Place {
    float u0 = 0.0f, v0 = 0.0f, u1 = 0.0f, v1 = 0.0f;
  };

  struct Drawn {
    Layers layers;
    Image atlas;  // the four layers in one texture (one upload: each costs the UI thread milliseconds)
    Place places[4];  // by Layer
    std::vector<uint8_t> sound;  // the WAV file at its volume, or empty
    std::string logo_note, sound_note;  // for the log
    bool text = false;
    double ms = 0.0;
  };

  // The layers side by side, each in a 1-texel apron of its border's colours, clear (so a layer
  // drawn scaled blends into nothing darker at its edges): the pill on top, below it the badge and
  // the two glyphs.
  static void Pack(Drawn& drawn) {
    const Layers& l = drawn.layers;
    const Image* images[4] = {&l.pill, &l.badge, &l.glyph[0], &l.glyph[1]};
    const uint32_t row = l.pill.height + 3;
    const uint32_t at[4][2] = {{1, 1}, {1, row}, {l.badge.width + 3, row},
                               {l.badge.width + 3 + l.glyph[0].width + 2, row}};
    Image& atlas = drawn.atlas;
    atlas.width = std::max(l.pill.width + 2, at[3][0] + l.glyph[1].width + 1);
    atlas.height = row + std::max(l.badge.height, l.glyph[0].height) + 1;
    atlas.rgba.assign(size_t(atlas.width) * atlas.height * 4, 0);
    for (int i = 0; i < 4; ++i) {
      const Image& image = *images[i];
      const int w = int(image.width), h = int(image.height);
      for (int y = -1; y <= h; ++y) {
        for (int x = -1; x <= w; ++x) {
          const int sx = std::clamp(x, 0, w - 1), sy = std::clamp(y, 0, h - 1);
          const uint8_t* s = &image.rgba[(size_t(sy) * w + sx) * 4];
          uint8_t* d = &atlas.rgba[(size_t(int(at[i][1]) + y) * atlas.width + size_t(int(at[i][0]) + x)) * 4];
          d[0] = s[0];
          d[1] = s[1];
          d[2] = s[2];
          d[3] = (x == sx && y == sy) ? s[3] : 0;
        }
      }
      drawn.places[i] = {float(at[i][0]) / float(atlas.width), float(at[i][1]) / float(atlas.height),
                         float(at[i][0] + image.width) / float(atlas.width),
                         float(at[i][1] + image.height) / float(atlas.height)};
    }
  }

  // The toast's pictures at `height` are drawn on a worker thread (some milliseconds: kept off the
  // UI thread, which presents); once they are ready their textures are made here (UI thread). True
  // when the textures are in place.
  bool Prepare(const Toast& toast, int height) {
    if (!pending_.valid() || pending_serial_ != toast.serial || pending_height_ != height) {
      if (pending_.valid()) pending_.wait();  // an older size's (the window resized): let it finish
      pending_serial_ = toast.serial;
      pending_height_ = height;
      pending_ = std::async(std::launch::async, [info = toast.event.achievement, height] {
        Drawn drawn;
        const auto start = Clock::now();
        Image logo;
        if (kBadgeGlyphs[0] == Glyph::kLogo || kBadgeGlyphs[1] == Glyph::kLogo) {
          const std::filesystem::path path = ArtFile(kLogoFile);
          drawn.logo_note = LoadLogo(path, &logo)
                                ? fmt::format("logo {} ({}x{})", fm4::PathText(path), logo.width, logo.height)
                                : fmt::format("no logo at {}: the X", fm4::PathText(path));
        }
        drawn.text = Render("ACHIEVEMENT UNLOCKED", SecondLine(info.label, info.gamerscore), height,
                            &drawn.layers, &logo);
        Pack(drawn);
        const int volume = REXCVAR_GET(fm4_achievement_sound_volume);
        const std::filesystem::path sound = ArtFile(kSoundFile);
        if (REXCVAR_GET(audio_mute) || volume <= 0) {
          drawn.sound_note = "sound off (audio_mute / fm4_achievement_sound_volume)";
        } else {
          drawn.sound = LoadSound(sound, volume);
          drawn.sound_note = drawn.sound.empty()
                                 ? fmt::format("no sound at {}", fm4::PathText(sound))
                                 : fmt::format("sound {} at {}%", fm4::PathText(sound), volume);
        }
        drawn.ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        return drawn;
      });
    }
    if (pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
    Drawn drawn = pending_.get();
    layers_ = std::move(drawn.layers);
    drawn_serial_ = toast.serial;
    if (sound_serial_ != toast.serial) {
      // A new toast's sound (not a resize's: the playing one keeps its memory).
      if (!sound_.empty()) StopToastSound();
      sound_ = std::move(drawn.sound);
      sound_serial_ = toast.serial;
    }
    const auto start = Clock::now();
    texture_ = imgui_drawer()->CreateTexture(drawn.atlas.width, drawn.atlas.height, drawn.atlas.rgba.data());
    for (int i = 0; i < 4; ++i) places_[i] = drawn.places[i];
    const auto ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    const auto& info = toast.event.achievement;
    REXLOG_INFO("[achievement] toast {:08X} '{}' ({}G): {}x{} px, drawn in {:.1f} ms (worker), textures "
                "{:.1f} ms{}; {}; {}",
                info.id, info.label, info.gamerscore, layers_.pill.width, layers_.height, drawn.ms, ms,
                drawn.text ? "" : " (no text: GDI failed)", drawn.logo_note, drawn.sound_note);
    return true;
  }

  std::mutex mutex_;
  std::deque<Toast> queue_;  // under mutex_
  uint64_t serial_ = 0;      // under mutex_

  // UI thread.
  Layers layers_;
  std::unique_ptr<rex::ui::ImmediateTexture> texture_;  // the atlas
  Place places_[4];                                     // by Layer
  uint64_t drawn_serial_ = 0;  // the toast layers_ shows (0: none)
  // The toast's sound (a WAV file in memory, PlaySound's SND_MEMORY: kept until it is stopped).
  std::vector<uint8_t> sound_;
  uint64_t sound_serial_ = 0;
  std::future<Drawn> pending_;
  uint64_t pending_serial_ = 0;
  int pending_height_ = 0;

  // The dialog is in the ImGui drawer only while a toast is queued: any dialog there makes the
  // presenter paint from the UI thread at every display refresh (SDK patches 41 / 43), where it
  // otherwise presents each guest frame once. attach_requested_ (under mutex_): toasts queued, the
  // dialog added or about to be. handle_: this dialog for the UI thread call that adds it, cleared
  // when it is destroyed.
  bool attach_requested_ = false;
  std::shared_ptr<ToastDialog*> handle_;
};

#if FM4EVER_DEV_TOOLS
void RunDebugTrigger(int seconds) {
  constexpr int kToasts = 5;
  for (int i = 0; i < kToasts; ++i) {
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    auto* kernel = REX_KERNEL_STATE();
    if (!kernel) return;
    std::vector<rex::system::AchievementInfo> list = kernel->achievements().ListAchievements();
    if (!list.empty()) {
      const auto& pick = list[size_t(i) % list.size()];
      REXLOG_INFO("[achievement] test toast {} of {}: {:08X} '{}'", i + 1, kToasts, pick.id, pick.label);
      kernel->achievements().ShowAchievementNotification(pick.id);
      continue;
    }
    // No catalog: a made-up one, straight to the dialog.
    rex::system::AchievementEvent event;
    event.achievement.label = "Test Achievement";
    event.achievement.gamerscore = 15;
    REXLOG_INFO("[achievement] test toast {} of {}: no achievements listed, a made-up one", i + 1, kToasts);
    std::lock_guard lock(g_dialog_mutex);
    if (g_dialog) g_dialog->Push(event);
  }
}
#endif

}  // namespace

std::unique_ptr<rex::ui::AchievementNotificationDialog> Create(rex::ui::ImGuiDrawer* drawer) {
  if (!drawer) return nullptr;
  return std::make_unique<ToastDialog>(drawer);
}

void StartDebugTrigger() {
#if FM4EVER_DEV_TOOLS
  const int seconds = REXCVAR_GET(fm4_debug_achievement_toast);
  if (seconds <= 0) return;
  // At least a toast's length apart, so each shows on its own.
  const int every = std::max(seconds, int(kSeconds) + 2);
  static rex::system::object_ref<rex::system::XHostThread> thread;
  thread = rex::system::object_ref<rex::system::XHostThread>(
      new rex::system::XHostThread(REX_KERNEL_STATE(), 128 * 1024, 0, [every]() {
        RunDebugTrigger(every);
        return 0;
      }));
  thread->set_name("FM4 achievement toast test");
  thread->Create();
#endif
}

}  // namespace fm4::achievement_toast
