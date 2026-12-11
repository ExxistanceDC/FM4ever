#include "app/first_run_pick.h"
#include "app/base_resolution_steps.h"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <iterator>

namespace fm4::first_run {

namespace {

// printf into a string (the module has no library to link, for its unit test).
std::string Text(const char* format, ...) {
  char buffer[256];
  va_list args;
  va_start(args, format);
  std::vsnprintf(buffer, sizeof(buffer), format, args);
  va_end(args);
  return buffer;
}

std::string Lower(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

// The words of `text` (letters and digits; anything else separates them).
std::vector<std::string> Words(std::string_view text) {
  std::vector<std::string> words;
  std::string word;
  for (char c : text) {
    if (std::isalnum(static_cast<unsigned char>(c))) {
      word += c;
    } else if (!word.empty()) {
      words.push_back(word);
      word.clear();
    }
  }
  if (!word.empty()) words.push_back(word);
  return words;
}

bool Has(const std::vector<std::string>& words, std::string_view word) {
  return std::find(words.begin(), words.end(), word) != words.end();
}

// A model number: the four digits after `prefix` ("rtx", "rx") in a lower-case name, and the text after them.
struct Model {
  int number = 0;
  std::string rest;
};
bool FindModel(std::string_view name, std::string_view prefix, Model* model) {
  for (size_t at = name.find(prefix); at != std::string_view::npos; at = name.find(prefix, at + 1)) {
    // A word of its own: "rtx", not the end of another.
    if (at > 0 && std::isalnum(static_cast<unsigned char>(name[at - 1]))) continue;
    size_t i = at + prefix.size();
    while (i < name.size() && name[i] == ' ') ++i;
    const size_t start = i;
    while (i < name.size() && std::isdigit(static_cast<unsigned char>(name[i]))) ++i;
    if (i - start != 4) continue;
    model->number = std::stoi(std::string(name.substr(start, 4)));
    model->rest = std::string(name.substr(i));
    return true;
  }
  return false;
}

// The card table: a small, rough one - the opening race's measurement corrects it. The class is what the
// card's desktop model keeps at 60 with room in the opening race, judged from the RTX 5080's measured GPU time
// (4.4 ms at 1440p, 6.5 ms at 4K) and the cards' usual relative speed: 4K for cards
// at about half the 5080's speed or more (about 12 ms at 4K), 1440p for about 40 % (about 11 ms at 1440p), the rest
// 720p. 1 = 720p, 2 = 1440p, 3 = 4K.
int NvidiaClass(int number, const std::vector<std::string>& words) {
  const int generation = number / 1000, level = number % 1000;  // 4070 -> 4, 70
  if (generation < 2 || generation > 5 || level < 50 || level > 90 || level % 10) return 0;
  const bool ti = Has(words, "ti"), super = Has(words, "super");
  if ((generation >= 3 && level == 90) || (generation >= 4 && level == 80) || (generation == 3 && level == 80 && ti) ||
      (generation >= 4 && level == 70 && (ti || super)) || (generation == 5 && level == 70)) {
    return 3;  // 3080 Ti, 3090, 4070 Ti / SUPER, 4080, 4090, 5070, 5070 Ti, 5080, 5090
  }
  if ((generation >= 3 && level >= 70) || (generation == 2 && level == 80) || (generation >= 3 && level == 60 && ti) ||
      (generation == 5 && level == 60)) {
    return 2;  // 2080, 3060 Ti, 3070, 3080, 4060 Ti, 4070, 5060, 5060 Ti
  }
  return 1;
}

int AmdClass(int number, const std::vector<std::string>& words) {
  const bool xt = Has(words, "xt") || Has(words, "xtx");
  if (number >= 9000 && number < 10000) {  // RDNA 4: 9070, 9060
    const int level = number % 100;
    if (level == 70) return 3;
    return level == 60 && xt ? 2 : 1;
  }
  const int generation = number / 1000, level = (number / 100) % 10;  // 6950 -> 6, 9
  if (generation < 5 || generation > 7) return 0;
  if (generation >= 6 && level == 9) return 3;  // 6900 XT, 6950 XT, 7900 GRE / XT / XTX
  if (generation >= 6 && level == 8) return 2;  // 6800 (XT), 7800 XT
  if ((generation == 7 && level == 7) || (generation == 6 && level == 7 && xt)) return 2;  // 6700 XT, 6750 XT, 7700
  return 1;
}

const char* ClassName(int scale) { return scale >= 3 ? "4K" : scale == 2 ? "1440p" : "720p"; }

// Measured GPU time over 1280x720's, paced at FRAME RATE 60, opening race (first 10
// s, RTX 5080). From 3840x2160's pixels up the game's MSAA is left out, which is in
// these numbers. 5120x2880 is a step not looked into: nothing is predicted past it.
struct Point {
  int64_t pixels;
  double factor;
};
constexpr Point kCost[] = {
    {1280 * 720, 1.00},   // 2.70 ms
    {2560 * 1440, 1.63},  // 4.40 ms
    {3840 * 1440, 2.07},  // 5.58 ms (MATCH DISPLAY on a 3440x1440 screen)
    {3840 * 2160, 2.42},  // 6.54 ms
    {5120 * 2160, 3.21},  // 8.67 ms (scale 3 on a 3440x1440 screen)
    {5120 * 2880, 7.95},  // 21.46 ms
};

std::string SizeText(const Choice& c) { return Text("%dx%d", c.width, c.height); }

}  // namespace

CardGuess GuessByCard(std::string_view name, double memory_gb) {
  const std::string lower = Lower(name);
  Model model;
  int scale = 0;
  if (FindModel(lower, "rtx", &model)) {
    scale = NvidiaClass(model.number, Words(model.rest));
  } else if (FindModel(lower, "rx", &model)) {
    scale = AmdClass(model.number, Words(model.rest));
  }
  if (!scale) return {1, "720p: a card not in the table"};
  std::string why = Text("%s-class card", ClassName(scale));
  // A laptop's GPU (NVIDIA's "Laptop GPU", AMD's "M" models): slower than the desktop card of its name, and maybe on
  // battery - a class lower.
  const std::vector<std::string> words = Words(model.rest);
  const bool laptop = Has(words, "laptop") || Has(words, "mobile") || (!model.rest.empty() && model.rest[0] == 'm');
  if (laptop && scale > 1) {
    --scale;
    why += Text(", a laptop's: %s", ClassName(scale));
  }
  // Video memory a class needs (4K's targets and textures): 10 GB for 4K, 6 GB for 1440p. Unknown memory (0) is not
  // held against the card.
  if (memory_gb > 0) {
    const int by_memory = memory_gb >= 9.5 ? 3 : memory_gb >= 5.5 ? 2 : 1;
    if (by_memory < scale) {
      scale = by_memory;
      why += Text(", %.0f GB of video memory: %s", memory_gb, ClassName(scale));
    }
  }
  return {scale, why};
}

StartKind KindOfStart(bool settings_saved, bool profile_exists) {
  if (settings_saved) return StartKind::kNone;
  return profile_exists ? StartKind::kMeasureOnly : StartKind::kGuessAndMeasure;
}

int MatchScale(int height) { return height > 0 ? std::clamp((height + 360) / 720, 1, 4) : 1; }

double CostFactor(int64_t pixels) {
  if (pixels <= kCost[0].pixels) return kCost[0].factor;
  for (size_t i = 1; i < std::size(kCost); ++i) {
    if (pixels <= kCost[i].pixels) {
      const Point& a = kCost[i - 1];
      const Point& b = kCost[i];
      const double t = double(pixels - a.pixels) / double(b.pixels - a.pixels);
      return a.factor + (b.factor - a.factor) * t;
    }
  }
  return 0.0;
}

std::vector<Choice> Choices(int match_scale, const std::function<int(int scale)>& columns) {
  std::vector<Choice> choices;
  choices.push_back({kDefault, 1, 1280, 720});  // DEFAULT: 1280x720 whatever the shape
  match_scale = std::clamp(match_scale, 1, 4);
  for (int scale = 2; scale < match_scale; ++scale) {
    choices.push_back({scale, scale, 1280 * columns(scale), 720 * scale});
  }
  if (match_scale >= 2) choices.push_back({kMatchDisplay, match_scale, 1280 * columns(match_scale), 720 * match_scale});
  return choices;
}

std::vector<Choice> ExactChoices(int match_width, int match_height, const std::function<int(int setting)>& width_at) {
  std::vector<Choice> choices;
  choices.push_back({kDefault, 1, 1280, 720});
  // The sizes in rows' order (1080, 1440, 1800, 2160, 2880: settings 5, 2, 6, 3, 4; base_resolution_steps.h), those
  // under the screen's rows; 1080 counts as a 1440-class guess, 1800 as a 2160-class one.
  for (const int setting : settings::InternalResolutionOrder(true)) {
    if (setting < 2) continue;
    const settings::Rows rows = settings::InternalResolutionRows(setting, true);
    const int height = int(720 * rows.p / rows.q);
    if (height >= match_height) break;
    choices.push_back({setting, int((rows.p + rows.q - 1) / rows.q), width_at(setting), height});
  }
  if (int64_t(match_width) * match_height > int64_t(1280) * 720) {
    choices.push_back({kMatchDisplay, MatchScale(match_height), match_width, match_height});
  }
  return choices;
}

Choice GuessChoice(const std::vector<Choice>& choices, int card_scale) {
  Choice guess = choices.empty() ? Choice{} : choices.front();
  for (const Choice& c : choices) {
    if (c.scale <= card_scale && CostFactor(c.pixels()) > 0) guess = c;
  }
  return guess;
}

Pick PickChoice(const std::vector<Choice>& choices, double measured_ms, int64_t measured_pixels) {
  Pick pick;
  if (!choices.empty()) pick.choice = choices.front();
  const double base = CostFactor(measured_pixels);
  if (choices.empty() || measured_ms <= 0 || base <= 0) {
    pick.why = "nothing measured: DEFAULT";
    return pick;
  }
  const Choice* best = nullptr;
  double best_ms = 0;
  const Choice* over = nullptr;  // the next one up, over the budget
  double over_ms = 0;
  for (const Choice& c : choices) {
    const double factor = CostFactor(c.pixels());
    if (factor <= 0) {
      if (!over) {
        over = &c;
        over_ms = 0;
      }
      continue;
    }
    const double predicted = measured_ms * factor / base;
    if (predicted <= kBudgetMs) {
      best = &c;
      best_ms = predicted;
      over = nullptr;
    } else if (!over) {
      over = &c;
      over_ms = predicted;
    }
  }
  if (!best) {
    pick.predicted_ms = measured_ms * CostFactor(pick.choice.pixels()) / base;
    pick.why = Text("DEFAULT, the floor: even %s is predicted at %.1f ms, over %.0f", SizeText(pick.choice).c_str(),
                    pick.predicted_ms, kBudgetMs);
    return pick;
  }
  pick.choice = *best;
  pick.predicted_ms = best_ms;
  if (!over) {
    pick.why = Text("the screen's own resolution (the ceiling), predicted within %.0f ms", kBudgetMs);
  } else if (over_ms > 0) {
    pick.why = Text("the highest within %.0f ms; %s is predicted at %.1f ms", kBudgetMs, SizeText(*over).c_str(),
                    over_ms);
  } else {
    pick.why = Text("the highest within %.0f ms; %s is past the measured sizes", kBudgetMs, SizeText(*over).c_str());
  }
  return pick;
}

}  // namespace fm4::first_run
