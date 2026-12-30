// The decisions of CAR DETAIL that need no game (game\car_detail.cpp; car_detail_test.cpp checks them, with the game's own
// rule beside them).
#pragma once

#include <algorithm>
#include <cstdint>

namespace fm4::car_detail {

enum Level : int32_t { kDefault = 0, kPlayerMax = 1, kHigh = 2, kMaximum = 3 };

// A view, as the game's LOD choice (sub_82334DB0) reads it.
constexpr uint32_t kViewInCockpit = 0x218;  // u8: the camera is in a cockpit (2 = the driver view, game\driver_view.h)
constexpr uint32_t kViewFlags = 0x24D;      // u8, written per car: bit 0x02 = the car the view's camera is on
constexpr uint8_t kViewOnThisCar = 0x02;

// The view from inside this car: the choice then takes LOD0 without looking further, at DEFAULT too.
inline bool InsideThisCar(uint8_t in_cockpit, uint8_t flags) { return in_cockpit != 0 && (flags & kViewOnThisCar) != 0; }

// Whether a car may take LOD0 whatever the camera follows: every car at HIGH and MAXIMUM, the player's at PLAYER MAX.
inline bool LiftsFocusRules(Level level, bool player_car) {
  return level >= kHigh || (level == kPlayerMax && player_car);
}

// What a car's LOD choice for one view gets.
enum class Step {
  kGame,   // the game's own choice
  kLift,   // its gate to LOD0 opened
  kFarther // LOD1 where it would take LOD0
};
struct Case {
  Level level = kDefault;
  bool lod0_resident = false;  // the close-up model is in memory
  bool lod0_gate = false;      // the game's gate to LOD0 is open already (model + 0x8E02)
  bool player_car = false;
  bool close_sheet = false;    // it has the close-up damage sheet
  bool inside = false;         // InsideThisCar
};
// `damaged` is asked for last (it reads the whole damage lattice). A damaged car without the close-up damage sheet stays off
// LOD0, except in the view from inside it: the cockpit exists at LOD0 only, and of the outside that view draws
// just the hood, the mirrors and the cage, with the far damage sheet, as on the Xbox 360.
template <typename Damaged>
Step StepFor(const Case& c, Damaged damaged) {
  if (c.level == kDefault || !c.lod0_resident) return Step::kGame;
  if (!c.close_sheet && !c.inside && damaged()) return Step::kFarther;
  return !c.lod0_gate && LiftsFocusRules(c.level, c.player_car) ? Step::kLift : Step::kGame;
}

// The light on a car's cabin materials, as factors on the sun and on the baked sky light: the two numbers of the track's
// settings (CockpitDirectionalScalar, CockpitHemisphericalScalar). Races have 5 and 8, made for the view from the driver's
// seat, which has an exposure of its own; the garage and the car thumbnails, which look in from outside, have 1 and 3.
struct CabinLight {
  float sun = 0.0f, sky = 0.0f;
};
constexpr CabinLight kCabinSeenFromOutside{1.0f, 3.0f};

// The cabin light for one view of a car (GitHub issues 218 and 238). The game gives every view the track's, and its race
// cars seen from outside have a plain dark cabin that takes none of it. Above DEFAULT the close-up cabin shows there, so
// it gets no more than the garage's light. DEFAULT and the view from inside the car keep the track's.
inline CabinLight CabinLightFor(Level level, bool inside, CabinLight track) {
  if (level == kDefault || inside) return track;
  return {std::min(track.sun, kCabinSeenFromOutside.sun), std::min(track.sky, kCabinSeenFromOutside.sky)};
}

// The close-up damage sheet of a livery with vinyls: a texture the game's livery renderer draws, at the race load, with the
// body's one (1024 x 1024, 32 bits, a level each: 4 MB).
//
// The guest memory free before the load, bytes: the heap of the close-up model and its sheets (24 MB, empty at a race's
// first load), and the two it spills into, which the race's cars share. The load took 22.8 MB of the first at its fullest
// (the two sheets, the renderer's own target and both factory sheets), and holds 16.4 MB after it, with the model.
constexpr uint64_t kSheetLoadBytes = 23ull << 20;
constexpr uint64_t kSharedReserveBytes = 10ull << 20;  // left to the race when the load spills
inline bool RoomForDrawnSheet(uint64_t free_own, uint64_t free_shared) {
  if (free_own >= kSheetLoadBytes) return true;
  return free_own + free_shared >= kSheetLoadBytes + kSharedReserveBytes;
}

// A texture of the game's streamer: its state (+0x24) and the state asked for (+0x28).
struct Texture {
  bool there = false;
  uint32_t state = 0, asked = 0;
};
constexpr uint32_t kTextureLoaded = 4, kTextureFailed = 6;
inline bool Loaded(const Texture& t) { return t.there && t.state == kTextureLoaded && t.asked == kTextureLoaded; }
inline bool Failed(const Texture& t) { return !t.there || t.state == kTextureFailed; }

// While the livery renderer waits for the car's factory damage sheet, to draw the vinyls on: the game waits for ever, and
// the race load with it. Given up when either texture cannot come, or after kSheetWaitMs.
enum class Wait { kReady, kWait, kGiveUp };
constexpr int64_t kSheetWaitMs = 20000;
inline Wait SheetWait(const Texture& factory, const Texture& drawn, int64_t waited_ms) {
  if (Failed(factory) || Failed(drawn)) return Wait::kGiveUp;
  if (Loaded(factory) && Loaded(drawn)) return Wait::kReady;
  return waited_ms >= kSheetWaitMs ? Wait::kGiveUp : Wait::kWait;
}

}  // namespace fm4::car_detail
