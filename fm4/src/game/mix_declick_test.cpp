// Unit test of the mix-block de-click (game\mix_declick.h): built only when asked for,
// then run:
//   cmake --build out\fm4 --target fm4_mix_declick_test
//   out\fm4\fm4_mix_declick_test.exe                     (exit code 0 = every case passed)
//   out\fm4\fm4_mix_declick_test.exe <in> <out> [cuts] de-clicks a frame dump
//       format: 256 x 6 big-endian floats per frame, channel after channel), for comparison with
//       after channel), for comparison with offline model; cuts: with the cut rule
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "game/mix_declick.h"

using namespace fm4::mix_declick;

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    ++g_failed;
  }
}

using Frame = float[kChannels][kFrameSamples];

// An engine-like test signal: a few harmonics of a slowly gliding tone, different per channel.
double Signal(int ch, long n) {
  const double t = n / 48000.0;
  const double f = 110.0 + 20.0 * std::sin(0.7 * t) + 15.0 * ch;
  double v = 0;
  for (int k = 1; k <= 6; ++k) v += 0.25 / k * std::sin(2 * 3.141592653589793 * f * k * t + ch);
  return v;
}

void Fill(Frame& frame, long frame_index, int step_channel = -1, long step_from = -1, double step = 0) {
  for (int ch = 0; ch < kChannels; ++ch) {
    for (int i = 0; i < kFrameSamples; ++i) {
      const long n = frame_index * kFrameSamples + i;
      double v = Signal(ch, n);
      if (ch == step_channel && n >= step_from) v += step;
      frame[ch][i] = static_cast<float>(v);
    }
  }
}

double MaxSecondDifferenceAtStart(const float* previous, const float* frame) {
  const double h[7] = {previous[kFrameSamples - 2], previous[kFrameSamples - 1], frame[0], frame[1],
                       frame[2], frame[3], frame[4]};
  double peak = 0;
  for (int k = 0; k < 5; ++k) peak = std::max(peak, std::fabs(h[k + 2] - 2 * h[k + 1] + h[k]));
  return peak;
}

void TestSmoothSignalUntouched() {
  State state;
  int changed = 0;
  bool identical = true;
  for (long f = 0; f < 400; ++f) {
    Frame frame, original;
    Fill(frame, f);
    std::memcpy(original, frame, sizeof(frame));
    changed += Process(frame, state);
    identical = identical && std::memcmp(original, frame, sizeof(frame)) == 0;
  }
  Check(changed == 0, "a smooth signal: no frame changed");
  Check(identical, "a smooth signal: bit-identical");
}

// A step of `step` in one channel from frame 100's first sample: that channel's start is smoothed,
// the other channels stay bit-identical.
void TestStep(int channel, double step) {
  State state;
  Frame previous{};
  bool others_identical = true;
  int changed_frames = 0;
  double before = 0, after = 0, steady = 0;
  for (long f = 0; f < 200; ++f) {
    Frame frame, original;
    Fill(frame, f, channel, 100L * kFrameSamples, step);
    std::memcpy(original, frame, sizeof(frame));
    if (f == 100) before = MaxSecondDifferenceAtStart(previous[channel], original[channel]);
    changed_frames += Process(frame, state) > 0;
    for (int ch = 0; ch < kChannels; ++ch) {
      if (ch != channel && std::memcmp(original[ch], frame[ch], sizeof(frame[ch])) != 0) {
        others_identical = false;
      }
    }
    if (f == 100) after = MaxSecondDifferenceAtStart(previous[channel], frame[channel]);
    if (f == 99) steady = MaxSecondDifferenceAtStart(previous[channel], original[channel]);
    std::memcpy(previous, frame, sizeof(frame));
  }
  char what[160];
  std::snprintf(what, sizeof(what), "a step of %.2f in channel %d: changed once (%d)", step, channel,
                changed_frames);
  Check(changed_frames == 1, what);
  std::snprintf(what, sizeof(what),
                "a step of %.2f in channel %d: the start's second difference %.4f -> %.4f (signal %.4f)",
                step, channel, before, after, steady);
  Check(after < before / 10 && after < 4 * steady + 1e-3, what);
  std::snprintf(what, sizeof(what), "a step in channel %d: the other channels bit-identical", channel);
  Check(others_identical, what);
}

// The cut rule: a quiet tone stopped dead on frame 50's edge into digital silence, in
// channel `channel` only, at `level` peak. Without the rule it is below the 0.003 floor and left
// alone; with it, that one start is smoothed and nothing else changes.
void TestQuietCut(int channel, double level) {
  for (int cuts = 0; cuts < 2; ++cuts) {
    State state;
    Frame previous{};
    int changed_frames = 0;
    bool others_identical = true;
    double before = 0, after = 0;
    for (long f = 0; f < 80; ++f) {
      Frame frame{}, original;
      for (int i = 0; i < kFrameSamples && f < 50; ++i) {
        const long n = f * kFrameSamples + i;
        frame[channel][i] = static_cast<float>(level * std::sin(2 * 3.141592653589793 * 700.0 * n / 48000.0 + 0.4));
      }
      std::memcpy(original, frame, sizeof(frame));
      if (f == 50) before = MaxSecondDifferenceAtStart(previous[channel], original[channel]);
      changed_frames += Process(frame, state, cuts != 0) > 0;
      if (f == 50) after = MaxSecondDifferenceAtStart(previous[channel], frame[channel]);
      for (int ch = 0; ch < kChannels; ++ch) {
        if (ch != channel && std::memcmp(original[ch], frame[ch], sizeof(frame[ch])) != 0) others_identical = false;
      }
      std::memcpy(previous, frame, sizeof(frame));
    }
    char what[200];
    std::snprintf(what, sizeof(what), "a tone of %.4f cut into silence in channel %d, cut rule %s: changed %d (want %d)",
                  level, channel, cuts ? "on" : "off", changed_frames, cuts);
    Check(changed_frames == cuts, what);
    if (cuts) {
      std::snprintf(what, sizeof(what), "the cut of %.4f in channel %d: the start's second difference %.6f -> %.6f",
                    level, channel, before, after);
      Check(after < before / 4, what);
    }
    std::snprintf(what, sizeof(what), "a cut in channel %d: the other channels bit-identical", channel);
    Check(others_identical, what);
  }
}

// The cut rule leaves alone: a smooth signal, a quiet one, a sound that ends by itself, silence.
void TestCutRuleLeavesAlone() {
  State state;
  int changed = 0;
  bool identical = true;
  for (long f = 0; f < 400; ++f) {
    Frame frame, original;
    Fill(frame, f);
    // channel 0 at -66 dBFS; channel 1 fading out over frames 100..140 and silent after; channel 2 silent
    for (int i = 0; i < kFrameSamples; ++i) {
      const long n = f * kFrameSamples + i;
      frame[0][i] = static_cast<float>(frame[0][i] * 0.0005);
      const double fade = n < 100L * kFrameSamples ? 1.0 : std::max(0.0, 1.0 - (n - 100.0 * kFrameSamples) / (40.0 * kFrameSamples));
      frame[1][i] = static_cast<float>(frame[1][i] * fade * fade);
      frame[2][i] = 0.0f;
    }
    std::memcpy(original, frame, sizeof(frame));
    changed += Process(frame, state, true);
    identical = identical && std::memcmp(original, frame, sizeof(frame)) == 0;
  }
  Check(changed == 0, "cut rule on: a smooth, a quiet, a fading and a silent channel: no frame changed");
  Check(identical, "cut rule on: bit-identical");
}

void TestResetPrimesOnly() {
  State state;
  Frame a, b;
  Fill(a, 10);
  Fill(b, 11, 0, 11L * kFrameSamples, 0.5);
  Process(a, state);
  state.Reset();
  Frame original;
  std::memcpy(original, b, sizeof(b));
  Check(Process(b, state) == 0 && std::memcmp(original, b, sizeof(b)) == 0,
        "after a reset the first frame only primes the history");
}

void TimeIt() {
  State state;
  std::vector<float> frames(200 * kChannels * kFrameSamples);
  for (long f = 0; f < 200; ++f) Fill(*reinterpret_cast<Frame*>(&frames[f * kChannels * kFrameSamples]), f);
  const int rounds = 100;
  Frame work;
  const auto start = std::chrono::steady_clock::now();
  for (int r = 0; r < rounds; ++r) {
    for (long f = 0; f < 200; ++f) {
      std::memcpy(work, &frames[f * kChannels * kFrameSamples], sizeof(work));
      Process(work, state);
    }
  }
  const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
  std::printf("cost: %.2f us a frame (%d frames; a frame lasts 5333 us)\n", us / (rounds * 200), rounds * 200);
}

int ProcessDump(const char* in_path, const char* out_path, bool cuts) {
  std::FILE* in = std::fopen(in_path, "rb");
  std::FILE* out = std::fopen(out_path, "wb");
  if (!in || !out) {
    std::printf("cannot open %s / %s\n", in_path, out_path);
    return 2;
  }
  State state;
  uint32_t words[kChannels * kFrameSamples];
  long frames = 0, changed = 0;
  while (std::fread(words, sizeof(words), 1, in) == 1) {
    Frame frame;
    for (int i = 0; i < kChannels * kFrameSamples; ++i) {
      (&frame[0][0])[i] = std::bit_cast<float>(std::byteswap(words[i]));
    }
    changed += Process(frame, state, cuts);
    for (int i = 0; i < kChannels * kFrameSamples; ++i) {
      words[i] = std::byteswap(std::bit_cast<uint32_t>((&frame[0][0])[i]));
    }
    std::fwrite(words, sizeof(words), 1, out);
    ++frames;
  }
  std::fclose(in);
  std::fclose(out);
  std::printf("%ld frames, %ld channel frame starts changed\n", frames, changed);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 3 || argc == 4) return ProcessDump(argv[1], argv[2], argc == 4 && std::strcmp(argv[3], "cuts") == 0);
  TestSmoothSignalUntouched();
  for (int ch = 0; ch < kChannels; ++ch) TestStep(ch, ch % 2 ? -0.3 : 0.2);
  TestStep(1, 0.05);
  for (int ch = 0; ch < kChannels; ++ch) TestQuietCut(ch, ch % 2 ? 0.0025 : 0.0006);
  TestCutRuleLeavesAlone();
  TestResetPrimesOnly();
  TimeIt();
  std::printf(g_failed ? "%d case(s) FAILED\n" : "all cases passed\n", g_failed);
  return g_failed ? 1 : 0;
}
