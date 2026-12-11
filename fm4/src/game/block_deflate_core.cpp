// The native deflate of the race-time database blocks; see block_deflate_core.h.
#include "game/block_deflate_core.h"

#include <cstring>
#include <memory>
#include <vector>

#include <miniz.h>

namespace fm4::block_deflate {
namespace {

constexpr int kLevel = 6;
constexpr int kWindowBits = -15;  // raw deflate, the 32 KB window: the game's inflater keeps 0x8000 bytes (sub_82CA9848)

// Each thread's compressor (about 320 KB) and check buffer, made once: the game deflates blocks on its own thread and
// on four job threads at the race load.
struct ThreadState {
  std::unique_ptr<tdefl_compressor> compressor = std::make_unique<tdefl_compressor>();
  std::vector<uint8_t> check;
};

ThreadState& State() {
  thread_local ThreadState state;
  return state;
}

}  // namespace

const char* ResultName(Result r) {
  switch (r) {
    case Result::kOk: return "ok";
    case Result::kTooBig: return "too big for the game's buffer";
    case Result::kFailed: return "compressor error";
    case Result::kMismatch: return "did not inflate back to the input";
  }
  return "?";
}

Result Compress(const uint8_t* src, size_t n, uint8_t* dst, size_t cap, size_t* out, bool test_corrupt, int level) {
  *out = 0;
  ThreadState& s = State();
  const int use = level >= 1 && level <= 9 ? level : kLevel;
  const mz_uint flags = tdefl_create_comp_flags_from_zip_params(use, kWindowBits, MZ_DEFAULT_STRATEGY);
  if (tdefl_init(s.compressor.get(), nullptr, nullptr, static_cast<int>(flags)) != TDEFL_STATUS_OKAY) {
    return Result::kFailed;
  }
  size_t in_size = n, out_size = cap;
  const tdefl_status status = tdefl_compress(s.compressor.get(), src, &in_size, dst, &out_size, TDEFL_FINISH);
  if (status == TDEFL_STATUS_OKAY && in_size == n) return Result::kTooBig;  // output buffer full before the end
  if (status != TDEFL_STATUS_DONE || in_size != n || out_size > cap) {
    return status == TDEFL_STATUS_OKAY ? Result::kTooBig : Result::kFailed;
  }
  if (test_corrupt && out_size > 0) dst[out_size / 2] ^= 0x5A;
  // The check: the stream inflates to exactly the input (one byte of room more, to catch a longer result).
  if (s.check.size() < n + 1) s.check.resize(n + 1);
  const size_t back = tinfl_decompress_mem_to_mem(s.check.data(), n + 1, dst, out_size, 0);
  if (back != n || std::memcmp(s.check.data(), src, n) != 0) return Result::kMismatch;
  *out = out_size;
  return Result::kOk;
}

}  // namespace fm4::block_deflate
