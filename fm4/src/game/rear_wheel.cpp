// A wheel package's own rear wheel model on the rear axle (game\rear_wheel.h): for a port whose source car has a
// different wheel on each axle (a deeper rear dish), asked for by the wheel's package. Any car can ask, by data.
//
// What FM4 does (default.xex 0.0.4.8, from static analysis of the recompiled code):
// - sub_8290A860 (the car model load job's wheels and tyres, called from sub_82917828 "CarModel:LoadWorkResource") builds
//   game:\media\wheels\ + the configuration's +0x6A0 name (the fitted wheel's List_Wheels.MediaName) and loads that
//   wheel's model twice: slot A from <wheel>\<wheel>.carbin, slot B (sub_82902CF8 at 8290B014, into model +0x22C0) from
//   <wheel>_rightside\<wheel>_rightside.carbin when the file system says it exists (its vtable +84, 8290AF9C): then the
//   flag byte loader +0x9970 is 1 (8290AFB8); else slot B takes slot A's path and the flag is 0 (8290AFDC). Both slots
//   take wheel.xds / wheel_LOD0.xds from the front wheel's folder. FM4's own disc has two such files
//   (LAM_Reventon_08_rightside, MER_SLR_05_rightside): handed wheels.
// - sub_82909730(phase, loader, ...) is the binder (reached through a function pointer). Phase 2 (829097A0), with the
//   model at loader +0x940 and its set (0 or 1) at model +0xB90: A = model + 0xBA0 + set * 0x6F0, B = model + 0x1980 +
//   set * 0x6F0; it writes model +0x3540 = A and +0x3548 = B, then with the flag 0 +0x3544 = A and +0x354C = B (A on the
//   front pair, B on the rear), with the flag set +0x3544 = B and +0x354C = A (A on the left, B on the right). The flag
//   has no other reader in the recompiled code (its offset searched in both addressing forms).
// - The wheel order is front left, front right, rear right, rear left: sub_82913988 sizes wheels 0 and 1 from the
//   configuration's front block (+0x6A0) and 2 and 3 from the rear block (+0x760), each with the head floats of the model
//   bound to it (sub_828F8858); the draw sub_823170B8 mirrors wheels 1 and 2 (x scale -1).
//
// The hook: in phase 2, when the loader's fitted wheel is one whose package carries the marker, the flag goes to 0 before
// FM4's binder runs, so slot A (the front model) draws on the front pair and slot B (the package's `_rightside` model) on
// the rear pair, each sized by its own head floats. Every other wheel (all of FM4's, every other port, an aftermarket
// wheel: another MediaName) is bound by FM4 as before. With no package asking, the hook calls the original and returns.
//
// The marker: RearWheel.xml in the wheel's folder of a content package's loose folder,
// Media\DLCZips\<tag>_pri_65\Media\Wheels\<wheel MediaName>\RearWheel.xml (beside the package's zip, where the host can
// read it; FM4 never asks for it; folder names in any case):
//   <RearWheel Slot="rightside"/>
// Read at start, and again at a model's binding when the last read is more than a few seconds old (a pack installed while
// the game runs). scripts\data\fm23car.py writes it, with the rear model, for registry "wheel_rear".
#include "game/rear_wheel.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <system_error>
#include <unordered_set>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/path_text.h"

REX_EXTERN(__imp__sub_82909730);  // a car model's wheel binder (phase, loader, ...)

namespace fm4::rear_wheel {
namespace {

constexpr uint32_t kPhaseBind = 2;          // the binder's phase that writes the four wheel models
[[maybe_unused]] constexpr uint32_t kLoaderModel = 0x940;    // the model inside its loader
constexpr uint32_t kLoaderConfig = 0x50;    // the configuration the model was loaded with
constexpr uint32_t kConfigWheel = 0x6A0;    // std::string: the fitted wheel's List_Wheels.MediaName
constexpr uint32_t kLoaderSideFlag = 0x9970;  // 1: slot B came from a `_rightside` file (bind left / right)
[[maybe_unused]] constexpr uint32_t kModelWheels = 0x3540;   // the four wheel model pointers
constexpr uint32_t kMaxName = 64;

std::mutex g_mutex;
std::filesystem::path g_content;
std::unordered_set<std::string> g_wheels;   // lower-case MediaNames whose package carries a rear model (under g_mutex)
std::unordered_set<std::string> g_logged;   // wheels whose first binding was logged (under g_mutex)
std::chrono::steady_clock::time_point g_scanned{};
std::atomic<bool> g_any{false};

uint32_t Load32(const uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, base + a, 4);
  return __builtin_bswap32(v);
}

std::string Lower(std::string s) {
  for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// The folder in `dir` named `name` (lower case) in any case, or empty.
std::filesystem::path Child(const std::filesystem::path& dir, const std::string& name) {
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
    if (e.is_directory(ec) && Lower(fm4::PathText(e.path().filename())) == name) return e.path();
  }
  return {};
}

bool IsMarker(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return false;
  std::stringstream ss;
  ss << in.rdbuf();
  const std::string text = ss.str();
  const size_t root = text.find("<RearWheel");
  return root != std::string::npos && text.find("Slot=\"rightside\"", root) != std::string::npos;
}

// Every package's loose Media\Wheels\*\RearWheel.xml (under g_mutex).
void ScanLocked() {
  g_wheels.clear();
  std::error_code ec;
  if (!g_content.empty() && std::filesystem::is_directory(g_content, ec)) {
    for (const auto& package : std::filesystem::directory_iterator(g_content, ec)) {
      const std::filesystem::path zips = package.path() / "Media" / "DLCZips";
      if (!std::filesystem::is_directory(zips, ec)) continue;
      for (const auto& loose : std::filesystem::directory_iterator(zips, ec)) {
        if (!loose.is_directory(ec)) continue;
        const std::filesystem::path media = Child(loose.path(), "media");
        const std::filesystem::path wheels = media.empty() ? media : Child(media, "wheels");
        if (wheels.empty()) continue;
        for (const auto& wheel : std::filesystem::directory_iterator(wheels, ec)) {
          if (!wheel.is_directory(ec)) continue;
          const std::filesystem::path file = wheel.path() / "RearWheel.xml";
          if (std::filesystem::is_regular_file(file, ec) && IsMarker(file)) {
            g_wheels.insert(Lower(fm4::PathText(wheel.path().filename())));
          }
        }
      }
    }
  }
  g_scanned = std::chrono::steady_clock::now();
  g_any.store(!g_wheels.empty(), std::memory_order_relaxed);
}

// The loader's fitted wheel (its configuration's WheelMediaName), lower case, or empty.
std::string FittedWheel(const uint8_t* base, uint32_t loader) {
  if (loader < 0x00100000u || loader >= 0xD0000000u || (loader & 0x3)) return {};
  const uint32_t s = loader + kLoaderConfig + kConfigWheel;
  const uint32_t size = Load32(base, s + 0x10), capacity = Load32(base, s + 0x14);
  if (size == 0 || size > kMaxName || capacity < size) return {};
  const uint32_t text = capacity >= 0x10 ? Load32(base, s) : s;
  if (text < 0x00010000u || text >= 0xE0000000u) return {};
  return Lower(std::string(reinterpret_cast<const char*>(base + text), size));
}

}  // namespace

void Initialize(const std::filesystem::path& content_packages) {
  std::lock_guard lock(g_mutex);
  g_content = content_packages;
  ScanLocked();
  std::string names;
  for (const std::string& w : g_wheels) names += (names.empty() ? "" : ", ") + w;
  REXLOG_INFO("[rear wheel] {} wheel(s) with a rear model of their own{}{}", g_wheels.size(),
              names.empty() ? "" : ": ", names);
}

}  // namespace fm4::rear_wheel

REX_HOOK_RAW(sub_82909730) {
  using namespace fm4::rear_wheel;
  if (ctx.r3.u32 != kPhaseBind) {
    __imp__sub_82909730(ctx, base);
    return;
  }
  {
    std::lock_guard lock(g_mutex);
    if (std::chrono::steady_clock::now() - g_scanned > std::chrono::seconds(5)) ScanLocked();
  }
  if (!g_any.load(std::memory_order_relaxed)) {
    __imp__sub_82909730(ctx, base);
    return;
  }
  const uint32_t loader = ctx.r4.u32;
  const std::string wheel = FittedWheel(base, loader);
  bool marked = false;
  if (!wheel.empty()) {
    std::lock_guard lock(g_mutex);
    marked = g_wheels.count(wheel) != 0;
  }
  if (!marked) {
    __imp__sub_82909730(ctx, base);
    return;
  }
  // a `_rightside` model was found (flag 1): bound front / rear; none (flag 0): slot B is the front model, as FM4 has it
  const bool rear_model = base[loader + kLoaderSideFlag] != 0;
  base[loader + kLoaderSideFlag] = 0;
  __imp__sub_82909730(ctx, base);
#if FM4EVER_DEV_TOOLS
  // Development builds: every binding of a marked wheel (loads only, not every frame), with the four pointers written
  const uint32_t model = loader + kLoaderModel;
  REXLOG_INFO("[rear wheel] {} loader {:08X}: {} -> wheels {:08X} {:08X} {:08X} {:08X} (returned {})", wheel, loader,
              rear_model ? "its rear model on the rear pair" : "no _rightside model found, the front model on all four",
              Load32(base, model + kModelWheels), Load32(base, model + kModelWheels + 4),
              Load32(base, model + kModelWheels + 8), Load32(base, model + kModelWheels + 12), ctx.r3.u32);
#else
  std::lock_guard lock(g_mutex);
  if (g_logged.insert(wheel).second) {
    REXLOG_INFO("[rear wheel] {}: {}", wheel,
                rear_model ? "its rear model on the rear pair" : "no _rightside model found, the front model on all four");
  }
#endif
}
