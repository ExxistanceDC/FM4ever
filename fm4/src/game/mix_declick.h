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
//
// The cut rule (fm4_mix_declick_cuts, on by default, false to compare with the old sound): a
// frame whose first 8 samples are all within 0.0001 of zero (-80 dBFS), after a frame that ended on
// at least 0.0003 (-70 dBFS) and 8 times that, is a sound stopped dead on the frame edge into
// silence, and is smoothed like a step whatever its size. The 0.003 floor and the roughness test
// miss those when the sound is quiet: the menu ticks of GitHub issue 12's video (FM4's UI_Nav_Move,
// cut after 6 blocks at about -45 dBFS). A frame that
// starts near zero after one that ended on a clear level cannot be a smooth signal: no waveform
// drops from 0.0003 to under 0.0001 in one sample and stays there for 8.
#pragma once

#include <cstdint>

namespace fm4::mix_declick {

constexpr int kChannels = 6;      // FL FR C LFE SL SR, as the guest mixes them
constexpr int kFrameSamples = 256;
constexpr double kStepRatio = 6.0;      // the step test: peak second difference against the roughness
constexpr double kStepFloor = 0.003;    // and at least this
constexpr int kFadeSamples = 128;       // the step fades out over this many samples
constexpr int kBridgeSamples = 4;       // samples 0..3 redrawn
constexpr int kCutSamples = 8;          // the cut rule: this many samples at the frame's start
constexpr double kCutQuiet = 0.0001;    //   all within this of zero
constexpr double kCutLevel = 0.0003;    //   after a frame that ended on at least this
constexpr double kCutRatio = 8.0;       //   and this many times the quiet samples' largest

struct State {
  bool primed = false;                   // the previous frame's samples are known
  double last[kChannels][2] = {};        // its last two samples, per channel (original values)
  double roughness[kChannels] = {};      // its RMS second difference, per channel
  void Reset() { primed = false; }
};

// Smooths the frame (planar, host-order floats) in place; returns how many channels it changed.
// The first frame after a Reset only primes the state. cuts: the cut rule as well (off: exactly as
// before it existed).
int Process(float frame[kChannels][kFrameSamples], State& state, bool cuts = false);

}  // namespace fm4::mix_declick
