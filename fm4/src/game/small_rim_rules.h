// The rules of game\small_rim.cpp, without guest memory (unit test: game\small_rim_test.cpp).
#pragma once

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace fm4::small_rim {

inline std::string Lower(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = char(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

// A shop rim is fitted when the configuration's wheel is not the car's stock wheel; a car that asks for this hook has
// its stock wheel named as the car (every port that ships the marker).
inline bool ShopRimFitted(std::string_view car, std::string_view wheel) {
  return !car.empty() && !wheel.empty() && Lower(car) != Lower(wheel);
}

// The car's SmallRim.xml (loose, Media\Wheels\<car>\SmallRim.xml beside a package's zip): <SmallRim> with one
//   <Rim Name="<shop rim MediaName>" Depth="<factor>"/>
// per shop rim whose face stands out past the car's tyre. {lower-case rim name: factor}, factors in (0.5, 1) kept;
// nullopt when the text is not a SmallRim file.
inline std::optional<std::unordered_map<std::string, float>> ParseSmallRim(std::string_view text) {
  const size_t root = text.find("<SmallRim");
  if (root == std::string_view::npos) return std::nullopt;
  std::unordered_map<std::string, float> out;
  size_t at = root;
  while ((at = text.find("<Rim ", at)) != std::string_view::npos) {
    const size_t end = text.find('>', at);
    if (end == std::string_view::npos) break;
    const std::string_view tag = text.substr(at, end - at);
    auto attr = [&](std::string_view key) -> std::string {
      const std::string k = std::string(key) + "=\"";
      const size_t a = tag.find(k);
      if (a == std::string_view::npos) return {};
      const size_t b = tag.find('"', a + k.size());
      return b == std::string_view::npos ? std::string() : std::string(tag.substr(a + k.size(), b - a - k.size()));
    };
    const std::string name = attr("Name"), depth = attr("Depth");
    char* stop = nullptr;
    const float f = depth.empty() ? 0.0f : std::strtof(depth.c_str(), &stop);
    if (!name.empty() && stop && *stop == '\0' && f > 0.5f && f < 1.0f) out[Lower(name)] = f;
    at = end;
  }
  return out;
}

// The wheel's sizing block after sub_828F8858, for a shop rim scaled to `depth` in x alone: the wheel's x scale (+0x10)
// times depth; the LOD0 tyre's x scale is +0x10 x +0x50 and its x offset +0x54 / +0x50 (sub_823170B8, 823171EC-82317208,
// its matrix at 82317604), so +0x50 and +0x54 are divided by depth to keep the tyre where it was; the tyre shader's
// c120.z (1 / (+0x50 x +0x10), sub_823165B8) keeps its value too.
struct Block {
  float x_scale, tyre_width, tyre_offset;  // +0x10, +0x50, +0x54
};
inline Block WithDepth(Block b, float depth) {
  return {b.x_scale * depth, b.tyre_width / depth, b.tyre_offset / depth};
}

// FM4's rim-size morph weight for a rim diameter in metres, as sub_823165B8 computes it before its clamp to [0, 1]
// ((inches - 14) / 10). The hook writes it only below 0, the case the clamp turns into 0.
inline std::optional<float> WeightBelow14(float rim_diameter_m) {
  if (!(rim_diameter_m > 0.0f)) return std::nullopt;
  const float w = (rim_diameter_m - 0.3556f) * 3.937008f;
  if (!(w < 0.0f)) return std::nullopt;
  return w < -1.0f ? -1.0f : w;
}

// sub_823165B8's tenth argument is one wheel's sizing block, model + 0x3570 + wheel * 0x60 (sub_823170B8, 823178CC-
// 823178E8): true when `block` is one of `model`'s four.
inline bool BlockOfModel(uint32_t block, uint32_t model) {
  constexpr uint32_t kBlocks = 0x3570, kStride = 0x60;
  if (block < model + kBlocks) return false;
  const uint32_t d = block - model - kBlocks;
  return d < 4 * kStride && d % kStride == 0;
}

}  // namespace fm4::small_rim
