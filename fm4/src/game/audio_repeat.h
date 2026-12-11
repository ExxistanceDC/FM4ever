// Repeated sound blocks (GitHub issue 29): FM4's render-driver callback (0x82C61250)
// copies whatever its mixer last left in the output buffer. When FMOD's mixer thread is not given
// the processor in time (a busy load), the game hands over a 5.33 ms block it handed over before -
// in our recordings always one to four blocks back (21.3 ms at four). The player hears the music
// stutter and fall behind. A block identical to one of the four before it, and not silent, is
// counted here; game\mix_frame_hook.cpp logs the count (always on, every build) so a tester's log
// says whether the mixer was late.
//
// Identity is a 64-bit hash of the block's 6,144 bytes as the game mixed them (before the
// de-click): a false match is about one in 2^62 per block. Pure and allocation-free, for the
// audio thread; game\audio_repeat_test.cpp.
#pragma once

#include <cstdint>
#include <cstring>

namespace fm4::audio_repeat {

constexpr uint32_t kFrameBytes = 6144;  // 256 samples x 6 channels x 4 bytes
constexpr int kLookBack = 4;

inline uint64_t HashFrame(const uint8_t* frame) {
  uint64_t h = 0x9E3779B97F4A7C15ull;
  for (uint32_t i = 0; i < kFrameBytes; i += 8) {
    uint64_t w;
    std::memcpy(&w, frame + i, 8);
    h ^= w * 0xBF58476D1CE4E5B9ull;
    h = ((h << 27) | (h >> 37)) * 0x94D049BB133111EBull;
  }
  return h ^ (h >> 31);
}

class Detector {
 public:
  // One block, in order: true when it repeats one of the kLookBack blocks before it. A silent
  // block (`silent`: no sample above the caller's floor) is never a repeat, but stays in the
  // history like any other.
  bool Add(uint64_t hash, bool silent) {
    bool repeat = false;
    if (!silent) {
      for (int i = 0; i < filled_; ++i) repeat = repeat || recent_[i] == hash;
    }
    recent_[next_] = hash;
    next_ = (next_ + 1) % kLookBack;
    if (filled_ < kLookBack) ++filled_;
    return repeat;
  }

 private:
  uint64_t recent_[kLookBack] = {};
  int next_ = 0;
  int filled_ = 0;
};

}  // namespace fm4::audio_repeat
