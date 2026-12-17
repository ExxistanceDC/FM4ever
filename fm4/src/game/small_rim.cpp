// Aftermarket rims at a car's own rim size below 14 inches, their faces flush with its tyres
// (game\small_rim.h, game\small_rim_rules.h): for a port whose stock rim is smaller than FM4 draws a shop rim
// (the 1965 MINI's 10 inches, the Abarth 595's 12), asked for by the car's package. Any car can ask, by data.
//
// What FM4 does (default.xex 0.0.4.8, from static analysis):
// - A shop rim is a template: its LOD0 is modelled at 14 inches with a 24-inch target per vertex, and the wheel vertex
//   shader (BBD01C26B1C45733) draws P + c120.x (target - P), with no clamp. The LOD0 tyre's shader (6F4E8AB8EBF295C1)
//   moves its vertices by the same weight toward its own rim target.
// - sub_828F8858 fills each wheel's sizing block (model + 0x3570 + wheel * 0x60, from sub_82913988 at a set's load):
//   +0x10 the wheel's x scale (tyre width / the model's width), +0x14 the rim scale, +0x40..+0x54 a copy of the
//   model's sizes (+0x44 its rim diameter, +0x50 its width, +0x54 a tyre offset). sub_823170B8 draws the wheel with
//   x scale +0x10 and the LOD0 tyre with x scale +0x10 x +0x50 and x offset +0x54 / +0x50 (823171EC-82317208).
// - sub_823165B8 (once per wheel, from sub_823170B8 at 82317908, before that wheel's draws; its calls only set
//   constants) computes the rim weight from the block (rim diameter = +0x44 x +0x14) as
//   clamp01((diameter - 0.3556) x 3.937008) and stores it in the vertex constant shadow at +0xF00 (c120.x; the shadow
//   is sub_82314658's result: the scene at 0x82DC387C, its +0x1EC0 or +0x1EC4 by the thread's byte +8, then +0x14).
//   Under 14 inches the clamp gives 0: the rim is drawn at 14 inches.
// - sub_8290A860 loads a car's wheels and tyre together whenever its wheel changes; the tyre's load goes through
//   sub_82902CF8 with the debug name "SharedTire" (0x82151558), its request at loader + 0x9974, the configuration at
//   loader + 0x50 (+0 the car's MediaName, +0x6A0 the fitted wheel's), the model at loader + 0x940.
//
// The hooks: at the tyre load, a car that has SmallRim.xml (its stock wheel named as the car) and another wheel fitted
// is noted by its model, with that rim's depth factor from the file (1 when the rim is not listed); the stock wheel or
// no file clears the note. After sub_828F8858, a noted model's blocks get the depth: the wheel's x scale times the
// factor, the tyre's two values divided by it, so only the rim gets shallower and its face meets the tyre's sidewall.
// After sub_823165B8, a noted model's c120.x becomes (inches - 14) / 10 when that is below 0, so the shop rim's morph
// shrinks it to the car's real size; the car's own tyre ships with a neutral rim channel, so the weight leaves it as it
// is. Every other car, and every rim of 14 inches or more, keeps FM4's values.
//
// The file: Media\DLCZips\<tag>_pri_65\Media\Wheels\<car MediaName>\SmallRim.xml in a content package's loose folder
// (beside the zip, where the host reads it; FM4 never asks for it; folder names in any case). Read at start, and again at
// a tyre load when the last read is more than a few seconds old. scripts\data\hzcar.py writes it (hzmodelfix.
// small_rim_xml, the factors from small_rim_depth.json).
#include "game/small_rim.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "app/path_text.h"
#include "game/guest_call.h"
#include "game/small_rim_rules.h"

REX_EXTERN(__imp__sub_82902CF8);  // queue a model load (request, file system, path std::string, slot, debug name, ...)
REX_EXTERN(__imp__sub_828F8858);  // one wheel's sizing block (wheel model, width mm, aspect, rim inches, block)
REX_EXTERN(__imp__sub_823165B8);  // one wheel's draw constants (..., the wheel's sizing block in r10)

namespace fm4::small_rim {
namespace {

constexpr uint32_t kSharedTireName = 0x82151558;  // "SharedTire"
constexpr uint32_t kRequestInLoader = 0x9974;     // sub_8290A860's request: loader + 0x9974 (8290B32C-8290B33C)
constexpr uint32_t kLoaderConfig = 0x50;          // the configuration the model is loaded with
constexpr uint32_t kLoaderModel = 0x940;          // the model inside its loader
constexpr uint32_t kConfigCar = 0x0;              // std::string: the car's MediaName
constexpr uint32_t kConfigWheel = 0x6A0;          // std::string: the fitted wheel's List_Wheels.MediaName
constexpr uint32_t kBlockXScale = 0x10, kBlockRimScale = 0x14, kBlockModelRim = 0x44;
constexpr uint32_t kBlockTyreWidth = 0x50, kBlockTyreOffset = 0x54;
constexpr uint32_t kScenePointer = 0x82DC387C;    // sub_82314658's argument
constexpr uint32_t kShadowC120 = 0xF00;           // c120 in the vertex constant shadow
constexpr uint32_t kMaxText = 260;

std::mutex g_mutex;
std::filesystem::path g_content;
std::unordered_map<std::string, std::unordered_map<std::string, float>> g_cars;  // lower-case car: {rim: depth}
std::chrono::steady_clock::time_point g_scanned{};
std::unordered_map<uint32_t, float> g_models;  // models with a shop rim fitted on a car that asks: its depth
#if !FM4EVER_DEV_TOOLS
std::unordered_set<std::string> g_logged;  // "<car>|<wheel>" pairs logged once
#endif
std::atomic<bool> g_any_car{false};
std::atomic<bool> g_any_model{false};

bool Plausible(uint32_t a) { return a >= 0x00010000u && a < 0xE0000000u; }

// A guest std::string (+0 the text or, from 16 characters on, a pointer to it; +0x10 the length; +0x14 the capacity).
std::string Text(const uint8_t* base, uint32_t s) {
  if (!Plausible(s)) return {};
  const uint32_t size = guest::Load32(base, s + 0x10), capacity = guest::Load32(base, s + 0x14);
  if (size == 0 || size > kMaxText || capacity < size) return {};
  const uint32_t text = capacity >= 0x10 ? guest::Load32(base, s) : s;
  if (!Plausible(text)) return {};
  return std::string(reinterpret_cast<const char*>(base + text), size);
}

float LoadFloat(const uint8_t* base, uint32_t a) {
  const uint32_t v = guest::Load32(base, a);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}

void StoreFloat(uint8_t* base, uint32_t a, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  guest::Store32(base, a, v);
}

// The folder in `dir` named `name` (lower case) in any case, or empty.
std::filesystem::path Child(const std::filesystem::path& dir, const std::string& name) {
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
    if (e.is_directory(ec) && Lower(fm4::PathText(e.path().filename())) == name) return e.path();
  }
  return {};
}

// Every package's loose Media\Wheels\*\SmallRim.xml (under g_mutex).
void ScanLocked() {
  g_cars.clear();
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
        for (const auto& car : std::filesystem::directory_iterator(wheels, ec)) {
          if (!car.is_directory(ec)) continue;
          std::ifstream in(car.path() / "SmallRim.xml", std::ios::binary);
          if (!in) continue;
          std::stringstream ss;
          ss << in.rdbuf();
          if (auto rims = ParseSmallRim(ss.str())) g_cars[Lower(fm4::PathText(car.path().filename()))] = *rims;
        }
      }
    }
  }
  g_scanned = std::chrono::steady_clock::now();
  g_any_car.store(!g_cars.empty(), std::memory_order_relaxed);
}

// The depth of the noted model whose blocks hold `block`, or 0.
float NotedDepth(uint32_t block) {
  std::lock_guard lock(g_mutex);
  for (const auto& [model, depth] : g_models) {
    if (BlockOfModel(block, model)) return depth;
  }
  return 0.0f;
}

}  // namespace

void Initialize(const std::filesystem::path& content_packages) {
  std::lock_guard lock(g_mutex);
  g_content = content_packages;
  ScanLocked();
  std::string names;
  for (const auto& [car, rims] : g_cars) names += (names.empty() ? "" : ", ") + car;
  REXLOG_INFO("[small rim] {} car(s) draw shop rims at their own size{}{}", g_cars.size(), names.empty() ? "" : ": ",
              names);
}

}  // namespace fm4::small_rim

// The tyre load: which models have a shop rim fitted on a car that asks, and that rim's depth.
REX_HOOK_RAW(sub_82902CF8) {
  using namespace fm4::small_rim;
  if (ctx.r7.u32 != kSharedTireName || ctx.r3.u32 < kRequestInLoader) {
    __imp__sub_82902CF8(ctx, base);
    return;
  }
  const uint32_t loader = ctx.r3.u32 - kRequestInLoader;
  const uint32_t model = loader + kLoaderModel;
  {
    std::lock_guard lock(g_mutex);
    if (std::chrono::steady_clock::now() - g_scanned > std::chrono::seconds(5)) ScanLocked();
  }
  float depth = 0.0f;
  std::string car, wheel;
  if (g_any_car.load(std::memory_order_relaxed)) {
    car = Text(base, loader + kLoaderConfig + kConfigCar);
    wheel = Text(base, loader + kLoaderConfig + kConfigWheel);
    if (ShopRimFitted(car, wheel)) {
      std::lock_guard lock(g_mutex);
      const auto c = g_cars.find(Lower(car));
      if (c != g_cars.end()) {
        const auto r = c->second.find(Lower(wheel));
        depth = r == c->second.end() ? 1.0f : r->second;
      }
    }
  }
  {
    std::lock_guard lock(g_mutex);
    if (depth > 0.0f) {
      g_models[model] = depth;
#if FM4EVER_DEV_TOOLS
      REXLOG_INFO("[small rim] {} with {}: shop rim at the car's own size, depth x{:.4f} (model {:08X})", car, wheel,
                  depth, model);
#else
      if (g_logged.insert(Lower(car) + "|" + Lower(wheel)).second) {
        REXLOG_INFO("[small rim] {} with {}: shop rim at the car's own size, depth x{:.4f}", car, wheel, depth);
      }
#endif
    } else {
      g_models.erase(model);
    }
    g_any_model.store(!g_models.empty(), std::memory_order_relaxed);
  }
  __imp__sub_82902CF8(ctx, base);
}

// One wheel's sizing block: a noted model's shop rim made shallower, its tyre left where it is.
REX_HOOK_RAW(sub_828F8858) {
  using namespace fm4::small_rim;
  const uint32_t block = ctx.r7.u32;
  __imp__sub_828F8858(ctx, base);
  if (!g_any_model.load(std::memory_order_relaxed) || !Plausible(block)) return;
  const float depth = NotedDepth(block);
  if (!(depth > 0.0f && depth < 1.0f)) return;
  const Block b = WithDepth({LoadFloat(base, block + kBlockXScale), LoadFloat(base, block + kBlockTyreWidth),
                             LoadFloat(base, block + kBlockTyreOffset)},
                            depth);
  StoreFloat(base, block + kBlockXScale, b.x_scale);
  StoreFloat(base, block + kBlockTyreWidth, b.tyre_width);
  StoreFloat(base, block + kBlockTyreOffset, b.tyre_offset);
}

// One wheel's draw constants: c120.x below 0 for a noted model's shop rim under 14 inches.
REX_HOOK_RAW(sub_823165B8) {
  using namespace fm4::small_rim;
  const uint32_t block = ctx.r10.u32;
  const uint64_t r13 = ctx.r13.u64;
  __imp__sub_823165B8(ctx, base);
  if (!g_any_model.load(std::memory_order_relaxed) || !Plausible(block) || NotedDepth(block) <= 0.0f) return;
  const auto weight = WeightBelow14(LoadFloat(base, block + kBlockModelRim) * LoadFloat(base, block + kBlockRimScale));
  if (!weight) return;
  // sub_82314658: the scene's shadow for this thread
  const uint32_t tls = fm4::guest::Load32(base, uint32_t(r13));
  const uint32_t scene = fm4::guest::Load32(base, kScenePointer);
  if (!Plausible(tls) || !Plausible(scene)) return;
  const uint32_t set = fm4::guest::Load32(base, scene + (base[tls + 8] ? 0x1EC4u : 0x1EC0u));
  if (!Plausible(set)) return;
  const uint32_t shadow = fm4::guest::Load32(base, set + 0x14);
  if (!Plausible(shadow)) return;
  StoreFloat(base, shadow + kShadowC120, *weight);
}
