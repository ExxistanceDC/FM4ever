// Wheels drawn centered in their arches on the cars whose bodies FM4 modeled off their axles (game\wheel_fix.h,
// the cars and distances in game\wheel_fix_rules.h). Draw only: the physics, its
// wheel positions, the collision, smoke and skid marks are not touched.
//
// What FM4 does (default.xex 0.0.4.8, from static analysis):
// - The simulation hands each wheel's world matrix to the car's presentation every frame (CCarPresentation slot 0x70,
//   sub_822E4DC8: presentation + 0x90 + wheel * 0x40, a copy at + 0x3D0) and two orientations (slot 0x78,
//   sub_822E6650: + 0x190 / + 0x290), all with the wheel's world position in their fourth row.
// - The per-frame snapshot (sub_8234E8D8) copies them into the car model (presentation + 0x1588): + 0x87A0 (the wheel),
//   + 0x88A0, + 0x89A0, + 0x8AA0 (its other frames), 0x40 bytes per wheel, and the body's world matrix to + 0x400.
//   It writes all four arrays afresh every frame.
// - The car's playback into each view (sub_82312F60: the main view, mirrors, reflections, shadows)
//   draws the wheels from those arrays: the rims and brakes (sub_823170B8 reads + 0x87A0; the brakes
//   take the wheel's World) and the tires (sub_822E1C38 -> sub_822E2A88 reads + 0x87A0 and + 0x88A0).
// - The car's MediaName is the model's loading configuration's first string (loader + 0x50, the model at loader + 0x940;
//   game\small_rim.cpp): the same for a race, a replay, photo mode, the garage and the menus.
//
// The fix: at the start of a listed car's playback, the fourth row of each of the four arrays' matrices for the wheels
// on the listed axle moves by the table's distance along the body's z axis. The snapshot overwrites them every frame,
// and a car is played back into several views per frame, so a matrix is moved only when it no longer holds the value
// this code wrote into it last (then the snapshot has written a fresh one). With the snapshot paused (photo mode's still
// frame, a paused replay) the moved value stays and is not moved again. Steering, spin and the tire's size are the
// game's own; the wheel turns about its moved center.
#include "game/wheel_fix.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string_view>
#include <unordered_map>

#include <rex/logging.h>

#include "game/guest_call.h"
#include "game/wheel_fix_rules.h"

namespace fm4::wheel_fix {
namespace {

constexpr uint32_t kPresentationModel = 0x1588;  // CCarPresentation: its car model
constexpr uint32_t kLoaderModel = 0x940;         // the model inside its loader
constexpr uint32_t kLoaderConfig = 0x50;         // the configuration the model is loaded with (+0 the car's MediaName)
constexpr uint32_t kModelBody = 0x400;           // the body's world matrix
constexpr uint32_t kWheelArrays[] = {0x87A0, 0x88A0, 0x89A0, 0x8AA0};  // four wheels of 0x40 bytes each
constexpr uint32_t kMatrix = 0x40, kTranslation = 0x30;
constexpr uint32_t kMaxName = 64;
constexpr size_t kMaxRemembered = 4096;

bool Plausible(uint32_t a) { return a >= 0x00100000u && a < 0xE0000000u; }

float LoadFloat(const uint8_t* base, uint32_t a) {
  const uint32_t v = guest::Load32(base, a);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}

void StoreFloat(uint8_t* base, uint32_t a, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  guest::Store32(base, a, v);
}

Vec LoadVec(const uint8_t* base, uint32_t a) { return {LoadFloat(base, a), LoadFloat(base, a + 4), LoadFloat(base, a + 8)}; }

// The car's MediaName in the guest std::string at `s` (+0 the text or, from 16 characters on, a pointer to it; +0x10
// the length; +0x14 the capacity), read in place; empty when it does not look like one.
std::string_view Name(const uint8_t* base, uint32_t s) {
  const uint32_t size = guest::Load32(base, s + 0x10), capacity = guest::Load32(base, s + 0x14);
  if (size == 0 || size > kMaxName || capacity < size) return {};
  const uint32_t text = capacity >= 0x10 ? guest::Load32(base, s) : s;
  if (!Plausible(text)) return {};
  return {reinterpret_cast<const char*>(base + text), size};
}

std::mutex g_mutex;
std::unordered_map<uint32_t, std::array<uint32_t, 3>> g_written;  // a matrix's address: the fourth row this code wrote
std::array<std::atomic<bool>, std::size(kEntries)> g_logged{};

}  // namespace

void BeforePlayback(uint8_t* base, uint32_t presentation) {
  if (!Plausible(presentation)) return;
  const uint32_t model = guest::Load32(base, presentation + kPresentationModel);
  if (!Plausible(model) || (model & 0xF) || model < kLoaderModel) return;
  const Entry* entry = Find(Name(base, model - kLoaderModel + kLoaderConfig));
  if (!entry) return;
  const Vec origin = LoadVec(base, model + kModelBody + 0x30);
  const Vec body_z = LoadVec(base, model + kModelBody + 0x20);
  bool moved = false;
  {
    std::lock_guard lock(g_mutex);
    if (g_written.size() > kMaxRemembered) g_written.clear();
    for (uint32_t array : kWheelArrays) {
      for (uint32_t wheel = 0; wheel < 4; ++wheel) {
        const uint32_t row = model + array + wheel * kMatrix + kTranslation;
        const std::array<uint32_t, 3> now{guest::Load32(base, row), guest::Load32(base, row + 4),
                                          guest::Load32(base, row + 8)};
        const auto it = g_written.find(row);
        if (it != g_written.end() && it->second == now) continue;  // already moved since the snapshot wrote it
        const Vec at = LoadVec(base, row);
        const std::optional<Vec> off = Offset(*entry, origin, body_z, at);
        if (!off) continue;
        StoreFloat(base, row, at.x + off->x);
        StoreFloat(base, row + 4, at.y + off->y);
        StoreFloat(base, row + 8, at.z + off->z);
        g_written[row] = {guest::Load32(base, row), guest::Load32(base, row + 4), guest::Load32(base, row + 8)};
        moved = true;
      }
    }
  }
  if (moved && !g_logged[size_t(entry - kEntries)].exchange(true)) {
    REXLOG_INFO("[wheel fix] {}: {}", entry->media, Describe(*entry));
  }
}

}  // namespace fm4::wheel_fix
