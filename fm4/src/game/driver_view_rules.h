// The driver view's table and the pure part of leaving a steering column out of a dash (game\driver_view.cpp;
// driver_view_test.cpp checks it without the game).
//
// A cockpit's `interior` part is a set of index buffers: 32-bit big-endian triangle strips, restart index 0xFFFFFF. The
// pieces of the column are index places in them; written over with the restart index they are not drawn, and every other
// triangle keeps its winding: driver_view_table.inc is generated, and the generator proves both for every range.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string_view>
#include <unordered_map>

namespace fm4::driver_view {

constexpr uint32_t kRestart = 0x00FFFFFFu;

// `count` index places from `start` on become restarts; with lead_in the last of them takes the index after it instead
// (that index twice: a triangle of no area, so the strip that goes on there keeps its winding).
struct Range {
  uint32_t start, count;
  bool lead_in = false;
};
// An index buffer of the interior, known by its length and the FNV-1a 32 of its bytes, and its ranges. `list`: triangles, not
// a strip; a range is whole triangles and all of it takes the range's first index (triangles of no area).
struct IndexBuffer {
  uint32_t indices, hash, first_range, ranges;
  bool list = false;
};
struct Row {
  uint32_t car_id;           // Data_Car.Id
  std::string_view media;    // its MediaName
  float forward, up;         // the eye from the cockpit view's, meters in the car
  float low;                 // the steepest look down that shows nothing of a column (tangent)
  float gauges;              // the look down to the gauges' lower edge (tangent; 0 = none on the dash)
  uint32_t first_buffer, buffers;
};

#include "game/driver_view_table.inc"




template <typename Test>
const Row* FindRow(Test test) {
  for (const Row& r : kRows) {
    if (test(r)) return &r;
  }





  return nullptr;
}
inline const Row* Find(uint32_t car_id) {
  return FindRow([car_id](const Row& r) { return r.car_id == car_id; });
}
inline const Row* FindMedia(std::string_view media) {
  return FindRow([media](const Row& r) {
    return r.media.size() == media.size() &&
           std::equal(media.begin(), media.end(), r.media.begin(), [](char a, char b) { return (a | 32) == (b | 32); });
  });
}

// The index buffers and ranges a row's places are in.
struct Table {
  const IndexBuffer* buffers;
  const Range* ranges;
};
inline Table TableOf([[maybe_unused]] const Row& row) {





  return {kIndexBuffers, kRanges};
}

inline uint32_t Hash(const uint8_t* bytes, size_t size) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < size; ++i) h = (h ^ bytes[i]) * 16777619u;
  return h;
}

inline uint32_t LoadIndex(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return __builtin_bswap32(v);
}
inline void StoreIndex(uint8_t* p, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(p, &v, 4);
}

// Whether every range lies inside its buffer (checked once per table by the test, and before any write).
inline bool Fits(const IndexBuffer& b, const Range* ranges) {
  for (uint32_t i = 0; i < b.ranges; ++i) {
    const Range& r = ranges[b.first_range + i];
    if (!r.count || r.start >= b.indices || r.count > b.indices - r.start) return false;
    if (r.lead_in && r.start + r.count >= b.indices) return false;
  }
  return true;
}

// `out` (a copy of the buffer's bytes) with the ranges written over.
inline void LeaveOut(uint8_t* out, const IndexBuffer& b, const Range* ranges) {
  for (uint32_t i = 0; i < b.ranges; ++i) {
    const Range& r = ranges[b.first_range + i];
    const uint32_t with = b.list ? LoadIndex(out + 4 * size_t(r.start)) : kRestart;
    for (uint32_t k = 0; k < r.count; ++k) StoreIndex(out + 4 * size_t(r.start + k), with);
    if (r.lead_in) {
      StoreIndex(out + 4 * size_t(r.start + r.count - 1), LoadIndex(out + 4 * size_t(r.start + r.count)));
    }
  }
}

// How far the view tilts, radians, up positive; `half` is the tangent of half its vertical field of view. The table's eyes
// are made for the game's view, 62 degrees and level, whose lower edge looks down by kHalf. A taller one (16:10, a wide
// COCKPIT FOV, the wider view at speed) would show what is left of the column under the dash, and a flatter one (a narrow
// COCKPIT FOV) would cut the gauges off, so the view tilts by the least that keeps its lower edge where the car's row wants
// it: looking down from the same eye, it then shows nothing that the level view does not. The horizon moves by at most
// kTiltShift of half the picture.
constexpr float kHalf = 0.60086062f;  // tan(31 degrees)
constexpr float kTiltShift = 0.30f;
constexpr float kGaugeRoom = 0.96f;   // the gauges' lower edge, of the way to the picture's
inline float Tilt(const Row& row, float half) {
  if (!(half > 0.05f) || half > 10.0f) return 0.0f;
  const float low = std::max(row.low, kHalf);
  float edge = half;
  if (half > low) {
    edge = low;
  } else if (half < kHalf && row.gauges > 0.0f) {
    edge = std::max(half, std::min(row.gauges / kGaugeRoom, kHalf));
  }
  const float most = std::atan(kTiltShift * half);
  return std::clamp(std::atan(half) - std::atan(edge), -most, most);
}

// Where a cockpit camera shows, by the world's mode (gpu\render_rate.h): a race being driven, its rewind and end, or a replay.
// Never the pre-race and start shots (0, 1) or photo mode (5).
enum class Place { kNone, kRace, kReplay };
inline Place PlaceOf(int32_t world_mode) {
  if (world_mode == 2 || world_mode == 3) return Place::kRace;
  return world_mode == 4 ? Place::kReplay : Place::kNone;
}
// A change of the world's mode that opens a replay: not the way back from its photo mode (5).
inline bool OpensReplay(int32_t from, int32_t to) { return to == 4 && from != 4 && from != 5; }

// The cockpit cameras (their guest objects) that show the driver view. A race's choice and a replay's are apart: the game
// uses the same camera object for a race and for the replay that follows it.
class Choices {
 public:
  // A camera manager set up for a new race or replay: a race starts as `race` says, a replay always in the game's own views.
  void Start(uint32_t camera, uint32_t manager, bool race) {
    Set(Place::kRace, camera, manager, race);
    Set(Place::kReplay, camera, manager, false);
  }
  // A replay opens: in the game's own views (the race's cameras go on in it, without a new set-up).
  void OpenReplay() { replay_.clear(); }
  void Set(Place place, uint32_t camera, uint32_t manager, bool on) {
    if (place == Place::kNone) return;
    auto& cameras = Of(place);
    if (cameras.size() > 32) cameras.clear();  // managers come and go with races
    if (on) {
      cameras[camera] = manager;
    } else {
      cameras.erase(camera);
    }
  }
  bool On(Place place, uint32_t camera) const { return Manager(place, camera) != 0; }
  uint32_t Manager(Place place, uint32_t camera) const {  // the camera's manager while its driver view is on, else 0
    if (place == Place::kNone) return 0;
    const auto& cameras = place == Place::kReplay ? replay_ : race_;
    const auto it = cameras.find(camera);
    return it == cameras.end() ? 0 : it->second;
  }
  bool Any() const { return !race_.empty() || !replay_.empty(); }

 private:
  std::unordered_map<uint32_t, uint32_t>& Of(Place place) { return place == Place::kReplay ? replay_ : race_; }
  std::unordered_map<uint32_t, uint32_t> race_, replay_;
};

// The row to show for the car the camera is in now, nullptr = the game's cockpit view. A replay's camera moves from car to
// car: each car has its own row, and one without a driver view shows its cockpit view while the choice stays on.
inline const Row* Shown(const Choices& choices, Place place, uint32_t camera, uint32_t car_id) {
  return choices.On(place, camera) ? Find(car_id) : nullptr;
}

// The camera button with the cockpit view's camera active (type 2), in a race or a replay: what a press does.
enum class Press { kGame, kDriverView, kLeaveDriverView };
inline Press OnPress(bool available, bool on) {
  if (on) return Press::kLeaveDriverView;  // the game's own next camera
  return available ? Press::kDriverView : Press::kGame;
}

}  // namespace fm4::driver_view
