// Mix-block de-click: see mix_declick.h. The arithmetic follows
// an offline model's declick() step for step, in double precision, so the two agree
// to float rounding.
#include "game/mix_declick.h"

#include <algorithm>
#include <cmath>

namespace fm4::mix_declick {

namespace {

constexpr double kPi = 3.14159265358979323846;

struct Tables {
  double fade[kFadeSamples];
  double h00[kBridgeSamples], h10[kBridgeSamples], h01[kBridgeSamples], h11[kBridgeSamples];
  Tables() {
    for (int i = 0; i < kFadeSamples; ++i) {
      fade[i] = 0.5 * (1.0 + std::cos(kPi * i / kFadeSamples));
    }
    // Hermite basis at t = 1/5 .. 4/5: the bridge spans from the sample before the frame (t = 0) to
    // sample 4 (t = 1).
    for (int i = 0; i < kBridgeSamples; ++i) {
      const double t = (i + 1) / 5.0;
      const double t2 = t * t, t3 = t2 * t;
      h00[i] = 2 * t3 - 3 * t2 + 1;
      h10[i] = t3 - 2 * t2 + t;
      h01[i] = -2 * t3 + 3 * t2;
      h11[i] = t3 - t2;
    }
  }
};

const Tables& GetTables() {
  static const Tables tables;
  return tables;
}

}  // namespace

int Process(float frame[kChannels][kFrameSamples], State& state, bool cuts) {
  const Tables& tables = GetTables();
  int changed = 0;
  for (int ch = 0; ch < kChannels; ++ch) {
    float* samples = frame[ch];
    double x[kFrameSamples];
    for (int i = 0; i < kFrameSamples; ++i) x[i] = samples[i];

    // This frame's roughness, from its own samples as they came in.
    double sum = 0;
    for (int i = 2; i < kFrameSamples; ++i) {
      const double d2 = x[i] - 2.0 * x[i - 1] + x[i - 2];
      sum += d2 * d2;
    }
    const double roughness = std::sqrt(sum / (kFrameSamples - 2));

    if (state.primed) {
      const double p2 = state.last[ch][0], p1 = state.last[ch][1];
      const double h[7] = {p2, p1, x[0], x[1], x[2], x[3], x[4]};
      double peak = 0;
      for (int k = 0; k < 5; ++k) {
        peak = std::max(peak, std::fabs(h[k + 2] - 2.0 * h[k + 1] + h[k]));
      }
      bool step = peak > std::max(kStepRatio * state.roughness[ch], kStepFloor);
      if (!step && cuts && std::fabs(p1) >= kCutLevel) {
        // The cut rule (mix_declick.h): the frame starts near zero after a clear level.
        double quiet = 0;
        for (int i = 0; i < kCutSamples; ++i) quiet = std::max(quiet, std::fabs(x[i]));
        step = quiet <= kCutQuiet && std::fabs(p1) >= kCutRatio * quiet;
      }
      if (step) {
        const double x0 = x[0], x1 = x[1];
        const double step = ((x0 - (2.0 * p1 - p2)) + ((2.0 * x0 - x1) - p1)) * 0.5;
        for (int i = 0; i < kFadeSamples; ++i) x[i] -= step * tables.fade[i];
        const double v0 = p1, m0 = p1 - p2;
        const double v1 = x[4], m1 = (x[5] - x[3]) * 0.5;
        for (int i = 0; i < kBridgeSamples; ++i) {
          x[i] = tables.h00[i] * v0 + tables.h10[i] * 5.0 * m0 + tables.h01[i] * v1 +
                 tables.h11[i] * 5.0 * m1;
        }
        for (int i = 0; i < kFadeSamples; ++i) samples[i] = static_cast<float>(x[i]);
        ++changed;
      }
    }
    // The next frame's history: this frame's last two samples as they came in (the fade never
    // reaches them) and its roughness.
    state.last[ch][0] = static_cast<double>(samples[kFrameSamples - 2]);
    state.last[ch][1] = static_cast<double>(samples[kFrameSamples - 1]);
    state.roughness[ch] = roughness;
  }
  state.primed = true;
  return changed;
}

}  // namespace fm4::mix_declick
