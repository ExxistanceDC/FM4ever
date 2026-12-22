// The one-off re-rate of every owned car at the first profile load after the
// TIRE GRIP fix (made cheaper, resumable and shown, 16.8), and one more of
// the owned copies of ports trimmed into R1 later (16.10). See rerate.cpp.
#pragma once

#include <cstdint>
#include <filesystem>

#include <rex/ppc/context.h>

namespace fm4::rerate {

// The signed-in profile's folder (fm4_app.cpp, before the game reads the profile): FM4ever-ratings.txt there holds
// the pass's progress and its done mark.
void SetProfileFolder(const std::filesystem::path& folder);

// The storage screen's progress ("Saving content" at the sign-in, the whole profile load: the patch merge, the
// profile's read, the one-off re-rate when it is due), for its percentage (any thread). `active` while the screen is
// up (from its first patch, or the pass, to the load's next scene); `done` of `total` cars rated so far by the pass
// (cars rated before a quit count as done); `saving` during one of the pass's profile saves; `stage` its stage's name
// (for the log); `fraction` the share of the whole screen done by estimated time (rerate_math.h ScreenState), 0 to
// 0.995, never lower than the last one handed out.
struct Progress {
  bool active = false;
  int32_t done = 0;
  int32_t total = 0;
  bool saving = false;
  const char* stage = "";
  double fraction = 0.0;
};
Progress GetProgress();

// The profile load begins / ends (the hook in rerate.cpp): the storage screen's span.
void OnProfileLoad(bool begin);
// The patch merge (the hook in rerate.cpp): patch `index` of `count` is about to be merged.
void OnPatch(int32_t index, int32_t count);
// The UI went to a scene (game\benchmark.cpp's go-to-scene hook): the storage screen ends with its load.
void OnScene();

// The rating of an owned car (sub_82412B38, the hook in optimize_log.cpp; r3 the car, lr its caller), before the
// game's: true when the call is to be skipped (inside the pass, the car load's own rating of a car the pass rates
// again once the load is done). AfterRating with the call's return address once a rating has run.
bool BeforeRating(PPCContext& ctx, uint8_t* base);
void AfterRating(uint32_t lr);

// The development build's fm4_debug_rerate_timing: what the pass's time goes to. A Scope around each hooked piece; a
// moment counts for the innermost one open. Outside the pass (or with the switch off) a Scope does nothing.
enum class Stage : uint8_t {
  kPass,          // the pass itself (the car loads' own work, the loop): what the stages below leave
  kRatingInLoad,  // sub_82412B38 called by the car load (sub_8241C8C0, return 0x8241CBCC)
  kRatingPass,    // sub_82412B38 called by the pass (return 0x824237D8)
  kRatingOther,   // sub_82412B38 from elsewhere
  kPhysics,       // the car physics struct loaded (sub_828B1560)
  kFigures,       // the figures (sub_828B37A8), less the lap simulation
  kLapSim,        // the PI's lap simulation (sub_828B2D68)
  kSql,           // a statement (CDatabase::Query, sub_8285E4F0)
  kCount
};
class Scope {
 public:
  explicit Scope(Stage stage);
  ~Scope();
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;

 private:
  bool open_ = false;
};
// The rating's caller as a stage (the return address of the call of sub_82412B38).
Stage RatingStage(uint32_t lr);

}  // namespace fm4::rerate
