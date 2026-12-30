// Unit test of the driver view's table and rules (game\driver_view_rules.h): built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_driver_view_test
//   out\fm4\fm4_driver_view_test.exe          (exit code 0 = every case passed)
#include <array>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <string>
#include <vector>

#include "game/driver_view_rules.h"

using namespace fm4::driver_view;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    ++g_failed;
  }
}

std::vector<uint8_t> Strip(std::initializer_list<uint32_t> indices) {
  std::vector<uint8_t> bytes(indices.size() * 4);
  size_t i = 0;
  for (uint32_t v : indices) StoreIndex(bytes.data() + 4 * i++, v);
  return bytes;
}

// The triangles a strip draws, each with the winding it is drawn in (the smallest index first).
std::vector<std::array<uint32_t, 3>> Triangles(const std::vector<uint8_t>& strip) {
  std::vector<std::array<uint32_t, 3>> out;
  uint32_t run = 0;
  for (size_t i = 0; i < strip.size() / 4; ++i) {
    const uint32_t v = LoadIndex(strip.data() + 4 * i);
    if (v == kRestart) {
      run = 0;
      continue;
    }
    if (++run < 3) continue;
    uint32_t a = LoadIndex(strip.data() + 4 * (i - 2)), b = LoadIndex(strip.data() + 4 * (i - 1)), c = v;
    if (a == b || b == c || a == c) continue;
    if ((run - 3) & 1) std::swap(a, b);
    while (a > b || a > c) {
      const uint32_t t = a;
      a = b, b = c, c = t;
    }
    out.push_back({a, b, c});
  }
  return out;
}

}  // namespace

int main() {
  // The tables: each car once, moves of a sane size, ranges inside their buffers and buffers inside the table.
  const auto check_table = [](const auto& rows, const auto& index_buffers, const auto& all_ranges) {
  uint32_t buffers = 0;
  for (const Row& r : rows) {
    Check(Find(r.car_id) == &r, "every car is found, once");
    Check(!r.media.empty() && FindMedia(r.media) == &r, "found by its media name");
    Check(TableOf(r).buffers == index_buffers && TableOf(r).ranges == all_ranges, "a row's own table");
    Check(r.low >= 0.6f && r.low <= 0.701f, "the lower edge between the 16:9 view's and the steepest one looked through");
    Check(r.gauges >= 0.0f && r.gauges <= 1.0f, "the gauges' lower edge");
    Check(r.forward >= 0.08f && r.forward <= 0.50f + 1e-4f, "8 to 50 cm forward");
    Check(r.up >= -0.0601f && r.up <= 0.1001f, "at most 6 cm down and 10 cm up");
    Check(r.first_buffer == buffers, "the buffers in order");
    buffers += r.buffers;
  }
  Check(buffers == std::size(index_buffers), "every buffer has a car");
  uint32_t ranges = 0;
  for (const IndexBuffer& b : index_buffers) {
    Check(b.first_range == ranges, "the ranges in order");
    ranges += b.ranges;
    Check(ranges <= std::size(all_ranges) && Fits(b, all_ranges), "ranges inside the buffer");
    for (uint32_t i = 0; b.list && i < b.ranges; ++i) {
      const Range& r = all_ranges[b.first_range + i];
      Check(r.start % 3 == 0 && r.count % 3 == 0 && !r.lead_in, "a list's ranges are whole triangles");
    }
  }
  Check(ranges == std::size(all_ranges), "every range has a buffer");
  };
  check_table(kRows, kIndexBuffers, kRanges);



  Check(Find(0) == nullptr && Find(0xFFFFFFFFu) == nullptr, "no row for a car without a driver view");

  // Leaving triangles out of a strip: the rest as they were, with their winding, after an even and an odd start.
  {
    const std::vector<uint8_t> strip = Strip({0, 1, 2, 3, 3, 10, 10, 11, 12, 13, kRestart, 20, 21, 22});
    const auto before = Triangles(strip);
    Check(before.size() == 5, "two, two and one triangle");
    const Range first[] = {{0, 6, false}};  // the first piece out; the next starts at place 6, even
    IndexBuffer b{14, 0, 0, 1};
    std::vector<uint8_t> out = strip;
    LeaveOut(out.data(), b, first);
    auto after = Triangles(out);
    Check(after == std::vector(before.begin() + 2, before.end()), "the first piece gone, the rest unchanged");
  }
  {
    const std::vector<uint8_t> strip = Strip({0, 1, 2, 3, 3, 3, 10, 10, 11, 12, 13});
    const auto before = Triangles(strip);
    const Range first[] = {{0, 7, true}};  // the kept piece starts at place 7, odd: a lead-in
    IndexBuffer b{11, 0, 0, 1};
    std::vector<uint8_t> out = strip;
    LeaveOut(out.data(), b, first);
    Check(LoadIndex(out.data() + 4 * 6) == 10 && LoadIndex(out.data() + 4 * 5) == kRestart, "the lead-in's place");
    const auto after = Triangles(out);
    Check(after.size() == 2 && after == std::vector(before.end() - 2, before.end()), "an odd start keeps its winding");
  }
  {
    const Range outside[] = {{10, 5, false}, {0, 11, true}, {3, 0, false}};
    Check(!Fits({14, 0, 0, 1}, outside) && !Fits({11, 0, 1, 1}, outside) && !Fits({11, 0, 2, 1}, outside),
          "ranges past the end are refused");
  }
  {
    const Range second[] = {{3, 3, false}};  // a list's second triangle: a point of its own first index
    std::vector<uint8_t> out = Strip({0, 1, 2, 3, 4, 5, 6, 7, 8});
    LeaveOut(out.data(), {9, 0, 0, 1, true}, second);
    bool same = true;
    const uint32_t want[] = {0, 1, 2, 3, 3, 3, 6, 7, 8};
    for (size_t i = 0; i < 9; ++i) same = same && LoadIndex(out.data() + 4 * i) == want[i];
    Check(same, "a triangle left out of a list");
  }
  Check(Hash(reinterpret_cast<const uint8_t*>("a"), 1) == 0xE40C292Cu, "FNV-1a 32");

  // The tilt: level at the game's view, the least that keeps the lower edge in a taller or flatter one.
  {
    const auto degrees = [](float v) { return std::tan(v * 0.5f * 0.0174532925f); };
    const auto edge = [](float half, float tilt) { return std::tan(std::atan(half) - tilt); };
    const Row car{1, "a", 0.2f, 0.0f, 0.601f, 0.51f, 0, 0}, clean{2, "b", 0.2f, 0.0f, 0.700f, 0.51f, 0, 0};
    const Row blind{3, "c", 0.2f, 0.0f, 0.601f, 0.0f, 0, 0};
    Check(std::fabs(Tilt(car, degrees(62))) < 1e-3f && std::fabs(Tilt(blind, degrees(62))) < 1e-3f, "level at 62 degrees");
    for (float fov : {67.5f, 70.0f, 75.0f, 77.4f, 90.0f}) {
      Check(std::fabs(edge(degrees(fov), Tilt(car, degrees(fov))) - 0.601f) < 1e-3f, "a taller view's lower edge stays");
    }
    Check(Tilt(clean, degrees(67.5f)) == 0.0f, "nothing of a column under the dash: 16:10 is level too");
    Check(Tilt(clean, degrees(90)) > 0.0f && Tilt(clean, degrees(90)) < Tilt(car, degrees(90)), "and a wide one tilts less");
    Check(Tilt(car, degrees(55)) == 0.0f || edge(degrees(55), Tilt(car, degrees(55))) >= 0.51f, "the gauges are in");
    Check(Tilt(car, degrees(50)) < 0.0f && edge(degrees(50), Tilt(car, degrees(50))) > 0.51f, "a flatter view tilts down");
    Check(Tilt(blind, degrees(40)) == 0.0f, "no gauges, no tilt down");
    Check(Tilt(car, degrees(31)) < -0.07f && Tilt(car, degrees(31)) > -0.09f, "a split screen's half: about 5 degrees down");
    for (float fov = 20; fov <= 120; fov += 1) {
      const float half = degrees(fov);
      Check(std::fabs(std::tan(Tilt(car, half))) <= kTiltShift * half + 1e-4f, "the horizon stays near the middle");
      Check(std::fabs(Tilt(car, half) - Tilt(car, degrees(fov + 0.1f))) < 0.003f, "no jump as the view widens");
    }
    Check(Tilt(car, 0.0f) == 0.0f && Tilt(car, NAN) == 0.0f, "no field of view: level");
  }

  // The button in the cockpit view.
  Check(OnPress(false, false) == Press::kGame, "a car without a driver view: the game's button");
  Check(OnPress(true, false) == Press::kDriverView, "first press: the driver view");
  Check(OnPress(true, true) == Press::kLeaveDriverView, "second press: on to the game's next camera");
  Check(OnPress(false, true) == Press::kLeaveDriverView, "on, whatever the car: out of it");

  // The button's round in a race or a replay: cockpit, driver view, on; without a row, or switched off, the game's own.
  {
    const uint32_t with = kRows[0].car_id, without = 0xFFFFFFFFu;
    const auto round = [](uint32_t car, int presses) {  // the cockpit view's stops, until the game's next camera
      Choices c;
      std::string stops = "C";
      for (int i = 0; i < presses; ++i) {
        const Press p = OnPress(Find(car) != nullptr, c.On(Place::kReplay, 0x100));
        if (p == Press::kDriverView) c.Set(Place::kReplay, 0x100, 0x10, true);
        if (p == Press::kLeaveDriverView) c.Set(Place::kReplay, 0x100, 0x10, false);
        stops += p == Press::kDriverView ? 'D' : '>';
        if (p != Press::kDriverView) break;
      }
      return stops;
    };
    Check(round(with, 4) == "CD>", "cockpit, driver view, the next camera");
    Check(round(without, 4) == "C>", "a car without a driver view skips the stop");
  }
  // The places, and the two choices apart.
  Check(PlaceOf(2) == Place::kRace && PlaceOf(3) == Place::kRace && PlaceOf(4) == Place::kReplay, "race, its end, replay");
  Check(PlaceOf(-1) == Place::kNone && PlaceOf(0) == Place::kNone && PlaceOf(1) == Place::kNone && PlaceOf(5) == Place::kNone,
        "no driver view in the menus, the shots before the start and photo mode");
  {
    const uint32_t a = kRows[0].car_id, b = kRows[1].car_id, none = 0xFFFFFFFFu, camera = 0x100, manager = 0x10;
    Choices c;
    c.Start(camera, manager, true);  // a race with the driver view chosen, then its replay on the same camera
    Check(Shown(c, Place::kRace, camera, a) == &kRows[0], "the race starts in it");
    Check(!Shown(c, Place::kReplay, camera, a), "a replay starts in the game's own cameras");
    c.Set(Place::kReplay, camera, manager, true);
    Check(Shown(c, Place::kReplay, camera, a) == &kRows[0], "on for the car followed");
    Check(Shown(c, Place::kReplay, camera, b) == &kRows[1], "another car: its own row");
    Check(!Shown(c, Place::kReplay, camera, none), "a car without a driver view: its cockpit view");
    Check(Shown(c, Place::kReplay, camera, a) == &kRows[0], "and back");
    Check(!Shown(c, Place::kReplay, camera + 4, a) && !Shown(c, Place::kNone, camera, a), "that camera only, never in photo mode");
    c.Start(camera, manager, false);
    Check(!Shown(c, Place::kReplay, camera, a) && !c.Any(), "the next replay starts without");
    c.Set(Place::kReplay, camera, manager, true);
    Check(!Shown(c, Place::kRace, camera, a), "a replay's choice is not the race's");
    c.OpenReplay();  // the same race's replay, opened again
    Check(!Shown(c, Place::kReplay, camera, a), "a replay opened again starts without");
    Check(OpensReplay(3, 4) && OpensReplay(6, 4) && !OpensReplay(5, 4) && !OpensReplay(4, 5) && !OpensReplay(1, 2),
          "a replay opens; back from its photo mode it goes on");
    c.Set(Place::kRace, camera, manager, true);
    c.OpenReplay();
    Check(c.Manager(Place::kRace, camera) == manager && !c.On(Place::kReplay, camera), "nor the other way round");
  }

  if (g_failed) {
    std::printf("%d failed\n", g_failed);
    return 1;
  }
  std::printf("driver view: %zu cars, %zu index buffers, %zu ranges: all passed\n", std::size(kRows), std::size(kIndexBuffers),
              std::size(kRanges));
  return 0;
}
