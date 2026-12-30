// The wheel-in-arch fix's rules (game\wheel_fix.cpp): which cars, which axle, how far, and the offset in the
// world for one drawn wheel. Header-only and free of the guest memory so a test can check it
// (game\wheel_fix_test.cpp).
//
// Eight of FM4's car bodies have arches modeled off the axles the physics stands on (an original-game
// fault). Measured on each car's own body, every LOD: the arch opening against the wheel center FM4 draws
// at (the physics': half its wheelbase either side of its reference point). The physics is right (the real
// cars' wheelbases), so only the drawn wheels, tires and brakes move, along the car, by these amounts.
#pragma once

#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace fm4::wheel_fix {

// Per axle: meters the drawn wheels move toward the car's back (negative: toward its front); 0 leaves the axle alone.
struct Entry {
  const char* media;  // Data_Car.MediaName
  float front_back_m;
  float rear_back_m;
};

// Measured for FM4ever (5 and 5.3), rounded to the millimeter.
inline constexpr Entry kEntries[] = {
    {"VW_GolfR32_03", 0.020f, 0.0f},         // the front wheel 19.9 mm ahead of its arch
    {"SEA_LeonCupraR_03", 0.019f, 0.0f},     // the same platform: 18.9 mm ahead
    {"HYU_TuscaniElisa_03", 0.0f, -0.023f},  // the rear wheel 22.8 mm behind its arch
    {"SCI_tC_05", 0.0f, 0.023f},             // the rear wheel 23.5 mm ahead of its arch
    {"SUZ_Liana_02", 0.0f, -0.014f},         // the rear wheel 14.1 mm behind its arch
    {"TOY_YarisS_08", 0.0f, -0.012f},        // the rear wheel 11.5 mm behind its arch
    {"AST_DBS_09", -0.015f, -0.013f},        // both wheels behind their arches: front 14-15 mm, rear 12-13 mm
    {"VW_BoraVR6_03", 0.009f, -0.009f},      // front 9-10 mm ahead, rear 9-11 mm behind
};

inline bool SameName(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
  }
  return true;
}

// The car's entry (any case), or nullptr.
inline const Entry* Find(std::string_view media) {
  for (const Entry& e : kEntries) {
    if (SameName(media, e.media)) return &e;
  }
  return nullptr;
}

// The log's words for an entry: "front drawn 20 mm back", "front drawn 15 mm forward, rear drawn 13 mm forward".
inline std::string Describe(const Entry& e) {
  auto axle = [](const char* name, float back_m) {
    const int mm = int(std::lround(std::fabs(back_m) * 1000.0f));
    return std::string(name) + " drawn " + std::to_string(mm) + " mm " + (back_m >= 0.0f ? "back" : "forward");
  };
  std::string out;
  if (e.front_back_m != 0.0f) out = axle("front", e.front_back_m);
  if (e.rear_back_m != 0.0f) out += (out.empty() ? "" : ", ") + axle("rear", e.rear_back_m);
  return out;
}

struct Vec {
  float x = 0, y = 0, z = 0;
};

inline Vec Sub(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline float Dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

// The world offset for one drawn wheel at `wheel` (its matrix's translation), the car's body at `origin` with its
// model z axis `body_z` (the body world matrix's third row; FM4's car model has its front at -z): the entry's distance
// for the wheel's axle (ahead of the body's origin = the front) along +z, or nothing when that axle stays.
inline std::optional<Vec> Offset(const Entry& e, Vec origin, Vec body_z, Vec wheel) {
  const float len = std::sqrt(Dot(body_z, body_z));
  if (!(len > 1e-6f) || !std::isfinite(len)) return std::nullopt;
  const Vec z{body_z.x / len, body_z.y / len, body_z.z / len};
  const float along = Dot(Sub(wheel, origin), z);  // < 0: ahead of the origin
  if (!std::isfinite(along) || std::fabs(along) < 0.3f || std::fabs(along) > 4.0f) return std::nullopt;
  const float back_m = along < 0.0f ? e.front_back_m : e.rear_back_m;
  if (back_m == 0.0f) return std::nullopt;
  return Vec{z.x * back_m, z.y * back_m, z.z * back_m};
}

}  // namespace fm4::wheel_fix
