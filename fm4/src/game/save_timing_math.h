// The profile save's stage timing (game\save_timing.h): which stage each moment of a save belongs to,
// the time of a stage nested in another taken out of the outer one, so the stages add up to the save's total. No
// system calls: game\stutter_log_test.cpp tests it.
#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>

namespace fm4::save_timing {

// The stages, in the order the line lists them. kRest is the time of the outermost save functions themselves (what
// no hooked stage covers: the key set-up, the profile file's commit to the content package, the hand-over).
enum Stage : uint8_t {
  kChangeLog,    // the change log's marking and hand-over (sub_82418A00, sub_8242AE50, sub_82418CA8)
  kTables,       // the tables copied into the temporary database (sub_82858DF0: attach, copy, detach)
  kSerialise,    // the temporary database's file streamed out (sub_828582E8, the parts below taken out)
  kDeflate,      // the compression of each 128 KiB chunk (sub_82CA7DB8 / sub_82C84238)
  kEncrypt,      // the security stream: AES and HMAC (sub_8296D3E8, sub_8296E360)
  kWrite,        // the file stream's writes, zero fill and close (sub_8296A2C8, sub_82968FE0, sub_8296B2A0)
  kProfileFile,  // the ForzaProfile property file built (sub_8242C7F0)
  kRest,
  kStageCount
};

inline const char* StageName(Stage s) {
  switch (s) {
    case kChangeLog: return "change log";
    case kTables: return "tables copied";
    case kSerialise: return "serialise";
    case kDeflate: return "deflate";
    case kEncrypt: return "encrypt and sign";
    case kWrite: return "file write";
    case kProfileFile: return "profile file";
    case kRest: return "rest";
    default: return "?";
  }
}

// One thread's clock of a save: Enter / Leave around each hooked stage (nested), times in ms on any steady clock.
// Each moment goes to the innermost stage open then.
class StageClock {
 public:
  static constexpr int kMaxDepth = 24;

  // Opens a stage at now_ms. False when nested too deep: the time then stays with the stage around it, and Leave is
  // not called for it.
  bool Enter(Stage stage, double now_ms) {
    if (depth_ >= kMaxDepth) return false;
    if (depth_ > 0) {
      ms_[stack_[depth_ - 1]] += now_ms - mark_;
    } else {
      start_ms_ = now_ms;
    }
    entered_[stage] = true;
    stack_[depth_++] = stage;
    mark_ = now_ms;
    return true;
  }

  // Closes the innermost stage at now_ms; true when that was the outermost (the save part is complete).
  bool Leave(double now_ms) {
    if (depth_ == 0) return false;
    ms_[stack_[depth_ - 1]] += now_ms - mark_;
    mark_ = now_ms;
    if (--depth_ == 0) {
      total_ms_ += now_ms - start_ms_;
      return true;
    }
    return false;
  }

  int depth() const { return depth_; }
  double ms(Stage s) const { return ms_[s]; }
  bool entered(Stage s) const { return entered_[s]; }
  double total_ms() const { return total_ms_; }

  // Another part of the same save (the database's, then the profile file's) added to this one.
  void Add(const StageClock& other) {
    for (int s = 0; s < kStageCount; ++s) {
      ms_[s] += other.ms_[s];
      entered_[s] = entered_[s] || other.entered_[s];
    }
    total_ms_ += other.total_ms_;
  }

  // "change log 61.0 ms, tables copied 300.2 ms, ..., rest 2.4 ms": the stages entered, rest always.
  std::string List() const {
    std::string out;
    char item[64];
    for (int s = 0; s < kStageCount; ++s) {
      if (!entered_[s] && s != kRest) continue;
      std::snprintf(item, sizeof(item), "%s%s %.1f ms", out.empty() ? "" : ", ", StageName(Stage(s)), ms_[s]);
      out += item;
    }
    return out;
  }

 private:
  std::array<double, kStageCount> ms_{};
  std::array<bool, kStageCount> entered_{};
  std::array<Stage, kMaxDepth> stack_{};
  int depth_ = 0;
  double mark_ = 0.0, start_ms_ = 0.0, total_ms_ = 0.0;
};

}  // namespace fm4::save_timing
