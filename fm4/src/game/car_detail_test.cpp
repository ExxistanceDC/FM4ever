// Unit test of CAR DETAIL's decisions (game\car_detail_rules.h), with the end of the game's own LOD choice (sub_82334DB0) and
// the distance rule's hook written out beside them: which LOD each view gets. Built only when asked for, then run:
//   cmake --build out\fm4 --target fm4_car_detail_test
//   out\fm4\fm4_car_detail_test.exe           (exit code 0 = every case passed; -v prints the table)
#include <algorithm>
#include <cstdio>
#include <cstring>

#include "game/car_detail_rules.h"

using namespace fm4::car_detail;

namespace {

int g_failed = 0;

struct Car {
  const char* name;
  bool player, close_sheet, resident;
};
struct View {
  const char* name;
  uint8_t in_cockpit;
  bool on_car;    // the view's camera is on this car (view + 0x24D bit 0x02, presentation + 0x6F8)
  int distance;   // the game's distance LOD
};

// The game's choice for one view, with CAR DETAIL's hooks round it (car_detail.cpp).
int Lod(const Car& car, const View& view, Level level, bool damaged, int* scans) {
  const bool inside = InsideThisCar(view.in_cockpit, view.on_car ? kViewOnThisCar : 0);
  const bool gate = view.on_car && car.resident;
  const Step step = StepFor({level, car.resident, gate, car.player, car.close_sheet, inside}, [&] {
    ++*scans;
    return damaged;
  });
  int lod;
  if (inside) {
    lod = 0;
  } else {
    lod = level == kMaximum ? 0 : view.distance;
    if (level >= kHigh && !view.on_car) lod -= 1;
    if (level == kPlayerMax && car.player) lod = view.on_car ? 0 : -1;
    if (!view.on_car) lod += 1;
    if (lod == 0 && !gate && step != Step::kLift) lod = 1;
  }
  if (step == Step::kFarther && lod <= 0) lod = 1;
  return lod;
}

void Expect(int got, int want, const Car& car, const View& view, Level level, bool damaged) {
  if (got == want) return;
  std::printf("FAILED: %s, %s, level %d, %s: LOD%d, not LOD%d\n", car.name, view.name, int(level),
              damaged ? "damaged" : "undamaged", got, want);
  ++g_failed;
}

void Check(bool ok, const char* what) {
  if (ok) return;
  std::printf("FAILED: %s\n", what);
  ++g_failed;
}

}  // namespace

int main(int argc, char** argv) {
  const bool verbose = argc > 1 && !std::strcmp(argv[1], "-v");
  // DEFAULT releases LOD0 at race start; the other levels keep it.
  constexpr Car kVinyl{"vinyls, no sheet", true, false, true}, kStock{"stock, or vinyls drawn", true, true, true},
      kOpponent{"opponent", false, false, true};
  constexpr View kViews[] = {{"cockpit", 1, true, 0},        {"driver view", 2, true, 0}, {"hood", 0, true, 0},
                             {"bumper", 0, true, 0},         {"chase", 0, true, 0},       {"far chase", 0, true, 0},
                             {"replay, other car", 0, false, 0}, {"other player's cockpit", 1, false, 0}};
  for (const Car& car : {kVinyl, kStock, kOpponent}) {
    for (const View& view : kViews) {
      const bool inside = view.in_cockpit && view.on_car;
      if (verbose) std::printf("%-22s %-23s", car.name, view.name);
      for (const Level level : {kDefault, kPlayerMax, kHigh, kMaximum}) {
        Car now = car;
        if (level == kDefault) now.resident = now.close_sheet = false;
        for (const bool damaged : {false, true}) {
          int scans = 0;
          const int lod = Lod(now, view, level, damaged, &scans);
          if (verbose) std::printf("  %d", lod);
          // Inside: always the cockpit's own model. Outside: LOD0 where the setting gives it, but not damaged with the far
          // sheet.
          const bool lifted = level >= kHigh || (level == kPlayerMax && car.player);
          const bool close = level != kDefault && (lifted || view.on_car);
          Expect(lod, inside ? 0 : close && (!damaged || car.close_sheet) ? 0 : 1, car, view, level, damaged);
          // DEFAULT never reads the damage, and never does anything but the game's own.
          if (level == kDefault && scans) Expect(-1, 0, car, view, level, damaged);
        }
      }
      if (verbose) std::printf("\n");
    }
  }
  // The cabin's light: the garage's at most, for every view from outside above DEFAULT, and the track's otherwise.
  constexpr CabinLight kRace{5.0f, 8.0f}, kNight{1.5f, 6.0f}, kLowSun{2.0f, 9.0f}, kGarage{1.0f, 3.0f}, kDark{0.5f, 2.0f};
  const auto same = [](CabinLight a, CabinLight b) { return a.sun == b.sun && a.sky == b.sky; };
  for (const Level level : {kDefault, kPlayerMax, kHigh, kMaximum}) {
    for (const View& view : kViews) {
      const bool inside = InsideThisCar(view.in_cockpit, view.on_car ? kViewOnThisCar : 0);
      const bool kept = level == kDefault || (view.in_cockpit && view.on_car);
      for (const CabinLight& track : {kRace, kNight, kLowSun}) {
        Check(same(CabinLightFor(level, inside, track), kept ? track : kGarage), "a race's cabin light");
      }
      // Never raised: the garage itself, the thumbnails, and anything darker.
      Check(same(CabinLightFor(level, inside, kGarage), kGarage) && same(CabinLightFor(level, inside, kDark), kDark),
            "a cabin light that is low already");
    }
  }
  // The drawn sheet: only where its load fits.
  constexpr uint64_t kMb = 1ull << 20;
  const auto room = [](double own, double shared) {
    return RoomForDrawnSheet(uint64_t(own * double(kMb)), uint64_t(shared * double(kMb)));
  };
  Check(room(24, 0), "the heap empty, as at a race's first load");
  Check(room(23, 0) && !room(22.9, 0), "all of the load in its own heap");
  Check(room(7.6, 32), "a restart, the car's first sheets still there, 12 cars");
  Check(!room(7.6, 8.5), "the same with the heaps of a 16-car race");
  Check(!room(0, 32.9) && room(0, 33), "the shared heaps keep their reserve");
  // Its wait: ready, given up at once when a texture cannot come, and never for ever.
  constexpr Texture kNone{}, kLoading{true, 3, 4}, kThere{true, 4, 4}, kFailed{true, 6, 4}, kLeaving{true, 4, 0};
  Check(SheetWait(kThere, kThere, 0) == Wait::kReady, "both there");
  Check(SheetWait(kLoading, kThere, 100) == Wait::kWait && SheetWait(kThere, kLoading, 100) == Wait::kWait, "one loading");
  Check(SheetWait(kLeaving, kThere, 100) == Wait::kWait, "one asked to leave is not ready");
  for (const Texture& t : {kNone, kFailed}) {
    Check(SheetWait(t, kThere, 0) == Wait::kGiveUp && SheetWait(kThere, t, 0) == Wait::kGiveUp, "one cannot come");
  }
  Check(SheetWait(kLoading, kThere, kSheetWaitMs) == Wait::kGiveUp, "waited long enough");
  Check(SheetWait(kThere, kThere, kSheetWaitMs) == Wait::kReady, "late, but there");
  // Nothing at DEFAULT, whatever the car.
  for (int bits = 0; bits < 32; ++bits) {
    const Case c{kDefault, (bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0, (bits & 16) != 0};
    if (StepFor(c, [] { return true; }) != Step::kGame) {
      std::printf("FAILED: DEFAULT, case %d\n", bits);
      ++g_failed;
    }
  }
  std::printf(g_failed ? "%d failed\n" : "all passed\n", g_failed);
  return g_failed ? 1 : 0;
}
