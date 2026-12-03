// Host index buffers for the guest primitive types Direct3D 12 has no topology for: a triangle
// fan becomes a triangle list and a line loop a line strip with its first vertex again at the
// end - what the SDK's PrimitiveProcessor does (TriangleFanToList, LineLoopToStrip), here per
// draw. Indices keep the guest's byte order (the vertex shader swaps them).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#include <emmintrin.h>

namespace renderer::exec {

// A strip's guest indices with its primitive reset index replaced by the host's strip cut (all
// ones), everything else copied as it is: a 16-bit index equal to `reset`, a 32-bit one whose
// (index & mask) equals `reset`. Guest byte order throughout (`reset` and `mask` in it too). Sixteen
// bytes at a time (the per-index loop was ~2 % of the command thread); the same result
// as RewriteResetIndicesScalar, index for index.
inline void RewriteResetIndicesScalar(const uint8_t* in, uint8_t* out, uint32_t count, bool index32,
                                      uint32_t reset, uint32_t mask) {
  for (uint32_t i = 0; i < count; ++i) {
    if (index32) {
      uint32_t v;
      std::memcpy(&v, in + size_t(i) * 4, 4);
      if ((v & mask) == reset) v = UINT32_MAX;
      std::memcpy(out + size_t(i) * 4, &v, 4);
    } else {
      uint16_t v;
      std::memcpy(&v, in + size_t(i) * 2, 2);
      if (v == reset) v = UINT16_MAX;
      std::memcpy(out + size_t(i) * 2, &v, 2);
    }
  }
}

inline void RewriteResetIndices(const uint8_t* in, uint8_t* out, uint32_t count, bool index32,
                                uint32_t reset, uint32_t mask) {
  const size_t index_bytes = index32 ? 4 : 2;
  const size_t whole = (size_t(count) * index_bytes) & ~size_t(15);
  // A 16-bit reset index above 0xFFFF matches nothing (as the scalar compare of a uint16_t).
  if (index32 || reset <= 0xFFFF) {
    const __m128i value = index32 ? _mm_set1_epi32(int32_t(reset)) : _mm_set1_epi16(int16_t(reset));
    const __m128i bits = _mm_set1_epi32(int32_t(mask));
    for (size_t at = 0; at < whole; at += 16) {
      const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + at));
      const __m128i hit = index32 ? _mm_cmpeq_epi32(_mm_and_si128(v, bits), value)
                                  : _mm_cmpeq_epi16(v, value);
      _mm_storeu_si128(reinterpret_cast<__m128i*>(out + at), _mm_or_si128(v, hit));
    }
  } else {
    std::memcpy(out, in, whole);
  }
  const uint32_t done = uint32_t(whole / index_bytes);
  RewriteResetIndicesScalar(in + whole, out + whole, count - done, index32, reset, mask);
}

struct IndexConversion {
  bool fan = false;      // triangle fan -> triangle list; otherwise line loop -> line strip
  bool index32 = false;  // index size, guest and host
  // Primitive reset: a guest index with (index & reset_mask) == reset_value ends a fan / loop and
  // starts the next (loops are separated by the host's strip cut index, all ones).
  bool split = false;
  uint32_t reset_value = 0, reset_mask = 0;
};

// The most host indices a conversion of `count` guest indices writes.
constexpr uint32_t ConvertedIndexCapacity(uint32_t count) { return count * 3 + 8; }

// Writes the host indices for `count` guest indices (`indices`; null = auto-indexed, 0...count-1)
// to `out` (room for ConvertedIndexCapacity(count) indices) and returns how many.
inline uint32_t ConvertIndices(const IndexConversion& c, const uint8_t* indices, uint32_t count,
                               uint8_t* out) {
  auto guest_index = [&](uint32_t i) -> uint32_t {
    if (!indices) return i;
    if (c.index32) {
      uint32_t v;
      std::memcpy(&v, indices + size_t(i) * 4, 4);
      return v;
    }
    uint16_t v;
    std::memcpy(&v, indices + size_t(i) * 2, 2);
    return v;
  };
  auto is_reset = [&](uint32_t i) {
    return c.split && (guest_index(i) & c.reset_mask) == c.reset_value;
  };
  uint32_t host_count = 0;
  auto emit = [&](uint32_t value) {
    if (c.index32) {
      std::memcpy(out + size_t(host_count) * 4, &value, 4);
    } else {
      const uint16_t v = uint16_t(value);
      std::memcpy(out + size_t(host_count) * 2, &v, 2);
    }
    ++host_count;
  };
  for (uint32_t first = 0; first < count;) {
    uint32_t end = first;
    while (end < count && !is_reset(end)) ++end;
    const uint32_t primitive_count = end - first;
    if (c.fan && primitive_count >= 3) {
      // (previous, current, first), as PrimitiveProcessor::TriangleFanToList.
      for (uint32_t i = first + 2; i < end; ++i) {
        emit(guest_index(i - 1));
        emit(guest_index(i));
        emit(guest_index(first));
      }
    } else if (!c.fan && primitive_count >= 2) {
      if (host_count) emit(UINT32_MAX);  // strip cut between loops
      for (uint32_t i = first; i < end; ++i) emit(guest_index(i));
      emit(guest_index(first));
    }
    first = end + 1;
  }
  return host_count;
}

}  // namespace renderer::exec
