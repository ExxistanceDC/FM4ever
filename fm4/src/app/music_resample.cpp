// Windowed-sinc sample-rate conversion for the custom-music player (app\music_resample.h).
#include "app/music_resample.h"

#include <algorithm>
#include <cmath>

namespace fm4::music {
namespace {

constexpr int kPhases = 512;
constexpr int kHalf = Resampler::kTaps / 2;
constexpr double kPi = 3.14159265358979323846;

double BlackmanHarris(double x) {  // x in [-1, 1]
  const double t = (x + 1.0) * 0.5;  // 0..1
  return 0.35875 - 0.48829 * std::cos(2 * kPi * t) + 0.14128 * std::cos(4 * kPi * t) -
         0.01168 * std::cos(6 * kPi * t);
}

}  // namespace

void Resampler::Reset(uint32_t in_rate, uint32_t out_rate) {
  in_rate_ = in_rate;
  out_rate_ = out_rate;
  pass_ = in_rate == out_rate || in_rate == 0 || out_rate == 0;
  input_.clear();
  consumed_ = 0;
  pass_read_ = 0;
  step_ = 0;
  base_ = 0;
  if (!pass_) {
    input_.assign(size_t(kHalf - 1) * 2, 0.0f);  // history: the first output frame sits on the first input frame
    base_ = kHalf - 1;
    BuildTable();
  }
}

void Resampler::BuildTable() {
  // Cut-off: the lower Nyquist rate, a little under it so the transition band stays below.
  const double cutoff = 0.92 * std::min(1.0, double(out_rate_) / double(in_rate_));
  table_.assign(size_t(kPhases + 1) * kTaps, 0.0f);
  for (int p = 0; p <= kPhases; ++p) {
    const double frac = double(p) / kPhases;
    double sum = 0.0;
    float* row = table_.data() + size_t(p) * kTaps;
    for (int k = 0; k < kTaps; ++k) {
      const double x = double(k - (kHalf - 1)) - frac;  // the tap's distance from the output position
      const double w = std::fabs(x) >= kHalf ? 0.0 : BlackmanHarris(x / kHalf);
      const double a = cutoff * x;
      const double s = std::fabs(a) < 1e-12 ? 1.0 : std::sin(kPi * a) / (kPi * a);
      row[k] = float(cutoff * s * w);
      sum += row[k];
    }
    for (int k = 0; k < kTaps; ++k) row[k] = float(row[k] / sum);  // unity gain at DC for every phase
  }
}

void Resampler::Push(const float* frames, size_t count) { input_.insert(input_.end(), frames, frames + count * 2); }

void Resampler::Finish() {
  if (!pass_) input_.resize(input_.size() + size_t(kHalf) * 2, 0.0f);
}

size_t Resampler::Available() const {
  const size_t frames = input_.size() / 2;
  if (pass_) return frames - pass_read_;
  // An output frame at input position i + f needs frames up to i + kHalf: outputs m = 0, 1, ... while
  // base_ + (step_ + m * in) / out + kHalf < frames.
  if (frames <= base_ + kHalf) return 0;
  const uint64_t limit = uint64_t(frames - base_ - kHalf) * out_rate_;
  if (limit <= step_) return 0;
  return size_t((limit - step_ + in_rate_ - 1) / in_rate_);
}

size_t Resampler::Pull(float* out, size_t count) {
  if (pass_) {
    const size_t n = std::min(count, input_.size() / 2 - pass_read_);
    std::copy_n(input_.data() + pass_read_ * 2, n * 2, out);
    pass_read_ += n;
    if (pass_read_ >= 8192) {
      input_.erase(input_.begin(), input_.begin() + ptrdiff_t(pass_read_ * 2));
      pass_read_ = 0;
    }
    return n;
  }
  const size_t frames = input_.size() / 2;
  size_t n = 0;
  while (n < count) {
    const uint64_t whole = step_ / out_rate_;
    const size_t i = base_ + size_t(whole);
    if (i + kHalf >= frames) break;
    const double f = double(step_ - whole * out_rate_) / double(out_rate_) * kPhases;
    const int p = std::min(int(f), kPhases - 1);
    const float t = float(f - p);
    const float* a = table_.data() + size_t(p) * kTaps;
    const float* b = a + kTaps;
    const float* x = input_.data() + (i - (kHalf - 1)) * 2;
    float l = 0.0f, r = 0.0f;
    for (int k = 0; k < kTaps; ++k) {
      const float h = a[k] + (b[k] - a[k]) * t;
      l += x[k * 2] * h;
      r += x[k * 2 + 1] * h;
    }
    out[n * 2] = l;
    out[n * 2 + 1] = r;
    ++n;
    step_ += in_rate_;
  }
  // Drop the input frames the filter has passed, now and then.
  const size_t keep_from = base_ + size_t(step_ / out_rate_) - (kHalf - 1);
  if (keep_from >= 8192) {
    input_.erase(input_.begin(), input_.begin() + ptrdiff_t(keep_from * 2));
    // The next output's whole frame (base_ + step_ / out_rate_) is now kHalf - 1 frames in.
    step_ %= out_rate_;
    base_ = kHalf - 1;
  }
  return n;
}

}  // namespace fm4::music
