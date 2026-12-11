// Unit test of the first run's INTERNAL RESOLUTION (app\first_run_pick.h): which starts are fresh, the card
// table, the screen's
// ceiling, the floor, the cost interpolation and the pick on 16:9, ultrawide, 32:9 and 16:10 screens. Built only when
// asked for, then run:
//   cmake --build out\fm4 --target fm4_first_run_pick_test
//   out\fm4\fm4_first_run_pick_test.exe   (exit code 0 = every case passed)
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "app/base_resolution_steps.h"
#include "app/first_run_pick.h"
#include "app/graphics_presets.h"

using namespace fm4::first_run;

namespace {

int g_failed = 0;

void Check(bool ok, const std::string& what) {
  if (!ok) {
    ++g_failed;
    std::printf("FAIL: %s\n", what.c_str());
  }
}

bool Near(double a, double b) { return std::abs(a - b) < 0.005; }

// INTERNAL RESOLUTION's columns per guest column at a screen's shape, as app\user_settings.cpp's RenderWidthScale
// gives them: the whole number covering the shape's width at that height, up to 4 % under it, at least the rows'.
std::function<int(int)> Columns(int width, int height) {
  const float factor = (float(width) / float(height)) / (16.0f / 9.0f);
  return [factor](int y) {
    const int x = int(std::ceil(float(y) * factor * 0.96f));
    return std::clamp(std::max(x, y), 1, 7);
  };
}

std::vector<Choice> ScreenChoices(int width, int height) {
  return Choices(MatchScale(height), Columns(width, height));
}

// With the exact scales: MATCH DISPLAY the screen's own size, 2-4 that many times 720 rows at its
// shape, across to the nearest 1/16 of 1280 (app\user_settings.cpp RenderScaleFor).
std::vector<Choice> ExactScreenChoices(int width, int height) {
  const double factor = (double(width) / double(height)) / (16.0 / 9.0);
  return ExactChoices(width, height, [factor](int setting) {
    const fm4::settings::Rows rows = fm4::settings::InternalResolutionRows(setting, true);
    const double y = double(rows.p) / double(rows.q);
    return int(std::min(std::lround(y * factor * 16.0), 112L) * 80);  // sixteenths of 1280, at most 7
  });
}

std::string Sizes(const std::vector<Choice>& choices) {
  std::string out;
  for (const Choice& c : choices) {
    out += (out.empty() ? "" : " ") + std::to_string(c.setting) + ":" + std::to_string(c.width) + "x" +
           std::to_string(c.height);
  }
  return out;
}

int CardScale(const char* name, double gb) { return GuessByCard(name, gb).scale; }

}  // namespace

int main() {
  // Which starts count as fresh (only a truly fresh install), with the settings file's keys
  // read as app\user_settings.cpp's UserConfigHasSettings reads them (a few of the keys the pages own; setup's own
  // lines are not among them).
  {
    const std::vector<const char*> owned = {"fm4_renderer_resolution_scale", "fm4_frame_rate", "fm4_aspect_ratio",
                                            "window_position", "fm4_window_monitor", "fm4_window_monitor_rect"};
    auto saved = [&owned](std::vector<std::string_view> keys) { return !fm4::presets::IsFirstRun(keys, owned); };
    const std::vector<std::string_view> no_file, setup_only = {"fm4_require_profile", "user_xuid", "user_gamertag"},
                                             older = {"fm4_frame_rate", "fm4_aspect_ratio"},
                                             quit_once = {"fm4_window_monitor", "fm4_window_monitor_rect"},
                                             with_resolution = {"fm4_renderer_resolution_scale"};
    Check(KindOfStart(saved(no_file), false) == StartKind::kGuessAndMeasure, "no settings file, no profile: fresh");
    Check(KindOfStart(saved(setup_only), false) == StartKind::kGuessAndMeasure,
          "setup's profile lines only, no profile folder yet: fresh");
    Check(KindOfStart(saved(setup_only), true) == StartKind::kMeasureOnly,
          "setup's lines and a profile (an Xbox 360 import): no guess now, measured or guessed by what comes");
    Check(KindOfStart(saved(older), false) == StartKind::kNone,
          "an older install with settings but no INTERNAL RESOLUTION: left as it is");
    Check(KindOfStart(saved(older), true) == StartKind::kNone, "an older install with a career: left as it is");
    Check(KindOfStart(saved(quit_once), true) == StartKind::kNone,
          "an install that quit once (the window's place written): left as it is");
    Check(KindOfStart(saved(with_resolution), false) == StartKind::kNone, "INTERNAL RESOLUTION saved: left as it is");
  }
  // The card table.
  {
    Check(CardScale("NVIDIA GeForce RTX 5080", 15.6) == 3, "RTX 5080: 4K");
    Check(CardScale("NVIDIA GeForce RTX 4090", 24) == 3, "RTX 4090: 4K");
    Check(CardScale("NVIDIA GeForce RTX 4070 Ti SUPER", 16) == 3, "RTX 4070 Ti SUPER: 4K");
    Check(CardScale("NVIDIA GeForce RTX 3080 Ti", 12) == 3, "RTX 3080 Ti: 4K");
    Check(CardScale("NVIDIA GeForce RTX 3080", 10) == 2, "RTX 3080: 1440p");
    Check(CardScale("NVIDIA GeForce RTX 4070", 12) == 2, "RTX 4070: 1440p");
    Check(CardScale("NVIDIA GeForce RTX 4060 Ti", 8) == 2, "RTX 4060 Ti 8 GB: 1440p");
    Check(CardScale("NVIDIA GeForce RTX 3060", 12) == 1, "RTX 3060: 720p");
    Check(CardScale("NVIDIA GeForce RTX 2060", 6) == 1, "RTX 2060: 720p");
    Check(CardScale("NVIDIA GeForce GTX 1080 Ti", 11) == 1, "GTX 1080 Ti: 720p (not in the table)");
    Check(CardScale("NVIDIA GeForce RTX 4080 Laptop GPU", 12) == 2, "RTX 4080 laptop: a class lower, 1440p");
    Check(CardScale("NVIDIA GeForce RTX 3070 Laptop GPU", 8) == 1, "RTX 3070 laptop: 720p");
    Check(CardScale("NVIDIA GeForce RTX 4080", 8) == 2, "a 4K-class card with 8 GB: 1440p by its memory");
    Check(CardScale("NVIDIA GeForce RTX 4070", 4) == 1, "a 1440p-class card with 4 GB: 720p by its memory");
    Check(CardScale("NVIDIA GeForce RTX 5090", 0) == 3, "unknown memory is not held against a card");
    Check(CardScale("AMD Radeon RX 7900 XTX", 24) == 3, "RX 7900 XTX: 4K");
    Check(CardScale("AMD Radeon RX 7900 XTX (RADV NAVI31)", 24) == 3, "RX 7900 XTX, Linux's name: 4K");
    Check(CardScale("AMD Radeon RX 9070 XT", 16) == 3, "RX 9070 XT: 4K");
    Check(CardScale("AMD Radeon RX 6950 XT", 16) == 3, "RX 6950 XT: 4K");
    Check(CardScale("AMD Radeon RX 6800 XT", 16) == 2, "RX 6800 XT: 1440p");
    Check(CardScale("AMD Radeon RX 6700 XT", 12) == 2, "RX 6700 XT: 1440p");
    Check(CardScale("AMD Radeon RX 6600", 8) == 1, "RX 6600: 720p");
    Check(CardScale("AMD Radeon RX 7600M XT", 8) == 1, "RX 7600M XT (a laptop's): 720p");
    Check(CardScale("Intel(R) Arc(TM) B580 Graphics", 12) == 1, "Intel Arc: 720p (not in the table)");
    Check(CardScale("AMD Radeon(TM) Graphics", 0.5) == 1, "an integrated GPU: 720p");
    Check(CardScale("AMD Custom GPU 0405 (RADV VANGOGH)", 1) == 1, "the Steam Deck's GPU (excluded anyway): 720p");
    Check(CardScale("llvmpipe (LLVM 17.0.6, 256 bits)", 0) == 1, "a software renderer: 720p");
    Check(CardScale("", 0) == 1, "no name: 720p");
    Check(CardScale("NVIDIA RTX 6000 Ada Generation", 48) == 1, "a workstation card not in the table: 720p");
    Check(GuessByCard("Some Unknown GPU", 16).why == "720p: a card not in the table", "the unknown card's reason");
  }
  // MATCH DISPLAY's rows by the screen's height.
  {
    Check(MatchScale(720) == 1 && MatchScale(768) == 1 && MatchScale(800) == 1, "720-800 rows: 1");
    Check(MatchScale(1080) == 2 && MatchScale(1200) == 2 && MatchScale(1440) == 2 && MatchScale(1600) == 2,
          "1080-1600 rows: 2");
    Check(MatchScale(2160) == 3 && MatchScale(2880) == 4 && MatchScale(4320) == 4 && MatchScale(0) == 1,
          "2160: 3, 2880 and up: 4, unknown: 1");
  }
  // The cost factors and their interpolation by pixel count.
  {
    Check(Near(CostFactor(1280 * 720), 1.0) && Near(CostFactor(640 * 360), 1.0), "720p and under: 1");
    Check(Near(CostFactor(2560 * 1440), 1.63) && Near(CostFactor(3840 * 1440), 2.07) &&
              Near(CostFactor(3840 * 2160), 2.42) && Near(CostFactor(5120 * 2160), 3.21) &&
              Near(CostFactor(5120 * 2880), 7.95),
          "the measured points");
    // Halfway in pixels between 720p (0.92 M) and 1440p (3.69 M): halfway between 1.00 and 1.63.
    Check(Near(CostFactor((1280 * 720 + 2560 * 1440) / 2), 1.315), "interpolated between 720p and 1440p");
    // 5120x1440 (32:9's MATCH DISPLAY, 7.37 M): two thirds of the way from 3840x1440 to 3840x2160.
    Check(Near(CostFactor(5120 * 1440), 2.07 + (2.42 - 2.07) * 2.0 / 3.0), "5120x1440 interpolated");
    Check(CostFactor(7680 * 2880) == 0 && CostFactor(7680 * 2160) == 0, "past 5120x2880: not predicted");
  }
  // The choices under the ceiling (the screen's own resolution, MATCH DISPLAY).
  {
    Check(Sizes(ScreenChoices(1920, 1080)) == "1:1280x720 0:2560x1440", "1080p: DEFAULT, MATCH DISPLAY");
    Check(Sizes(ScreenChoices(2560, 1440)) == "1:1280x720 0:2560x1440", "1440p: DEFAULT, MATCH DISPLAY");
    Check(Sizes(ScreenChoices(3840, 2160)) == "1:1280x720 2:2560x1440 0:3840x2160", "4K: DEFAULT, 1440p, MATCH DISPLAY");
    Check(Sizes(ScreenChoices(5120, 2880)) == "1:1280x720 2:2560x1440 3:3840x2160 0:5120x2880",
          "5K: DEFAULT, 1440p, 4K, MATCH DISPLAY");
    Check(Sizes(ScreenChoices(3440, 1440)) == "1:1280x720 0:3840x1440",
          "3440x1440: DEFAULT, MATCH DISPLAY (3840x1440) - never 5120x2160");
    Check(Sizes(ScreenChoices(5120, 1440)) == "1:1280x720 0:5120x1440", "32:9: DEFAULT, MATCH DISPLAY (5120x1440)");
    Check(Sizes(ScreenChoices(1920, 1200)) == "1:1280x720 0:2560x1440", "16:10 1920x1200: DEFAULT, MATCH DISPLAY");
    Check(Sizes(ScreenChoices(2560, 1600)) == "1:1280x720 0:2560x1440", "16:10 2560x1600: DEFAULT, MATCH DISPLAY");
    Check(Sizes(ScreenChoices(1280, 800)) == "1:1280x720", "1280x800: DEFAULT only");
    Check(Sizes(ScreenChoices(1366, 768)) == "1:1280x720", "1366x768: DEFAULT only");
    Check(Sizes(ScreenChoices(5120, 2160)) == "1:1280x720 2:3840x1440 0:5120x2160",
          "5120x2160 screen: DEFAULT, 3840x1440, MATCH DISPLAY (5120x2160)");
  }
  // The same screens with the exact scales: MATCH DISPLAY is the screen's size.
  {
    Check(Sizes(ExactScreenChoices(1920, 1080)) == "1:1280x720 0:1920x1080", "exact 1080p: DEFAULT, MATCH DISPLAY 1080p");
    Check(Sizes(ExactScreenChoices(2560, 1440)) == "1:1280x720 5:1920x1080 0:2560x1440", "exact 1440p: 1080 rows between");
    Check(Sizes(ExactScreenChoices(3840, 2160)) == "1:1280x720 5:1920x1080 2:2560x1440 6:3200x1800 0:3840x2160",
          "exact 4K: 1080, 1440 and 1800 rows");
    Check(Sizes(ExactScreenChoices(3440, 1440)) == "1:1280x720 5:2560x1080 0:3440x1440",
          "exact 3440x1440: 1080 rows at its shape, MATCH DISPLAY 3440x1440");
    Check(Sizes(ExactScreenChoices(1920, 1200)) == "1:1280x720 5:1760x1080 0:1920x1200", "exact 16:10 1920x1200");
    Check(Sizes(ExactScreenChoices(1280, 800)) == "1:1280x720 0:1280x800", "exact 1280x800: MATCH DISPLAY 800 rows");
    Check(Sizes(ExactScreenChoices(1280, 720)) == "1:1280x720", "exact 720p: DEFAULT only");
    Check(Sizes(ExactScreenChoices(5120, 2160)) == "1:1280x720 5:2560x1080 2:3440x1440 6:4240x1800 0:5120x2160",
          "exact 5120x2160: DEFAULT, 1080 / 1440 / 1800 rows at its shape, MATCH DISPLAY");
    Check(ExactScreenChoices(3840, 2160)[1].scale == 2 && ExactScreenChoices(3840, 2160)[3].scale == 3,
          "1080 rows a 1440-class step, 1800 rows a 2160-class one");
    Check(GuessChoice(ExactScreenChoices(3840, 2160), 2).setting == 2, "exact 4K, 1440p-class card: 1440 rows");
    Check(GuessChoice(ExactScreenChoices(1920, 1080), 2).setting == kMatchDisplay, "exact 1080p, 1440p-class card: MATCH");
    // A 4K screen, a card at 4.0 ms at 720p: 1800 rows (5.76 M pixels) fits under 10 ms where 2160 does not.
    {
      const Pick p4 = PickChoice(ExactScreenChoices(3840, 2160), 4.0, int64_t(1280) * 720);
      Check(p4.choice.height >= 1080 && p4.choice.height <= 2160, "exact 4K, 4 ms at 720p: a size between, picked: " +
                                                                    std::to_string(p4.choice.height));
    }
    Check(GuessChoice(ExactScreenChoices(1920, 1080), 1).setting == kDefault, "exact 1080p, unknown card: DEFAULT");
    // The pick at 1080p: 7 ms at 720p -> 1080p (factor ~1.45) ~10.1 ms: over, DEFAULT; 6 ms -> MATCH DISPLAY.
    Pick p = PickChoice(ExactScreenChoices(1920, 1080), 6.0, int64_t(1280) * 720);
    Check(p.choice.setting == kMatchDisplay && p.choice.height == 1080, "exact 1080p, 6 ms at 720p: MATCH DISPLAY 1080p");
  }
  // The guess: the card's class, capped by the screen.
  {
    Check(GuessChoice(ScreenChoices(3440, 1440), 3).setting == kMatchDisplay, "4K-class card, 3440x1440: MATCH DISPLAY");
    Check(GuessChoice(ScreenChoices(1920, 1080), 3).setting == kMatchDisplay, "4K-class card, 1080p: MATCH DISPLAY");
    Check(GuessChoice(ScreenChoices(3840, 2160), 3).setting == kMatchDisplay, "4K-class card, 4K: MATCH DISPLAY");
    Check(GuessChoice(ScreenChoices(3840, 2160), 2).setting == 2, "1440p-class card, 4K: 2560x1440");
    Check(GuessChoice(ScreenChoices(5120, 2880), 3).setting == 3, "4K-class card, 5K: 3840x2160, not 5K");
    Check(GuessChoice(ScreenChoices(3840, 2160), 1).setting == kDefault, "unknown card, 4K: DEFAULT");
    Check(GuessChoice(ScreenChoices(1280, 800), 3).setting == kDefault, "4K-class card, 1280x800: DEFAULT");
    // 32:9 at 2160 rows (7680x2160, past the measured sizes): the guess stays where a prediction can start.
    Check(GuessChoice(ScreenChoices(7680, 2160), 3).width == 5120, "4K-class card, 7680x2160: 5120x1440");
  }
  // The pick.
  {
    // An RTX 5080 at 3440x1440: the opening race at MATCH DISPLAY, 5.58 ms (table 1) -> MATCH DISPLAY,
    // the ceiling (not 5120x2160, 8.67 ms, which the 10 ms rule alone would take).
    const std::vector<Choice> uw = ScreenChoices(3440, 1440);
    Pick p = PickChoice(uw, 5.58, int64_t(3840) * 1440);
    Check(p.choice.setting == kMatchDisplay && Near(p.predicted_ms, 5.58), "5080 at 3440x1440: MATCH DISPLAY");
    // 4K screen, the RTX 5080 measured at 4K (6.54 ms): 4K.
    const std::vector<Choice> uhd = ScreenChoices(3840, 2160);
    p = PickChoice(uhd, 6.54, int64_t(3840) * 2160);
    Check(p.choice.setting == kMatchDisplay, "5080 at 4K: MATCH DISPLAY");
    // The same card measured at 720p (2.70 ms): predicted 4K 2.70 * 2.42 = 6.53 -> 4K.
    p = PickChoice(uhd, 2.70, int64_t(1280) * 720);
    Check(p.choice.setting == kMatchDisplay && Near(p.predicted_ms, 2.70 * 2.42), "measured at 720p, predicted 4K");
    // A slower card at 720p, 5.0 ms: 1440p 8.15 (in), 4K 12.1 (out) -> 2560x1440.
    p = PickChoice(uhd, 5.0, int64_t(1280) * 720);
    Check(p.choice.setting == 2 && Near(p.predicted_ms, 5.0 * 1.63), "5.0 ms at 720p on a 4K screen: 2560x1440");
    // Measured at 1440p (a 1440p-class guess) 7.0 ms: 4K predicted 7.0 * 2.42 / 1.63 = 10.4 -> stays 1440p.
    p = PickChoice(uhd, 7.0, int64_t(2560) * 1440);
    Check(p.choice.setting == 2, "7.0 ms at 1440p: 4K over the budget, 1440p kept");
    // 1440p measured high, 12 ms: 720p predicted 7.4 -> DEFAULT (a guess too high comes down).
    p = PickChoice(uhd, 12.0, int64_t(2560) * 1440);
    Check(p.choice.setting == kDefault && Near(p.predicted_ms, 12.0 / 1.63), "12 ms at 1440p: down to DEFAULT");
    // The floor: 720p itself over 10 ms stays DEFAULT.
    p = PickChoice(uhd, 14.0, int64_t(1280) * 720);
    Check(p.choice.setting == kDefault && Near(p.predicted_ms, 14.0), "14 ms at 720p: DEFAULT, the floor");
    Check(p.why.find("the floor") != std::string::npos, "the floor's reason");
    // Exactly at the budget counts.
    p = PickChoice(ScreenChoices(2560, 1440), 10.0 / 1.63, int64_t(1280) * 720);
    Check(p.choice.setting == kMatchDisplay, "a prediction of exactly 10 ms is in");
    // 1080p screen (MATCH DISPLAY draws 2560x1440): a card at 7 ms at 720p -> 11.4 ms -> DEFAULT.
    p = PickChoice(ScreenChoices(1920, 1080), 7.0, int64_t(1280) * 720);
    Check(p.choice.setting == kDefault, "1080p screen, 7 ms at 720p: DEFAULT");
    // 32:9 (5120x1440, interpolated 2.30): 4.0 ms at 720p -> 9.2 -> MATCH DISPLAY; 4.5 -> 10.4 -> DEFAULT.
    p = PickChoice(ScreenChoices(5120, 1440), 4.0, int64_t(1280) * 720);
    Check(p.choice.setting == kMatchDisplay, "32:9, 4.0 ms at 720p: MATCH DISPLAY by the interpolated factor");
    p = PickChoice(ScreenChoices(5120, 1440), 4.5, int64_t(1280) * 720);
    Check(p.choice.setting == kDefault, "32:9, 4.5 ms at 720p: DEFAULT");
    // 16:10 1920x1200 (MATCH DISPLAY 2560x1440): 3 ms at 720p -> 4.9 -> MATCH DISPLAY.
    p = PickChoice(ScreenChoices(1920, 1200), 3.0, int64_t(1280) * 720);
    Check(p.choice.setting == kMatchDisplay, "16:10, 3 ms at 720p: MATCH DISPLAY");
    // A 5K screen: 2.0 ms at 720p -> 4K 4.8, 5K 15.9 -> 3840x2160 (the 5K step).
    p = PickChoice(ScreenChoices(5120, 2880), 2.0, int64_t(1280) * 720);
    Check(p.choice.setting == 3 && p.choice.width == 3840, "5K screen, 2 ms at 720p: 3840x2160, 5K over the budget");
    // 7680x2160 (past the measured sizes): never picked, however fast.
    p = PickChoice(ScreenChoices(7680, 2160), 1.0, int64_t(1280) * 720);
    Check(p.choice.width == 5120 && p.why.find("past the measured") != std::string::npos,
          "7680x2160 never picked: 5120x1440");
    // Nothing measured.
    p = PickChoice(uhd, 0.0, int64_t(1280) * 720);
    Check(p.choice.setting == kDefault, "no measurement: DEFAULT");
  }
  if (g_failed) {
    std::printf("%d case(s) failed\n", g_failed);
    return 1;
  }
  std::printf("all cases passed\n");
  return 0;
}
