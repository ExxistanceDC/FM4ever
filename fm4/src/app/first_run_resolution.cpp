// A new install's INTERNAL RESOLUTION picked from the graphics card; see first_run_resolution.h.
#include "app/first_run_resolution.h"
#include "app/dev_tools.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <rex/ui/d3d12/d3d12_provider.h>
#endif
#if FM4_RENDERER_HAS_VULKAN
#include <rex/ui/vulkan/provider.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <string>
#include <vector>

#include <fmt/format.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/system/interfaces/graphics.h>

#include "app/first_run_pick.h"
#include "app/graphics_presets.h"
#include "app/system_info.h"
#include "app/user_settings.h"
#include "game/aspect.h"
#include "gpu/render_rate.h"
#include "gpu/shadow_capture.h"

REXCVAR_DECLARE(int32_t, fm4_renderer_resolution_scale);  // gpu\shadow_capture.cpp
REXCVAR_DECLARE(int32_t, fm4_renderer_upscaler);

FM4_DEV_CVAR_INT32(fm4_debug_first_run_guess, 0, "FM4",
                   "Test aid: a new install's opening race starts at this many times 720 rows (1-4, at most "
                   "the screen's) instead of the graphics card's guess; 0 = the card's");

namespace fm4::first_run {
namespace {

using Clock = std::chrono::steady_clock;

constexpr const char* kKey = "fm4_renderer_resolution_scale";
// The measurement (4): from the opening race's loading screen leaving, the first
// 10 s - the start with the whole field on screen, the heaviest part of the race and the window the cost factors and
// the 10 ms budget were measured with (its 40-s average is lighter, 0.88-1.00x of it). The first 30 frames (half a
// second) are left out: the first frames after a loading screen carry its last work.
constexpr int kSkipFrames = 30;
constexpr double kWindowSeconds = 10.0;
constexpr int kMinFrames = 120;  // fewer in 10 s (under 12 a second): no measurement worth a pick

enum State : int { kOff, kWaitRace, kMeasuring, kPending, kDone };
std::atomic<int> g_state{kOff};

std::filesystem::path g_profile;  // the signed-in profile's folder (SetProfileFolder)

// Set by Start before the state leaves kOff, read-only after.
std::vector<Choice> g_choices;
Choice g_guess;       // what the opening race is drawn at
Choice g_card_guess;  // the card's guess (the same as g_guess but when a profile was there already)
std::string g_card;   // the card and why its guess, for the log

// GPU thread only.
int g_skipped = 0;
int g_frames = 0;
double g_sum_ms = 0;
int64_t g_pixels = 0;  // the pixels the race is drawn at (fm4::gpu::InternalResolutionPixels)
Clock::time_point g_since;
Pick g_pick;

std::string ChoiceName(const Choice& c) {
  const std::string size = fmt::format("{} X {}", c.width, c.height);
  if (c.setting == kMatchDisplay) return "MATCH DISPLAY (" + size + ")";
  if (c.setting == kDefault) return "DEFAULT (" + size + ")";
  return size;
}

struct Card {
  std::string name;
  double memory_gb = 0;
};

// The graphics card the renderer's device is on: its name and video memory (its largest device-local heap on
// Vulkan), as the log's start-up summary reads them.
Card ReadCard(rex::system::IGraphicsSystem* graphics) {
  rex::ui::GraphicsProvider* provider = graphics ? graphics->provider() : nullptr;
#if defined(_WIN32)
  if (auto* d3d12 = dynamic_cast<rex::ui::d3d12::D3D12Provider*>(provider); d3d12 && d3d12->GetDevice()) {
    const LUID luid = d3d12->GetDevice()->GetAdapterLuid();
    const system_info::Adapter a = system_info::AdapterByLuid(luid.LowPart, luid.HighPart);
    if (a.found) return {a.name, a.video_memory_gb};
  }
#endif
#if FM4_RENDERER_HAS_VULKAN
  if (auto* vulkan = dynamic_cast<rex::ui::vulkan::VulkanProvider*>(provider); vulkan && vulkan->vulkan_device()) {
    const rex::ui::vulkan::VulkanDevice& device = *vulkan->vulkan_device();
    Card card;
    card.name = device.properties().deviceName;
    const auto& functions = device.vulkan_instance()->functions();
    if (functions.vkGetPhysicalDeviceMemoryProperties) {
      VkPhysicalDeviceMemoryProperties memory{};
      functions.vkGetPhysicalDeviceMemoryProperties(device.physical_device(), &memory);
      VkDeviceSize heap = 0;
      for (uint32_t i = 0; i < memory.memoryHeapCount; ++i) {
        if (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) heap = std::max(heap, memory.memoryHeaps[i].size);
      }
      card.memory_gb = double(heap) / double(1ull << 30);
    }
    return card;
  }
#endif
  (void)provider;
  return {};
}

// Saved without changing the drawing (the setting keeps the guess until the race is left).
void SaveOnly(const Choice& c) { settings::SaveValue(kKey, std::to_string(c.setting), false); }

// GPU thread: the measurement done.
void Finish(Clock::time_point now) {
  const double seconds = std::chrono::duration<double>(now - g_since).count();
  const double mean = g_frames ? g_sum_ms / g_frames : 0.0;
  if (REXCVAR_GET(fm4_renderer_resolution_scale) != g_guess.setting) {
    g_state = kDone;
    REXLOG_INFO("[first run] INTERNAL RESOLUTION was changed during the opening race: left as it is, nothing saved");
    return;
  }
  if (g_frames < kMinFrames || mean <= 0) {
    g_state = kDone;
    SaveOnly(g_guess);
    REXLOG_INFO("[first run] INTERNAL RESOLUTION: no GPU time measured in the opening race ({} frames, {:.3f} ms): "
                "{} kept and saved",
                g_frames, mean, ChoiceName(g_guess));
    return;
  }
  const int64_t pixels = g_pixels;
  if (CostFactor(pixels) <= 0) {
    // Drawn past the measured sizes (fm4.toml's MATCH DISPLAY on a very large screen, a profile already there): no
    // prediction from it, so the card's guess.
    g_pick = {g_card_guess, 0.0, "the race was drawn past the measured sizes: the card's guess"};
  } else {
    g_pick = PickChoice(g_choices, mean, pixels);
  }
  SaveOnly(g_pick.choice);
  g_state = kPending;
  REXLOG_INFO("[first run] INTERNAL RESOLUTION: the opening race at {} ({}) took {:.2f} ms of GPU time a frame "
              "({} frames over {:.1f} s); picked {}, predicted {:.1f} ms: {}. Saved; {}",
              ChoiceName(g_guess), g_card, mean, g_frames, seconds, ChoiceName(g_pick.choice), g_pick.predicted_ms,
              g_pick.why,
              g_pick.choice.setting == g_guess.setting ? "the race already runs at it"
                                                        : "applied when the race is left, never mid-race");
}

// GPU thread: the pick applied once the race is left (its world gone, or a loading screen up), unless the setting
// was changed meanwhile.
void Apply(const char* when) {
  g_state = kDone;
  if (g_pick.choice.setting == g_guess.setting) return;
  if (REXCVAR_GET(fm4_renderer_resolution_scale) != g_guess.setting) {
    REXLOG_INFO("[first run] INTERNAL RESOLUTION was changed since the opening race: the pick is not applied");
    return;
  }
  settings::SaveValue(kKey, std::to_string(g_pick.choice.setting), true);
  REXLOG_INFO("[first run] INTERNAL RESOLUTION {} applied ({})", ChoiceName(g_pick.choice), when);
}

}  // namespace

void SetProfileFolder(const std::filesystem::path& folder) { g_profile = folder; }

void Start(rex::system::IGraphicsSystem* graphics) {
  // Only a truly fresh install: an install that has run - any page saved, or the window's
  // place, which every normal quit writes - keeps what it has, INTERNAL RESOLUTION or not, and is never written to.
  if (!settings::UserConfigInUse() || settings::UserConfigHasSettings()) return;
  std::error_code ec;
  const bool profile_exists = !g_profile.empty() && std::filesystem::exists(g_profile / "00000001", ec);
  const StartKind kind = KindOfStart(false, profile_exists);
#if !defined(_WIN32)
  // A Steam Deck's first run starts on PRESET STEAM DECK, its INTERNAL RESOLUTION among its settings.
  if (presets::IsSteamDeck(std::filesystem::path(presets::kDmiDir))) return;
#endif
  if (rex::cvar::GetFlagByName("fm4_renderer_present") != "true") return;  // nothing to measure with
  const rex::cvar::Source source = rex::cvar::GetFlagSource(kKey);
  if (source == rex::cvar::Source::kCommandLine || source == rex::cvar::Source::kEnvironment) {
    REXLOG_INFO("[first run] INTERNAL RESOLUTION is set by this run: no first-run pick");
    return;
  }
  if (REXCVAR_GET(fm4_renderer_upscaler) != 0) {
    REXLOG_INFO("[first run] UPSCALING is on (the resolution follows the display): no first-run pick");
    return;
  }
  int width = 0, height = 0;
  settings::DisplaySize(&width, &height);
  if (!height) height = int(settings::DisplayRenderScale()) * 720;
  const float factor = fm4::aspect::Factor();
  if (settings::ExactScales()) {
    // The sizes INTERNAL RESOLUTION really draws at the screen's shape.
    const settings::RenderScale match = settings::RenderScaleFor(kMatchDisplay);
    g_choices = ExactChoices(int(match.x.Host(1280)), int(match.y.Host(720)),
                             [](int scale) { return int(settings::SettingRenderScale(scale).x.Host(1280)); });
  } else {
    g_choices = Choices(MatchScale(height),
                        [factor](int scale) { return int(settings::RenderWidthScale(uint32_t(scale), factor)); });
  }
  const Card card = ReadCard(graphics);
  const CardGuess by_card = GuessByCard(card.name, card.memory_gb);
  g_card = card.name.empty() ? std::string("no card name read: ") + by_card.why
                             : fmt::format("{}, {:.0f} GB: {}", card.name, card.memory_gb, by_card.why);
  int scale = by_card.scale;
  if (const int forced = REXCVAR_GET(fm4_debug_first_run_guess); forced > 0) {
    scale = std::clamp(forced, 1, 4);
    g_card += fmt::format("; test aid fm4_debug_first_run_guess {}", scale);
  }
  g_card_guess = GuessChoice(g_choices, scale);
  if (kind == StartKind::kGuessAndMeasure) {
    g_guess = g_card_guess;
    rex::cvar::SetFlagByName(kKey, std::to_string(g_guess.setting));
    g_state = kWaitRace;
    REXLOG_INFO("[first run] a fresh install (no settings saved, no profile yet): {} for the opening race ({}; at "
                "most the screen's {}x{}), then picked from its GPU time",
                ChoiceName(g_guess), g_card, width, height);
    return;
  }
  // A profile is there already (setup's Xbox 360 import, or a first start cut short before its opening race): this
  // run keeps fm4.toml's value; the game shows which it is.
  const int setting = REXCVAR_GET(fm4_renderer_resolution_scale);
  const settings::RenderScale now = settings::SettingRenderScale(setting);
  // (With the exact scales a rational one: its card class by its whole rows, at least 1.)
  g_guess = {setting, int(std::max(now.y.floor(), 1u)), int(now.x.Host(1280)), int(now.y.Host(720))};
  g_state = kWaitRace;
  REXLOG_INFO("[first run] a fresh install's settings with a profile already there: INTERNAL RESOLUTION stays {} for "
              "now; measured if the opening race comes, {} ({}) saved if the mode select comes first",
              ChoiceName(g_guess), ChoiceName(g_card_guess), g_card);
}

void OnFrame(double gpu_ms) {
  const int state = g_state.load(std::memory_order_acquire);
  if (state == kOff || state == kDone) return;
  const int32_t mode = fm4::gpu::GameWorldMode();
  const bool world = mode >= 0, loading = fm4::aspect::LoadingScreenUp();
  const Clock::time_point now = Clock::now();
  switch (state) {
    case kWaitRace:
      // The race is up: its world made and its loading screen gone (the opening race; a career's mode select comes
      // first and ends this in OnModeSelect). Not a replay's or photo mode's world.
      if (!world || loading || mode == 4 || mode == 5) return;
      g_skipped = g_frames = 0;
      g_sum_ms = 0;
      g_pixels = fm4::gpu::InternalResolutionPixels();
      {
        int expected = kWaitRace;  // (the mode select may have ended it meanwhile)
        if (!g_state.compare_exchange_strong(expected, kMeasuring)) return;
      }
      REXLOG_INFO("[first run] the opening race is up: its GPU time measured for {:.0f} s", kWindowSeconds);
      return;
    case kMeasuring:
      if (!world) {
        g_state = kDone;
        REXLOG_INFO("[first run] the opening race was left before its GPU time was measured: nothing saved (the next "
                    "start tries again)");
        return;
      }
      if (loading) {  // the race restarted: measured again once it is back
        g_state = kWaitRace;
        return;
      }
      if (fm4::gpu::InternalResolutionPixels() != g_pixels) {
        g_state = kDone;
        REXLOG_INFO("[first run] the resolution changed during the opening race: left as it is, nothing saved");
        return;
      }
      if (mode == 5) return;  // photo mode: not the race's drawing
      if (g_skipped < kSkipFrames) {
        if (++g_skipped == kSkipFrames) g_since = now;
        return;
      }
      g_sum_ms += gpu_ms;
      ++g_frames;
      if (std::chrono::duration<double>(now - g_since).count() >= kWindowSeconds) Finish(now);
      return;
    case kPending:
      if (!world) {
        Apply("the race's world is gone");
      } else if (loading) {
        Apply("at the loading screen");
      }
      return;
    default:
      return;
  }
}

void OnModeSelect() {
  // (After the opening race the GPU thread applies the pick as the race's world goes, before any menu.)
  if (g_state.load(std::memory_order_acquire) != kWaitRace) return;
  int expected = kWaitRace;
  if (!g_state.compare_exchange_strong(expected, kDone)) return;
  // A fresh install whose profile has a career (setup's Xbox 360 import): the card's guess, unmeasured, saved and
  // applied here in the menus (no race is up).
  const bool change = REXCVAR_GET(fm4_renderer_resolution_scale) != g_card_guess.setting;
  settings::SaveValue(kKey, std::to_string(g_card_guess.setting), change);
  REXLOG_INFO("[first run] the mode select came before any race (a profile with a career: no opening race): "
              "INTERNAL RESOLUTION {} saved as guessed ({}){}",
              ChoiceName(g_card_guess), g_card, change ? ", applied now" : "");
}

}  // namespace fm4::first_run
