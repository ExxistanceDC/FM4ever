// The native deflate of the race-time database blocks (-13): the part
// without the guest, for game\block_deflate.cpp and its unit test (block_deflate_test.cpp).
//
// Compress() deflates `n` bytes into `dst` (capacity `cap`) as one complete raw deflate stream (RFC 1951, no zlib
// header, the format the game's compressor writes and its inflater reads: a 32 KB window), with miniz 3.0.2 at level
// 6, then inflates the result again and compares it with the input. Only a stream that comes back byte for byte is
// kOk; anything else says why, and the caller then uses the game's own deflate.
#pragma once

#include <cstddef>
#include <cstdint>

namespace fm4::block_deflate {

enum class Result {
  kOk,        // `*out` bytes in `dst`, verified
  kTooBig,    // the stream does not fit in `cap`
  kFailed,    // the compressor reported an error
  kMismatch,  // the stream did not inflate back to the input
};

const char* ResultName(Result r);

// `level`: miniz's 1-9 (0 = the default, kLevel). `test_corrupt`: test aid, flips one byte of the stream before the
// check (the fallback path).
Result Compress(const uint8_t* src, size_t n, uint8_t* dst, size_t cap, size_t* out, bool test_corrupt = false,
                int level = 0);

}  // namespace fm4::block_deflate
