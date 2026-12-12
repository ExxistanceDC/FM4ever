// Resolution scale of the native renderer (and for the rational
// form).
//
// x, y: host pixels per guest pixel along each axis, a rational p/q (Ratio). Whole values (q = 1,
// 1-7, the range the SDK's scaled resolve and texture load shaders encode) are what the renderer runs
// today. A fractional value keeps the SDK's whole-number EDRAM layout at N = ceil(p/q) (layout_x/y,
// area): each guest pixel owns N x N slots of which only the first BlockSize(g) hold host pixels
// (re-scope 1.1). Fixed when the executor is created.
//
// Stage A: the scale is rational end to end. Stages B and C: a rational scale runs on
// Direct3D 12 and Vulkan (the FRACTIONAL shaders, edram.hlsli); every place that still cannot handle
// q > 1 (the scene raster and BASE RESOLUTION, stage D) goes through Ratio::WholeOnly(), which says so.
//
// replicate: draws still rasterize at the guest's resolution (render targets stay 1x) and every
// host pixel fills a whole x-by-y block of the scaled EDRAM. Nothing on screen changes, and every
// resolve must produce exactly the bytes it produces at scale 1: the check that the scaled EDRAM,
// resolve and texture paths are right before anything renders larger. Later also the way to keep
// chosen passes (shadow maps) at 1x.
#pragma once

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <string>

namespace renderer::exec {

// A rational number p/q >= 0 in lowest terms (q >= 1): host pixels per guest pixel on one axis.
// Guest pixel g covers host pixels Host(g) .. Host(g + 1) - 1 (floor rounding, so neighbouring
// blocks tile without gaps or overlap); for q = 1 every helper is the plain whole-number
// arithmetic it replaces, bit for bit.
struct Ratio {
  uint32_t p = 1, q = 1;

  constexpr Ratio() = default;
  // A whole number (implicit: a whole scale is a Ratio).
  constexpr Ratio(uint32_t whole) : p(whole), q(1) {}
  constexpr Ratio(uint32_t num, uint32_t den) : p(num), q(den ? den : 1) {
    const uint32_t g = std::gcd(p, q);
    if (g > 1) {
      p /= g;
      q /= g;
    }
  }

  // Zero (0/1) stands for "none" where a raster is optional (a scene raster, a binding's).
  explicit constexpr operator bool() const { return p != 0; }
  constexpr bool whole() const { return q == 1; }
  constexpr uint32_t floor() const { return p / q; }
  // The whole-number scale whose EDRAM layout holds this one (N; 3/2 -> 2, 43/16 -> 3).
  constexpr uint32_t ceil() const { return (p + q - 1) / q; }
  // As a float: float(p) for whole values, exactly as the integer converted.
  constexpr float value() const { return q == 1 ? float(p) : float(p) / float(q); }
  constexpr double value_d() const { return q == 1 ? double(p) : double(p) / double(q); }
  // For a site that only handles whole scales yet (the scene raster and BASE
  // RESOLUTION): the whole number. Nothing sends a fractional one there before then.
  constexpr uint32_t WholeOnly() const {
    assert(q == 1 && "fractional resolution scale at a whole-number-only site");
    return p;
  }

  // Host pixel where guest pixel (or edge) g starts: floor(g p / q).
  constexpr uint32_t Host(uint32_t g) const {
    return q == 1 ? g * p : uint32_t(uint64_t(g) * p / q);
  }
  // The same for a signed coordinate (floor towards minus infinity).
  constexpr int32_t HostSigned(int32_t g) const {
    if (q == 1) return g * int32_t(p);
    const int64_t n = int64_t(g) * int64_t(p);
    const int64_t d = int64_t(q);
    return int32_t(n >= 0 ? n / d : -((-n + d - 1) / d));
  }
  // Host pixels guest pixel g covers (1 or 2 at 3/2; always p when whole).
  constexpr uint32_t BlockSize(uint32_t g) const { return q == 1 ? p : Host(g + 1) - Host(g); }
  // The guest pixel that host pixel h belongs to: ((h + 1) q - 1) / p, h / p when whole.
  constexpr uint32_t Guest(uint32_t h) const {
    return q == 1 ? h / p : uint32_t(((uint64_t(h) + 1) * q - 1) / p);
  }
  // The first guest edge at or after host edge h: ceil(h q / p) (the inverse of Host for an edge
  // Host made); (h + p - 1) / p when whole.
  constexpr uint32_t GuestCeil(uint32_t h) const {
    return q == 1 ? (h + p - 1) / p : uint32_t((uint64_t(h) * q + p - 1) / p);
  }
  // Host pixels `guest_extent` guest pixels cover from the host edge `host_start` (an edge Host
  // made): guest_extent * p when whole, else the difference of the two edges - a fixed guest
  // size is 1 host pixel more or less by where it starts at 3/2.
  constexpr uint32_t Span(uint32_t host_start, uint32_t guest_extent) const {
    return q == 1 ? guest_extent * p : Host(GuestCeil(host_start) + guest_extent) - host_start;
  }

  std::string ToString() const {
    return q == 1 ? std::to_string(p) : std::to_string(p) + "/" + std::to_string(q);
  }

  friend constexpr bool operator==(const Ratio& a, const Ratio& b) { return a.p == b.p && a.q == b.q; }
  friend constexpr bool operator!=(const Ratio& a, const Ratio& b) { return !(a == b); }
  friend constexpr bool operator<(const Ratio& a, const Ratio& b) {
    return uint64_t(a.p) * b.q < uint64_t(b.p) * a.q;
  }
  friend constexpr bool operator>(const Ratio& a, const Ratio& b) { return b < a; }
  friend constexpr bool operator<=(const Ratio& a, const Ratio& b) { return !(b < a); }
  friend constexpr bool operator>=(const Ratio& a, const Ratio& b) { return !(a < b); }
  friend constexpr Ratio operator*(const Ratio& a, const Ratio& b) {
    // Cross-reduce first so the parts stay small.
    const uint32_t g1 = std::gcd(a.p, b.q), g2 = std::gcd(b.p, a.q);
    return Ratio((a.p / g1) * (b.p / g2), (a.q / g2) * (b.q / g1));
  }
  friend constexpr Ratio operator/(const Ratio& a, const Ratio& b) { return a * Ratio(b.q, b.p); }
  // A whole number times a ratio is a host coordinate: say which rounding with Host / Span, so
  // these do not compile (every `1280 * raster_x` of the whole-number code had to be looked at).
  friend Ratio operator*(uint32_t, const Ratio&) = delete;
  friend Ratio operator*(const Ratio&, uint32_t) = delete;
  friend Ratio operator/(uint32_t, const Ratio&) = delete;
  friend Ratio operator/(const Ratio&, uint32_t) = delete;
};

inline constexpr Ratio Min(Ratio a, Ratio b) { return b < a ? b : a; }

struct ResolutionScale {
  Ratio x = 1, y = 1;
  bool replicate = false;
  // Textures load at scale from what resolves wrote at scale (off: always from the guest bytes at
  // 1x - with replicate, every resolve then equals scale 1 bit for bit; a test aid).
  bool scaled_textures = true;
  // The scene may draw at a rational raster (BASE RESOLUTION at the screen's shape), also
  // at a whole scale: the EDRAM model then takes its FRACTIONAL shaders whatever the scale.
  // Off, a scene raster is whole as before; at 1x1 it has no effect (Edram::Initialize).
  bool rational_rasters = false;

  // The EDRAM model's whole-number layout (tiles 80 N x 16 N samples, resolve destinations and
  // scaled textures N x N units per guest unit, the SDK's scaled shaders): ceil of the scale, the
  // scale itself when whole.
  uint32_t layout_x() const { return x.ceil(); }
  uint32_t layout_y() const { return y.ceil(); }
  // Slots per guest pixel of the layout.
  uint32_t area() const { return layout_x() * layout_y(); }
  bool scaled() const { return x > 1 || y > 1; }
  bool whole() const { return x.whole() && y.whole(); }
  // Host pixels per guest pixel of a render target's rasterization.
  Ratio raster_x() const { return replicate ? Ratio(1) : x; }
  Ratio raster_y() const { return replicate ? Ratio(1) : y; }
  // A scale the layout can hold: each axis at least 1, N at most 7, denominators at most 64.
  bool valid() const {
    return x >= 1 && y >= 1 && layout_x() <= 7 && layout_y() <= 7 && x.q <= 64 && y.q <= 64;
  }
  // Whole scales (a rational one runs too and C, on both backends; this names
  // the whole ones, the unit tests' and the first run's).
  bool runnable() const { return valid() && whole(); }
  std::string ToString() const {
    return x == y ? x.ToString() : x.ToString() + "x" + y.ToString();
  }
};

// A ratio as the tools take it: "p" or "p/q". Advances *text past it; false if it is neither.
inline bool ParseRatio(const char** text, Ratio* out) {
  char* end = nullptr;
  const unsigned long p = std::strtoul(*text, &end, 10);
  if (end == *text) return false;
  unsigned long q = 1;
  if (*end == '/') {
    const char* second = end + 1;
    q = std::strtoul(second, &end, 10);
    if (end == second || !q) return false;
  }
  if (p > 0xFFFF || q > 0xFFFF) return false;
  *out = Ratio(uint32_t(p), uint32_t(q));
  *text = end;
  return true;
}

// A resolution scale as the tools take it: "N" (both axes) or "XxY", each part whole or "p/q"
// ("3/2", "43/16x2"). False if it is neither. A fractional scale parses; whether it runs is
// ResolutionScale::runnable.
inline bool ParseResolutionScale(const char* text, ResolutionScale* scale) {
  Ratio x, y;
  if (!ParseRatio(&text, &x)) return false;
  y = x;
  if (*text == 'x' || *text == 'X') {
    ++text;
    if (!ParseRatio(&text, &y)) return false;
  }
  if (*text) return false;
  scale->x = x;
  scale->y = y;
  return true;
}

// Two ratios in 64 bits for the atomics that carry a requested scale between threads: p and q of
// x, then of y, 16 bits each. Never 0 for a real scale (q >= 1), so 0 can mean "none yet".
inline constexpr uint64_t PackScale(Ratio x, Ratio y) {
  return uint64_t(x.p & 0xFFFF) | (uint64_t(x.q & 0xFFFF) << 16) | (uint64_t(y.p & 0xFFFF) << 32) |
         (uint64_t(y.q & 0xFFFF) << 48);
}
inline constexpr Ratio UnpackScaleX(uint64_t packed) {
  return Ratio(uint32_t(packed & 0xFFFF), uint32_t((packed >> 16) & 0xFFFF));
}
inline constexpr Ratio UnpackScaleY(uint64_t packed) {
  return Ratio(uint32_t((packed >> 32) & 0xFFFF), uint32_t((packed >> 48) & 0xFFFF));
}

// One 32-bit id per raster pair, for keys and the Vulkan driver cache's file per raster (group,
// vulkan\driver_cache.h): (x << 8) | y for whole rasters, the value every store and cache on disk
// already has; a fractional pair sets bit 31 with p (9 bits) and q - 1 (6 bits) per axis, x high.
inline constexpr uint32_t RasterGroup(Ratio x, Ratio y) {
  if (x.whole() && y.whole()) return (x.p << 8) | y.p;
  return 0x80000000u | ((x.p & 0x1FF) << 21) | (((x.q - 1) & 0x3F) << 15) | ((y.p & 0x1FF) << 6) |
         ((y.q - 1) & 0x3F);
}
inline constexpr Ratio RasterGroupX(uint32_t group) {
  if (!(group & 0x80000000u)) return Ratio(group >> 8);
  return Ratio((group >> 21) & 0x1FF, ((group >> 15) & 0x3F) + 1);
}
inline constexpr Ratio RasterGroupY(uint32_t group) {
  if (!(group & 0x80000000u)) return Ratio(group & 0xFF);
  return Ratio((group >> 6) & 0x1FF, (group & 0x3F) + 1);
}

// The shape rule (re-scope section 2): the scale that
// draws the guest's 1280x720 frame at exactly `frame_width` x `frame_height` host pixels (the
// part of the screen the frame fills at ASPECT RATIO's shape), x = width / 1280, y = height / 720
// in lowest terms:
// - grid 0 (fullscreen, borderless): a denominator above 48 goes up to the next 1/64 (at most
//   1.6 % extra pixels; the present resample absorbs the rest);
// - grid g (1/8): each axis to the nearest
//   1/g (a half up), so a drag changes the scale a few times, not at every row,
//   and the frame is within 1/(2g) of the window's size either way (45 rows at 1/8);
// - at most 4 down (2880 rows, INTERNAL RESOLUTION's top today) and 7 across (the layout's
//   limit), both axes cut by the same factor so host pixels keep their shape;
// - each axis at least 1 (scales below 1 are stage D's, BASE RESOLUTION only).
// Whole-number screens give today's whole scales: 2560x1440 2x2, 3840x2160 3x3, 5120x1440 4x2.
struct ScalePair {
  Ratio x = 1, y = 1;
  friend constexpr bool operator==(const ScalePair& a, const ScalePair& b) {
    return a.x == b.x && a.y == b.y;
  }
};
inline constexpr Ratio RoundUpTo(Ratio r, uint32_t grid) {
  if (!grid || r.q <= 1 || grid % r.q == 0) return r;
  return Ratio(uint32_t((uint64_t(r.p) * grid + r.q - 1) / r.q), grid);
}
inline constexpr Ratio RoundNearestTo(Ratio r, uint32_t grid) {
  if (!grid || r.q <= 1 || grid % r.q == 0) return r;
  return Ratio(uint32_t((2 * uint64_t(r.p) * grid + r.q) / (2 * uint64_t(r.q))), grid);
}
inline constexpr ScalePair ExactScaleFor(uint32_t frame_width, uint32_t frame_height,
                                         uint32_t grid = 0) {
  if (!frame_width || !frame_height) return {};
  Ratio x(frame_width, 1280), y(frame_height, 720);
  if (y > 4) {
    x = x * (Ratio(4) / y);
    y = Ratio(4);
  }
  if (x > 7) {
    y = y * (Ratio(7) / x);
    x = Ratio(7);
  }
  auto round = [grid](Ratio r) {
    if (grid) return RoundNearestTo(r, grid);
    return r.q > 48 ? RoundUpTo(r, 64) : r;
  };
  x = round(x);
  y = round(y);
  if (x < 1) x = 1;
  if (y < 1) y = 1;
  return {x, y};
}

// The nearest 1/16 of `value`, at least 1/16: INTERNAL RESOLUTION's columns (app\user_settings.cpp).
inline Ratio NearestSixteenth(double value) {
  return Ratio(uint32_t(std::max(1L, std::lround(value * 16.0))), 16);
}

// INTERNAL RESOLUTION's scale for a size of the setting.
// `rows` is the setting's scale down (3/2, 2, 5/2, 3, 4: 1080 to 2880 rows), `factor` the frame's width over
// 16:9's at the same height (fm4::aspect::Factor).
// - frame_height 0 (fullscreen, borderless, a fixed ASPECT RATIO): the setting's own size,
//   as earlier: `rows` down, rows x factor across to the nearest 1/16, at most 7 across.
// - A window under ASPECT RATIO MATCH DISPLAY (`frame_height` the frame's rows in the
//   window, `display_height` the display's, A with B as a ceiling): A. the setting
//   counts for a frame that fills the display's height, so the rows scale with the
//      frame's: rows x frame_height / display_height to the nearest 1/grid (the window grid, 1/8 =
//      90 rows), never above the setting's rows; across as above, so the frame keeps the window's shape;
//   B. never more pixels than the setting draws at full screen (`display_factor`: the display's
//      own factor, as borderless has it, over the setting's 16:9 frame, which cut large windows on
//      an ultrawide below borderless): the rows step down the grid until the frame fits, then the
//      columns to the 1/16 below. On a 16:9 display that is 3840 x 2160 at 2160 rows.
//   each axis at least 1.
inline ScalePair SettingScaleFor(Ratio rows, double factor, uint32_t frame_height = 0,
                                 uint32_t display_height = 0, double display_factor = 1.0,
                                 uint32_t grid = 8) {
  auto across_at = [](Ratio y, double f) { return Min(NearestSixteenth(y.value_d() * f), Ratio(7)); };
  auto across = [&](Ratio y) { return across_at(y, factor); };
  if (!frame_height || !display_height || !grid) return {across(rows), rows};
  // The setting's rows in grid steps (every setting's rows lie on the 1/8 grid), and the frame's share
  // of them to the nearest step (a half up).
  const uint64_t top = std::max<uint64_t>(uint64_t(rows.p) * grid / rows.q, grid);
  uint64_t steps = (2 * uint64_t(rows.p) * grid * frame_height + uint64_t(rows.q) * display_height) /
                   (2 * uint64_t(rows.q) * display_height);
  steps = steps < grid ? grid : steps > top ? top : steps;
  const Ratio cap = across_at(rows, display_factor) * rows;  // the full-screen frame, in scale units
  Ratio y(uint32_t(steps), grid);
  Ratio x = across(y);
  while (steps > grid && x * y > cap) {
    --steps;
    y = Ratio(uint32_t(steps), grid);
    x = across(y);
  }
  if (x * y > cap) {
    const Ratio fit = cap / y;
    x = Ratio(uint32_t(uint64_t(fit.p) * 16 / fit.q), 16);
  }
  if (x < 1) x = 1;
  if (y < 1) y = 1;
  return {x, y};
}

}  // namespace renderer::exec
