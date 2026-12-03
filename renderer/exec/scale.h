// Resolution scale of the native renderer.
//
// x, y: host pixels per guest pixel along each axis (1-7, the range the SDK's scaled resolve and
// texture load shaders encode) - the size of the EDRAM model's tiles, of resolve destinations and
// of textures loaded from them. Fixed when the executor is created.
//
// replicate: draws still rasterize at the guest's resolution (render targets stay 1x) and every
// host pixel fills a whole x-by-y block of the scaled EDRAM. Nothing on screen changes, and every
// resolve must produce exactly the bytes it produces at scale 1: the check that the scaled EDRAM,
// resolve and texture paths are right before anything renders larger. Later also the way to keep
// chosen passes (shadow maps) at 1x.
#pragma once

#include <cstdint>
#include <cstdlib>

namespace renderer::exec {

struct ResolutionScale {
  uint32_t x = 1, y = 1;
  bool replicate = false;
  // Textures load at scale from what resolves wrote at scale (off: always from the guest bytes at
  // 1x - with replicate, every resolve then equals scale 1 bit for bit; a test aid).
  bool scaled_textures = true;

  uint32_t area() const { return x * y; }
  bool scaled() const { return x > 1 || y > 1; }
  // Host pixels per guest pixel of a render target's rasterization.
  uint32_t raster_x() const { return replicate ? 1 : x; }
  uint32_t raster_y() const { return replicate ? 1 : y; }
  bool valid() const { return x >= 1 && x <= 7 && y >= 1 && y <= 7; }
};

// A resolution scale as the tools take it: "N" (both axes) or "XxY". False if it is neither.
inline bool ParseResolutionScale(const char* text, ResolutionScale* scale) {
  char* end = nullptr;
  const unsigned long x = std::strtoul(text, &end, 10);
  if (end == text) return false;
  unsigned long y = x;
  if (*end == 'x' || *end == 'X') {
    const char* second = end + 1;
    y = std::strtoul(second, &end, 10);
    if (end == second) return false;
  }
  if (*end) return false;
  scale->x = uint32_t(x);
  scale->y = uint32_t(y);
  return true;
}

}  // namespace renderer::exec
