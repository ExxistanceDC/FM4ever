// The rules of game\color_settings.cpp, without guest memory (unit test: game\color_settings_test.cpp).
#pragma once

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace fm4::color_settings {

// ...\ColorShaderSettings<n>[_slod].xml, any case: the settings file of one factory color.
inline bool IsColorFile(std::string_view path) {
  const size_t slash = path.find_last_of("\\/");
  if (slash != std::string_view::npos) path.remove_prefix(slash + 1);
  constexpr std::string_view kName = "colorshadersettings";
  if (path.size() <= kName.size()) return false;
  for (size_t i = 0; i < kName.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(path[i])) != kName[i]) return false;
  }
  return std::isdigit(static_cast<unsigned char>(path[kName.size()])) != 0;
}

// A car's settings as far as they matter here.
struct Settings {
  uint32_t resource = 0;
  bool loaded = false;
  bool colored = false;  // a color file is among them (known once they are loaded)
  uint32_t model = 0;    // the car's model they belong to
};

// The cars whose paint changed and whose new settings are still being read in. A change is over once they are in: the
// whole car is recorded again when the old or the new color has a file of its own, and left alone otherwise. The game has
// often let the old settings go by the time the change is seen, so what a car's parts were last recorded with is kept here;
// a car not known yet is recorded again once.
//
// The game lets the new settings go too, as soon as it has used them. Files already in memory are caught before that; files
// read from the disc (the paint shop's first custom color) came and went between two draws. So settings that are
// gone from the same model were used: the whole car is recorded again, whatever was in them.
class Pending {
 public:
  // A car's paint was changed: its settings before, and the new ones' resource.
  void Change(uint32_t car, const Settings& before, uint32_t resource, uint32_t model = 0) {
    bool shown = before.loaded ? before.colored : Known(car, model);  // what the car's parts were recorded with
    for (size_t i = 0; i < items_.size(); ++i) {
      if (items_[i].car != car) continue;
      if (items_[i].resource == resource) return;
      if (!resource && model && items_[i].model == model) return;  // the same files again: the change is still to finish
      shown = items_[i].shown || (before.loaded && before.colored);  // not finished: the parts are as before it
      Erase(i);
      break;
    }
    if (!resource && !model) Forget(car);  // another model is coming
    if (!resource || resource == before.resource) return;
    if (items_.size() >= kMost) Erase(0);
    items_.push_back({car, model, resource, shown, 0});
  }

  // The car is updated, before the frame is drawn, its settings now `now`: true when all of it has to be recorded again.
  bool Draw(uint32_t car, const Settings& now) {
    for (size_t i = 0; i < items_.size(); ++i) {
      Item& it = items_[i];
      if (it.car != car) continue;
      const bool same = now.resource == it.resource;
      const bool used = !now.resource && now.model && now.model == it.model;  // else another model: recorded by the game
      if (same && !now.loaded && ++it.draws < kMostDraws) return false;
      const bool record = used || (same && (it.shown || (now.loaded && now.colored)));
      Forget(car);
      if (same && now.loaded) Keep(car, now.model, now.colored);
      Erase(i);
      return record;
    }
    return false;
  }

  bool Empty() const { return items_.empty(); }
  size_t Size() const { return items_.size(); }

 private:
  static constexpr size_t kMost = 16;
  static constexpr int kMostDraws = 600;  // settings that never come in: not waited for longer
  struct Item {
    uint32_t car, model, resource;
    bool shown;
    int draws;
  };
  struct Seen {
    uint32_t car, model;
    bool colored;
  };
  bool Known(uint32_t car, uint32_t model) const {
    for (const Seen& s : seen_) {
      if (s.car == car && s.model == model) return s.colored;
    }
    return true;
  }
  void Forget(uint32_t car) {
    for (size_t i = seen_.size(); i-- > 0;) {
      if (seen_[i].car == car) seen_.erase(seen_.begin() + static_cast<std::ptrdiff_t>(i));
    }
  }
  void Keep(uint32_t car, uint32_t model, bool colored) {
    if (seen_.size() >= kMost) seen_.erase(seen_.begin());
    seen_.push_back({car, model, colored});
  }
  void Erase(size_t i) { items_.erase(items_.begin() + static_cast<std::ptrdiff_t>(i)); }
  std::vector<Item> items_;
  std::vector<Seen> seen_;
};

}  // namespace fm4::color_settings
