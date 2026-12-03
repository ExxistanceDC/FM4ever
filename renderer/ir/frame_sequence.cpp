#include "ir/frame_sequence.h"

#include <charconv>
#include <cstdio>
#include <cstdlib>

namespace renderer::ir {

namespace {

// Tab-separated fields; the overlay's lines joined by '|' (the overlay's font has no '|' or tab),
// the occlusion events as draw:address (hex) joined by ','.
constexpr const char* kColumns[] = {"frame",         "aspect",        "hud_area",     "menu_scene",
                                    "side_visibility", "cut",         "present_interval",
                                    "frame_steps",   "interpolation", "swap_interval_ms",
                                    "frontbuffer",   "frontbuffer_version", "overlay", "occlusion"};

std::vector<std::string_view> Split(std::string_view text, char separator) {
  std::vector<std::string_view> parts;
  size_t at = 0;
  for (;;) {
    const size_t end = text.find(separator, at);
    parts.push_back(text.substr(at, end == std::string_view::npos ? end : end - at));
    if (end == std::string_view::npos) break;
    at = end + 1;
  }
  return parts;
}

template <typename T>
bool Number(std::string_view text, T* value, int base = 10) {
  const auto r = std::from_chars(text.data(), text.data() + text.size(), *value, base);
  return r.ec == std::errc() && r.ptr == text.data() + text.size();
}

bool Float(std::string_view text, double* value) {
  // from_chars for floating point is there (MSVC STL), but strtod keeps this portable.
  std::string copy(text);
  char* end = nullptr;
  *value = std::strtod(copy.c_str(), &end);
  return end && *end == '\0' && !copy.empty();
}

}  // namespace

std::string SequenceFramesHeader() {
  std::string line;
  for (const char* column : kColumns) {
    if (!line.empty()) line += '\t';
    line += column;
  }
  return line;
}

std::string FormatSequenceFrame(const SequenceFrame& f) {
  char head[512];
  std::snprintf(head, sizeof(head), "%llu\t%.6g\t%.6g\t%d\t%.6g\t%d\t%u\t%u\t%d\t%.4f\t%08X:%X\t%llu\t",
                (unsigned long long)f.frame, double(f.aspect), double(f.hud_area), f.menu_scene ? 1 : 0,
                double(f.side_visibility), f.cut ? 1 : 0, f.present_interval, f.frame_steps,
                0 /* interpolation */, f.swap_interval_ms, f.frontbuffer_address,
                f.frontbuffer_length, (unsigned long long)f.frontbuffer_version);
  std::string line = head;
  for (size_t i = 0; i < f.overlay.size(); ++i) {
    if (i) line += '|';
    for (char c : f.overlay[i]) line += (c == '|' || c == '\t' || c == '\n' || c == '\r') ? ' ' : c;
  }
  line += '\t';
  for (size_t i = 0; i < f.occlusion.size(); ++i) {
    char event[32];
    std::snprintf(event, sizeof(event), "%s%u:%08X", i ? "," : "", f.occlusion[i].first,
                  f.occlusion[i].second);
    line += event;
  }
  return line;
}

bool ParseSequenceFrame(std::string_view line, SequenceFrame* f) {
  while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.remove_suffix(1);
  const std::vector<std::string_view> c = Split(line, '\t');
  if (c.size() != std::size(kColumns)) return false;
  *f = {};
  double aspect = 0, hud_area = 0, side = 0;
  int menu = 0, cut = 0, interpolation = 0;
  if (!Number(c[0], &f->frame) || !Float(c[1], &aspect) || !Float(c[2], &hud_area) ||
      !Number(c[3], &menu) || !Float(c[4], &side) || !Number(c[5], &cut) ||
      !Number(c[6], &f->present_interval) || !Number(c[7], &f->frame_steps) ||
      !Number(c[8], &interpolation) || !Float(c[9], &f->swap_interval_ms) ||
      !Number(c[11], &f->frontbuffer_version)) {
    return false;
  }
  f->aspect = float(aspect);
  f->hud_area = float(hud_area);
  f->side_visibility = float(side);
  f->menu_scene = menu != 0;
  f->cut = cut != 0;
  const size_t colon = c[10].find(':');
  if (colon == std::string_view::npos || !Number(c[10].substr(0, colon), &f->frontbuffer_address, 16) ||
      !Number(c[10].substr(colon + 1), &f->frontbuffer_length, 16)) {
    return false;
  }
  if (!c[12].empty()) {
    for (std::string_view overlay_line : Split(c[12], '|')) f->overlay.emplace_back(overlay_line);
  }
  if (!c[13].empty()) {
    for (std::string_view event : Split(c[13], ',')) {
      const size_t at = event.find(':');
      uint32_t draw = 0, address = 0;
      if (at == std::string_view::npos || !Number(event.substr(0, at), &draw) ||
          !Number(event.substr(at + 1), &address, 16)) {
        return false;
      }
      f->occlusion.emplace_back(draw, address);
    }
  }
  return true;
}

std::map<std::string, std::string> ParseSequenceInfo(std::string_view text) {
  std::map<std::string, std::string> values;
  for (std::string_view line : Split(text, '\n')) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
    if (line.empty() || line.front() == '#') continue;
    const size_t equals = line.find('=');
    if (equals == std::string_view::npos) continue;
    values[std::string(line.substr(0, equals))] = std::string(line.substr(equals + 1));
  }
  return values;
}

}  // namespace renderer::ir
