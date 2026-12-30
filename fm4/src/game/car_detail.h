// CAR DETAIL (PC GRAPHICS): what a car's playback into a view needs of it (game\car_detail.cpp).
#pragma once

#include <cstdint>

namespace fm4::car_detail {

// Render thread, round a car's playback into one view (sub_82312F60, game\car_shadow.cpp): the cabin's light for a car seen
// from outside (CabinLightFor, game\car_detail_rules.h). The view has the track's again afterwards.
class CabinLightScope {
 public:
  CabinLightScope(uint8_t* base, uint32_t view);
  ~CabinLightScope();
  CabinLightScope(const CabinLightScope&) = delete;
  CabinLightScope& operator=(const CabinLightScope&) = delete;

 private:
  uint8_t* base_ = nullptr;  // null: nothing changed
  uint32_t view_ = 0;
  uint32_t sun_ = 0, sky_ = 0;  // the track's, as the view had them
};

}  // namespace fm4::car_detail
