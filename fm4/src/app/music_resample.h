// The custom-music player's sample-rate converter: stereo float from a song's rate to the game's 48 kHz.
// A windowed-sinc filter (32 taps, Blackman-Harris, 512 phases interpolated), cut off just under the lower of the two
// Nyquist rates; the same rate in and out passes the samples through untouched. One thread.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace fm4::music {

class Resampler {
 public:
  static constexpr int kTaps = 32;

  // A new stream from `in_rate` to `out_rate`; what was buffered is dropped.
  void Reset(uint32_t in_rate, uint32_t out_rate);
  uint32_t in_rate() const { return in_rate_; }

  // Stereo frames in (interleaved L R).
  void Push(const float* frames, size_t count);
  // The stream ends: the filter's tail is pushed out with silence, so every input frame is in the output.
  void Finish();
  // Up to `count` stereo frames out; the number given.
  size_t Pull(float* out, size_t count);
  // Frames Pull can give now.
  size_t Available() const;

 private:
  void BuildTable();

  uint32_t in_rate_ = 0, out_rate_ = 0;
  bool pass_ = true;
  std::vector<float> table_;  // (kPhases + 1) rows of kTaps
  std::vector<float> input_;  // stereo frames: kTaps / 2 frames of history, then what was pushed
  size_t consumed_ = 0;       // input frames fully behind the filter, still in input_
  uint64_t step_ = 0;         // the position of the next output frame in input frames, times out_rate_ (from base)
  size_t base_ = 0;           // input_'s frame the position counts from
  size_t pass_read_ = 0;      // pass-through: frames of input_ already given
};

}  // namespace fm4::music
