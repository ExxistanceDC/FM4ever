// Index conversion for triangle fans and line loops: list / strip order, auto-indexed draws,
// primitive reset, and guest byte order left untouched.
#include <cstdint>
#include <cstring>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "exec/index_conversion.h"

using namespace renderer::exec;

namespace {

template <typename Index>
std::vector<Index> Convert(const IndexConversion& c, const std::vector<Index>& guest) {
  std::vector<Index> host(ConvertedIndexCapacity(uint32_t(guest.size())));
  const uint32_t count = ConvertIndices(c, reinterpret_cast<const uint8_t*>(guest.data()),
                                        uint32_t(guest.size()), reinterpret_cast<uint8_t*>(host.data()));
  host.resize(count);
  return host;
}

std::vector<uint16_t> ConvertAuto(const IndexConversion& c, uint32_t count) {
  std::vector<uint16_t> host(ConvertedIndexCapacity(count));
  host.resize(ConvertIndices(c, nullptr, count, reinterpret_cast<uint8_t*>(host.data())));
  return host;
}

}  // namespace

TEST_CASE("a triangle fan becomes a list of (previous, current, first)") {
  IndexConversion c;
  c.fan = true;
  CHECK(Convert<uint16_t>(c, {10, 11, 12, 13, 14}) ==
        std::vector<uint16_t>{11, 12, 10, 12, 13, 10, 13, 14, 10});
  CHECK(Convert<uint16_t>(c, {10, 11}).empty());  // no triangle
  c.index32 = true;
  CHECK(Convert<uint32_t>(c, {70000, 1, 2, 3}) == std::vector<uint32_t>{1, 2, 70000, 2, 3, 70000});
}

TEST_CASE("a line loop becomes a strip that ends on its first index") {
  IndexConversion c;
  CHECK(Convert<uint16_t>(c, {5, 6, 7}) == std::vector<uint16_t>{5, 6, 7, 5});
  CHECK(Convert<uint16_t>(c, {5, 6}) == std::vector<uint16_t>{5, 6, 5});  // two lines between them
  CHECK(Convert<uint16_t>(c, {5}).empty());
}

TEST_CASE("auto-indexed draws convert the indices 0...n-1") {
  IndexConversion c;
  c.fan = true;
  CHECK(ConvertAuto(c, 4) == std::vector<uint16_t>{1, 2, 0, 2, 3, 0});
  c.fan = false;
  CHECK(ConvertAuto(c, 3) == std::vector<uint16_t>{0, 1, 2, 0});
}

TEST_CASE("primitive reset starts a new fan or loop") {
  IndexConversion c;
  c.split = true;
  c.reset_value = 0xFFFF;
  c.reset_mask = 0xFFFF;
  c.fan = true;
  // Two fans; the second has too few indices for a triangle.
  CHECK(Convert<uint16_t>(c, {0, 1, 2, 3, 0xFFFF, 4, 5}) == std::vector<uint16_t>{1, 2, 0, 2, 3, 0});
  CHECK(Convert<uint16_t>(c, {0, 1, 2, 0xFFFF, 7, 8, 9}) == std::vector<uint16_t>{1, 2, 0, 8, 9, 7});
  c.fan = false;
  // Loops are separated by the host's strip cut index.
  CHECK(Convert<uint16_t>(c, {0, 1, 2, 0xFFFF, 7, 8}) ==
        std::vector<uint16_t>{0, 1, 2, 0, 0xFFFF, 7, 8, 7});
  // Without reset the same value is an ordinary index.
  c.split = false;
  CHECK(Convert<uint16_t>(c, {0, 0xFFFF, 2}) == std::vector<uint16_t>{0, 0xFFFF, 2, 0});
}

TEST_CASE("a strip's reset indices become all ones, sixteen bytes at a time as one by one") {
  // Random indices with many resets, every length up to 70 and every start alignment: the
  // vector rewrite and the scalar one write the same bytes.
  uint32_t seed = 12345;
  auto next = [&seed] {
    seed = seed * 1664525u + 1013904223u;
    return seed;
  };
  for (const bool index32 : {false, true}) {
    for (const uint32_t reset : {0x0000FFFFu, 0x00001234u, 0xFFFFFF00u, 0x00010000u}) {
      const uint32_t mask = index32 ? 0xFFFFFF00u : 0xFFFFu;
      for (uint32_t count = 0; count <= 70; ++count) {
        for (uint32_t offset = 0; offset < 4; ++offset) {
          const size_t bytes = size_t(count) * (index32 ? 4 : 2);
          std::vector<uint8_t> in(bytes + offset);
          for (size_t i = offset; i < in.size(); i += index32 ? 4 : 2) {
            const uint32_t pick = next() >> 28;
            uint32_t v = pick < 4 ? reset | (index32 && pick < 2 ? (next() & 0xFF) : 0) : next();
            std::memcpy(&in[i], &v, index32 ? 4 : 2);
          }
          std::vector<uint8_t> vector_out(bytes + 1, 0xAB), scalar_out(bytes + 1, 0xAB);
          RewriteResetIndices(in.data() + offset, vector_out.data(), count, index32, reset, mask);
          RewriteResetIndicesScalar(in.data() + offset, scalar_out.data(), count, index32, reset, mask);
          CHECK(vector_out == scalar_out);
        }
      }
    }
  }
}

TEST_CASE("32-bit reset compares the masked index in guest byte order") {
  IndexConversion c;
  c.fan = true;
  c.index32 = true;
  c.split = true;
  // A big-endian guest: reset index 0x00FFFFFF is stored as FF FF FF 00 (the top byte ignored).
  c.reset_mask = 0xFFFFFF00;
  c.reset_value = 0xFFFFFF00;
  const std::vector<uint32_t> guest = {0x01000000, 0x02000000, 0x03000000, 0xFFFFFF12,
                                       0x04000000, 0x05000000, 0x06000000};
  CHECK(Convert<uint32_t>(c, guest) == std::vector<uint32_t>{0x02000000, 0x03000000, 0x01000000,
                                                            0x05000000, 0x06000000, 0x04000000});
}
