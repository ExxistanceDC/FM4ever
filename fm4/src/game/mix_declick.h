// Mix-block de-click: an original-game flaw, fixed in the base port.
//
// FM4's sound engine starts, stops and re-seeks voices on its 256-sample mix-block edges with no
// fade, so the final mix steps there: about 10 clicks a minute in a race, more on the rev limiter
// and through shifts. Every mixed frame passes through
// 0x82C61008 just before XAudioSubmitRenderDriverFrame (game\mix_frame_hook.cpp), and this
// smooths a step at the frame's start there:
//
//   per channel, the second difference over the frame's first 5 samples (with the previous frame's
//   last two samples before them) against 6 times the previous frame's RMS second difference, and
//   above 0.003: a step. Its size is the mean of the jump against the line through the two samples
//   before it and the jump against the line through the two after it. It is faded out over 128
//   samples (raised cosine), and samples 0..3 are redrawn as a cubic Hermite from the last sample
//   before the frame (with its slope) to sample 4 (with its slope). A frame with no step is left
//   untouched, bit for bit.
//
// No latency (the frame is changed in place), no state beyond 3 numbers a channel. Written from
// the description of i2kiselev/fm4-static-recomp pull request 58 (no code taken); the offline model it must
// match is a development script's declick().
#pragma once

#include <cstdint>

namespace fm4::mix_declick {

constexpr int kChannels = 6;      // FL FR C LFE SL SR, as the guest mixes them
constexpr int kFrameSamples = 256;
constexpr double kStepRatio = 6.0;      // the step test: peak second difference against the roughness
constexpr double kStepFloor = 0.003;    // and at least this
constexpr int kFadeSamples = 128;       // the step fades out over this many samples
constexpr int kBridgeSamples = 4;       // samples 0..3 redrawn

struct State {
  bool primed = false;                   // the previous frame's samples are known
  double last[kChannels][2] = {};        // its last two samples, per channel (original values)
  double roughness[kChannels] = {};      // its RMS second difference, per channel
  void Reset() { primed = false; }
};

// Smooths the frame (planar, host-order floats) in place; returns how many channels it changed.
// The first frame after a Reset only primes the state.
int Process(float frame[kChannels][kFrameSamples], State& state);

}  // namespace fm4::mix_declick
