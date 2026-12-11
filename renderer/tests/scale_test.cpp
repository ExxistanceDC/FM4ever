// The rational resolution scale (exec\scale.h): whole values give exactly the
// whole-number arithmetic they replace; fractional blocks tile, invert and round as
// (re-scope 1.1) says; the parser, the packing, the raster ids;
// the shape rule at the screens the player named, odd windows and the window grid.
#include <bit>
#include <cstdint>
#include <cstring>
#include <utility>

#include <catch2/catch_test_macros.hpp>

#include "exec/scale.h"

using renderer::exec::ExactScaleFor;
using renderer::exec::PackScale;
using renderer::exec::ParseResolutionScale;
using renderer::exec::RasterGroup;
using renderer::exec::RasterGroupX;
using renderer::exec::RasterGroupY;
using renderer::exec::Ratio;
using renderer::exec::ResolutionScale;
using renderer::exec::ScalePair;
using renderer::exec::UnpackScaleX;
using renderer::exec::UnpackScaleY;

namespace {
bool SameBits(float a, float b) { return std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b); }
}  // namespace

TEST_CASE("a ratio is kept in lowest terms and compares exactly") {
  CHECK(Ratio(6, 4) == Ratio(3, 2));
  CHECK(Ratio(6, 4).p == 3u);
  CHECK(Ratio(6, 4).q == 2u);
  CHECK(Ratio(2560, 1280) == Ratio(2));
  CHECK(Ratio(2560, 1280).whole());
  CHECK(Ratio(0, 7) == Ratio(0));
  CHECK_FALSE(bool(Ratio(0)));
  CHECK(bool(Ratio(1)));
  CHECK(Ratio(3, 2) < Ratio(2));
  CHECK(Ratio(43, 16) > Ratio(2));
  CHECK(Ratio(43, 16) < Ratio(3));
  CHECK(Ratio(10, 9) > Ratio(1));
  CHECK(Ratio(3, 2) <= Ratio(6, 4));
  CHECK(Ratio(3, 2) >= Ratio(6, 4));
  CHECK(Ratio(3, 2) != Ratio(5, 3));
  CHECK(Ratio(3, 2).ceil() == 2u);
  CHECK(Ratio(3, 2).floor() == 1u);
  CHECK(Ratio(43, 16).ceil() == 3u);
  CHECK(Ratio(10, 9).ceil() == 2u);
  CHECK(Ratio(4).ceil() == 4u);
  CHECK(Ratio(3, 2) * Ratio(4, 3) == Ratio(2));
  CHECK(Ratio(43, 16) / Ratio(2) == Ratio(43, 32));
  CHECK(Ratio(3, 2).ToString() == "3/2");
  CHECK(Ratio(2).ToString() == "2");
}

TEST_CASE("whole ratios give the whole-number arithmetic bit for bit") {
  for (uint32_t p = 1; p <= 7; ++p) {
    const Ratio r(p);
    CHECK(SameBits(r.value(), float(p)));
    CHECK(SameBits(1.0f / r.value(), 1.0f / float(p)));
    CHECK(r.value_d() == double(p));
    CHECK(r.WholeOnly() == p);
    for (uint32_t g = 0; g < 20000; g += 7) {
      CHECK(r.Host(g) == g * p);
      CHECK(r.BlockSize(g) == p);
      CHECK(r.HostSigned(int32_t(g)) == int32_t(g * p));
      CHECK(r.HostSigned(-int32_t(g)) == -int32_t(g * p));
      CHECK(r.Span(g * p, 880) == 880 * p);
      CHECK(r.Span(g, 312) == 312 * p);  // any host start, as the plain product
    }
    for (uint32_t h = 0; h < 40000; h += 3) {
      CHECK(r.Guest(h) == h / p);
      CHECK(r.GuestCeil(h) == (h + p - 1) / p);
    }
    // The float sites: x / raster and x * raster as before.
    for (float x : {0.0f, 0.5f, 115.0f, 1279.5f, -256.0f, 3.25f}) {
      CHECK(SameBits(x / r.value(), x / float(p)));
      CHECK(SameBits(x * r.value(), x * float(p)));
    }
  }
}

TEST_CASE("fractional blocks tile, invert and stay one or two pixels") {
  for (const Ratio r : {Ratio(3, 2), Ratio(43, 16), Ratio(10, 9), Ratio(5, 3), Ratio(69, 64),
                        Ratio(20, 9), Ratio(16, 15)}) {
    const uint32_t lo = r.floor(), hi = r.ceil();
    for (uint32_t g = 0; g < 5000; ++g) {
      const uint32_t start = r.Host(g), size = r.BlockSize(g);
      CHECK(size >= lo);
      CHECK(size <= hi);
      CHECK(size >= 1u);
      CHECK(r.Host(g + 1) == start + size);  // neighbours tile
      CHECK(r.Guest(start) == g);              // a block's first host pixel is its guest pixel
      CHECK(r.Guest(start + size - 1) == g);   // and its last
      CHECK(r.GuestCeil(start) == g);          // an edge Host made comes back exactly
      CHECK(r.Span(start, 7) == r.Host(g + 7) - start);
    }
    for (uint32_t h = 0; h < 8000; ++h) {
      const uint32_t g = r.Guest(h);
      CHECK(r.Host(g) <= h);
      CHECK(h < r.Host(g + 1));
      const uint32_t c = r.GuestCeil(h);
      CHECK(r.Host(c) >= h);
      CHECK((c == 0 || r.Host(c - 1) < h));
    }
    for (int32_t g = -600; g <= 600; ++g) {
      // Floor toward minus infinity, and the same edges as Host for g >= 0.
      const int32_t s = r.HostSigned(g);
      CHECK(int64_t(s) * r.q <= int64_t(g) * r.p);
      CHECK(int64_t(s + 1) * r.q > int64_t(g) * r.p);
      if (g >= 0) CHECK(uint32_t(s) == r.Host(uint32_t(g)));
    }
  }
  // The sizes the guest frame comes to.
  CHECK(Ratio(3, 2).Host(1280) == 1920u);
  CHECK(Ratio(3, 2).Host(720) == 1080u);
  CHECK(Ratio(43, 16).Host(1280) == 3440u);
  CHECK(Ratio(10, 9).Host(720) == 800u);
  CHECK(Ratio(5, 3).Host(720) == 1200u);
  // The upgrade shop's box (115, 880 wide) at 3/2: edges 172 and 1492, 1320 wide.
  CHECK(Ratio(3, 2).Host(115) == 172u);
  CHECK(Ratio(3, 2).Host(115 + 880) - Ratio(3, 2).Host(115) == 1320u);
  // A full-width viewport's guest size back from its host extent.
  CHECK(Ratio(3, 2).Guest(Ratio(3, 2).Host(1280)) == 1280u);
  CHECK(Ratio(43, 16).GuestCeil(3440) == 1280u);
}

TEST_CASE("the tools' scale parser takes whole and p/q parts") {
  ResolutionScale s;
  REQUIRE(ParseResolutionScale("2", &s));
  CHECK(s.x == Ratio(2));
  CHECK(s.y == Ratio(2));
  REQUIRE(ParseResolutionScale("3x2", &s));
  CHECK(s.x == Ratio(3));
  CHECK(s.y == Ratio(2));
  REQUIRE(ParseResolutionScale("3/2", &s));
  CHECK(s.x == Ratio(3, 2));
  CHECK(s.y == Ratio(3, 2));
  REQUIRE(ParseResolutionScale("43/16x2", &s));
  CHECK(s.x == Ratio(43, 16));
  CHECK(s.y == Ratio(2));
  REQUIRE(ParseResolutionScale("1x10/9", &s));
  CHECK(s.x == Ratio(1));
  CHECK(s.y == Ratio(10, 9));
  REQUIRE(ParseResolutionScale("6/4X5/3", &s));
  CHECK(s.x == Ratio(3, 2));
  CHECK(s.y == Ratio(5, 3));
  CHECK_FALSE(ParseResolutionScale("", &s));
  CHECK_FALSE(ParseResolutionScale("x2", &s));
  CHECK_FALSE(ParseResolutionScale("3/0", &s));
  CHECK_FALSE(ParseResolutionScale("3/", &s));
  CHECK_FALSE(ParseResolutionScale("3x", &s));
  CHECK_FALSE(ParseResolutionScale("2y", &s));
}

TEST_CASE("a scale's layout, validity and whether it runs yet") {
  ResolutionScale s;
  CHECK(s.runnable());
  CHECK_FALSE(s.scaled());
  s.x = Ratio(3);
  s.y = Ratio(2);
  CHECK(s.layout_x() == 3u);
  CHECK(s.layout_y() == 2u);
  CHECK(s.area() == 6u);
  CHECK(s.runnable());
  CHECK(s.ToString() == "3x2");
  s.x = Ratio(3, 2);
  s.y = Ratio(3, 2);
  CHECK(s.valid());
  CHECK_FALSE(s.runnable());  // fractional: stage B
  CHECK(s.layout_x() == 2u);
  CHECK(s.area() == 4u);
  CHECK(s.scaled());
  CHECK(s.ToString() == "3/2");
  s.replicate = true;
  CHECK(s.raster_x() == Ratio(1));
  s.x = Ratio(8);
  CHECK_FALSE(s.valid());
  s.x = Ratio(1, 2);
  CHECK_FALSE(s.valid());
  s.x = Ratio(65, 64);
  CHECK(s.valid());
  s.x = Ratio(66, 65);
  CHECK_FALSE(s.valid());
}

TEST_CASE("packing and raster ids keep every whole value and tell fractions apart") {
  for (uint32_t x = 1; x <= 7; ++x) {
    for (uint32_t y = 1; y <= 7; ++y) {
      CHECK(RasterGroup(Ratio(x), Ratio(y)) == ((x << 8) | y));  // the driver caches' ids on disk
      const uint64_t packed = PackScale(Ratio(x), Ratio(y));
      CHECK(packed != 0);
      CHECK(UnpackScaleX(packed) == Ratio(x));
      CHECK(UnpackScaleY(packed) == Ratio(y));
    }
  }
  for (const auto& [x, y] : {std::pair{Ratio(3, 2), Ratio(3, 2)}, std::pair{Ratio(43, 16), Ratio(2)},
                             std::pair{Ratio(1), Ratio(10, 9)}, std::pair{Ratio(69, 64), Ratio(16, 15)},
                             std::pair{Ratio(447, 64), Ratio(7, 4)}}) {
    const uint32_t group = RasterGroup(x, y);
    CHECK((group & 0x80000000u) != 0);
    CHECK(RasterGroupX(group) == x);
    CHECK(RasterGroupY(group) == y);
    const uint64_t packed = PackScale(x, y);
    CHECK(UnpackScaleX(packed) == x);
    CHECK(UnpackScaleY(packed) == y);
  }
  CHECK(RasterGroup(Ratio(3, 2), Ratio(3, 2)) != RasterGroup(Ratio(3, 2), Ratio(5, 3)));
  // A zero raster (none) packs to a value that is not "no request".
  CHECK(UnpackScaleX(PackScale(Ratio(0), Ratio(0))) == Ratio(0));
}

TEST_CASE("the shape rule at the player's screens") {
  auto pick = [](uint32_t w, uint32_t h, uint32_t grid = 0) { return ExactScaleFor(w, h, grid); };
  // Whole-number screens: today's scales.
  CHECK(pick(1280, 720) == ScalePair{Ratio(1), Ratio(1)});
  CHECK(pick(2560, 1440) == ScalePair{Ratio(2), Ratio(2)});
  CHECK(pick(3840, 2160) == ScalePair{Ratio(3), Ratio(3)});
  CHECK(pick(5120, 1440) == ScalePair{Ratio(4), Ratio(2)});
  // The rest exactly.
  CHECK(pick(1920, 1080) == ScalePair{Ratio(3, 2), Ratio(3, 2)});
  CHECK(pick(1920, 1200) == ScalePair{Ratio(3, 2), Ratio(5, 3)});
  CHECK(pick(3440, 1440) == ScalePair{Ratio(43, 16), Ratio(2)});
  CHECK(pick(1280, 800) == ScalePair{Ratio(1), Ratio(10, 9)});  // the Deck: 800 rows
  CHECK(pick(2560, 1600) == ScalePair{Ratio(2), Ratio(20, 9)});
  CHECK(pick(2560, 1080) == ScalePair{Ratio(2), Ratio(3, 2)});
  CHECK(pick(3840, 1080) == ScalePair{Ratio(3), Ratio(3, 2)});
  // Too fine a fraction: up to the next 1/64.
  CHECK(pick(1366, 768) == ScalePair{Ratio(69, 64), Ratio(16, 15)});
  CHECK(pick(1919, 1079) == ScalePair{Ratio(3, 2), Ratio(3, 2)});
  CHECK(pick(1500, 900) == ScalePair{Ratio(75, 64), Ratio(5, 4)});
  // Below 1: 1 (scenes below 1x are stage D's).
  CHECK(pick(1001, 563) == ScalePair{Ratio(1), Ratio(1)});
  CHECK(pick(640, 480) == ScalePair{Ratio(1), Ratio(1)});
  CHECK(pick(1600, 600) == ScalePair{Ratio(5, 4), Ratio(1)});
  // Caps: 4 down, 7 across, both axes cut alike.
  CHECK(pick(7680, 4320) == ScalePair{Ratio(4), Ratio(4)});
  CHECK(pick(10240, 1440) == ScalePair{Ratio(7), Ratio(7, 4)});
  // A window being sized: the nearest 1/8, a half up.
  CHECK(pick(1920, 1080, 8) == ScalePair{Ratio(3, 2), Ratio(3, 2)});
  CHECK(pick(1366, 768, 8) == ScalePair{Ratio(9, 8), Ratio(9, 8)});
  CHECK(pick(1500, 900, 8) == ScalePair{Ratio(9, 8), Ratio(5, 4)});  // 1440 columns for 1500
  CHECK(pick(1919, 1079, 8) == ScalePair{Ratio(3, 2), Ratio(3, 2)});
  CHECK(pick(1281, 721, 8) == ScalePair{Ratio(1), Ratio(1)});  // not 1440 x 810 for a pixel more
  CHECK(pick(3440, 1440, 8) == ScalePair{Ratio(11, 4), Ratio(2)});  // 21.5 eighths: up
  CHECK(pick(1906, 956, 8) == ScalePair{Ratio(3, 2), Ratio(11, 8)});  // the player's window: 1920 x 990
  CHECK(pick(1700, 1000, 8) == ScalePair{Ratio(11, 8), Ratio(11, 8)});  // 1760 x 990: under 1000 rows
  CHECK(pick(0, 1080) == ScalePair{});
  // Every pick is a scale the layout holds, at most 1.6 % over the exact size per axis.
  for (uint32_t w = 800; w <= 7680; w += 37) {
    for (uint32_t h = 480; h <= 4320; h += 29) {
      for (uint32_t grid : {0u, 8u}) {
        const ScalePair s = pick(w, h, grid);
        ResolutionScale rs;
        rs.x = s.x;
        rs.y = s.y;
        CHECK(rs.valid());
        if (h <= 2880 && w <= 8960 && w >= 1280 && h >= 720 && !grid) {
          CHECK(s.x.Host(1280) >= w);
          CHECK(s.y.Host(720) >= h);
          CHECK(double(s.x.Host(1280)) <= double(w) * 1.0157 + 1.0);
          CHECK(double(s.y.Host(720)) <= double(h) * 1.0157 + 1.0);
        }
        if (h <= 2880 && w <= 8960 && w >= 1280 && h >= 720 && grid) {
          // The nearest 1/8: within 80 columns and 45 rows of the window.
          CHECK(std::abs(int(s.x.Host(1280)) - int(w)) <= 80);
          CHECK(std::abs(int(s.y.Host(720)) - int(h)) <= 45);
        }
      }
    }
  }
}
