// The rules of game\rim_paint.cpp, without guest memory (unit test: game\rim_paint_test.cpp).
#pragma once

#include <cctype>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace fm4::rim_paint {

struct Colour {
  uint8_t r = 0, g = 0, b = 0;
};

// One line of a sidecar: a body colour and the rim colour that goes with it.
struct Pair {
  Colour body, rim;
};

// What a wheel asks for: the body paint itself, or a rim colour for some body colours.
struct Ask {
  bool body = false;
  std::vector<Pair> pairs;
};

// The body record holds a factory colour as its bytes / 255; a colour set with the paint shop's sliders lands between
// the bytes nearly always. A match is within a twentieth of a byte step in every channel: far over the float's own
// error, and far under the distance to the next colour.
constexpr float kMatch = 0.05f;

inline bool Matches(const Colour& c, float r, float g, float b) {
  return std::fabs(r * 255.0f - float(c.r)) <= kMatch && std::fabs(g * 255.0f - float(c.g)) <= kMatch &&
         std::fabs(b * 255.0f - float(c.b)) <= kMatch;
}

// The rim colour for a body colour, or none: the wheel's own.
inline std::optional<Colour> RimFor(const Ask& ask, float r, float g, float b) {
  for (const Pair& p : ask.pairs) {
    if (Matches(p.body, r, g, b)) return p.rim;
  }
  return std::nullopt;
}

inline std::optional<Colour> ParseHex(std::string_view s) {
  if (s.size() != 6) return std::nullopt;
  uint32_t v = 0;
  for (char c : s) {
    const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (d < 0) return std::nullopt;
    v = v * 16 + uint32_t(d);
  }
  return Colour{uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
}

// The value of `name="..."` inside one element's text, or empty.
inline std::string_view Attribute(std::string_view element, std::string_view name) {
  for (size_t at = element.find(name); at != std::string_view::npos; at = element.find(name, at + 1)) {
    const bool starts = at > 0 && std::isspace(static_cast<unsigned char>(element[at - 1]));
    const size_t quote = at + name.size() + 1;
    if (!starts || element.substr(at + name.size(), 2) != "=\"") continue;
    const size_t end = element.find('"', quote + 1);
    return end == std::string_view::npos ? std::string_view{} : element.substr(quote + 1, end - quote - 1);
  }
  return {};
}

// <RimPaint Source="body"/>, or <RimPaint> with <Paint Body="RRGGBB" Rim="RRGGBB"/> lines (unreadable lines left out).
// None: not such a file, or nothing in it to do.
inline std::optional<Ask> ParseRimPaint(std::string_view text) {
  const size_t root = text.find("<RimPaint");
  if (root == std::string_view::npos) return std::nullopt;
  Ask ask;
  ask.body = text.find("Source=\"body\"", root) != std::string_view::npos;
  if (ask.body) return ask;
  for (size_t at = text.find("<Paint", root); at != std::string_view::npos; at = text.find("<Paint", at + 1)) {
    const size_t end = text.find('>', at);
    if (end == std::string_view::npos) break;
    const std::string_view element = text.substr(at, end - at);
    const auto body = ParseHex(Attribute(element, "Body")), rim = ParseHex(Attribute(element, "Rim"));
    if (body && rim) ask.pairs.push_back({*body, *rim});
  }
  if (ask.pairs.empty()) return std::nullopt;
  return ask;
}

}  // namespace fm4::rim_paint
