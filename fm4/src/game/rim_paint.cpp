// A wheel that takes the car's body paint as its rim colour (game\rim_paint.h): for a port whose stock wheel
// has painted parts in the body colour (a hub cap), asked for by the wheel's package. Any car can ask, by data.
//
// What FM4 does (default.xex 0.0.4.8, from static analysis): a car model's paint is ten records (kind 0 the body, 1 the
// bonnet, 2 the mirrors, 5 the wing, 7 / 8 the glass - sub_828FBE70 maps the model's part names to them, sub_829114E8
// gives the body parts kind 0's colour as PaintColor; kind 4 the rims), each 0x90 bytes: a std::string at +0, the "set"
// byte at +0x20, the colour (vec4) at +0x30. sub_82913460(model, kind, record, loading) copies the record into the
// model (+0x520 + kind * 0x90) and applies it. For kind 4 it writes the colour into the model's tyre models' rim tint
// (CTireModel, vtable 0x82004414, +0x590): model + set * 0x6F0 + 0x1130 / 0x1F10 / 0x2CF0, set being the int at +0xB90
// while loading, else +0xB94 (0 or 1: the constructor sub_82916530 sets 1 / 0, sub_828F895C copies one to the other);
// when the record is not set (the rims never painted) it writes the tyre model's default instead (+0x5A0, (1, 1, 1, 0)
// from the constructor sub_82916348). The tyre model copies +0x590 into each wheel material's TintColor every draw
// (vtable slot 13, sub_828FC408 -> sub_822C0120). The rim pixel shader takes it on alpha-0 texels only:
// lerp(texel x tint, texel, texel alpha) x PaintScale; blur_rim / blur_lip (the spinning-wheel pictures) multiply
// their whole texel by it. sub_82913460's callers: the model's load (sub_82913988, kinds 0..8 in turn, loading 1), a
// new configuration on a loaded model (sub_82918090, loading 0), the presentation's paint change (vtable slot 55,
// sub_8295AB88: one kind, loading 0 - the paint shop's live preview) and its model swap (sub_82952ED0).
//
// The model lives only inside its loader: sub_82917778 constructs it at +0x940 (the model constructor's only call),
// next to the configuration the model was loaded with at +0x50 (a copy: sub_82917FB0 -> sub_829104B8). The
// configuration's +0x6A0 is a std::string (+0 the text or, from 16 characters on, a pointer to it; +0x10 the length;
// +0x14 the capacity) holding the fitted wheel's List_Wheels.MediaName: the configuration builder sub_823D4C40 writes
// its WheelMediaName there (+0x760 the rear wheel's, the same name).
//
// The hook: after FM4's own call for kind 0 or 4, when the model's fitted wheel is one whose package asks for the body
// paint, the rims were never painted and the body record is set, the body colour goes to the same three rim tints FM4
// writes for kind 4. Painted rims keep FM4's colour; an aftermarket wheel is another MediaName and keeps FM4's
// behaviour; every car has its own model and paint, so AI cars, replays and split screen take their own body colours.
// With no package asking (every stock car, every other port), the hook returns after the original call.
//
// The sidecar: RimPaint.xml in the wheel's folder of a content package's loose folder,
// Media\DLCZips\<tag>_pri_65\Media\Wheels\<wheel MediaName>\RimPaint.xml (beside the package's zip, where the host can
// read it; FM4 never asks for it; folder names in any case):
//   <RimPaint Source="body"/>
// or, for a wheel whose colour belongs to some of the car's factory paints, a rim colour per body colour (sRGB):
//   <RimPaint>
//     <Paint Body="RRGGBB" Rim="RRGGBB"/>
//   </RimPaint>
// The body record's colour is compared with each Body (game\rim_paint_rules.h: within a twentieth of a byte step, so a
// neighbouring colour never matches; a custom body colour that is exactly the same bytes counts as that paint). No match:
// the tyre model's own default goes back into the tint, so the wheel returns to its own colour when the paint changes on
// a shown car. Such a wheel keeps its shader settings as FM4 builds them (the Tire\ui.xml part below is for Source="body").
// Development builds log every call for a wheel that asks (kind, the body colour, tinted or left, the caller).
// Read at start, and again at a model's load when the last read is more than a few seconds old (a pack installed
// while the game runs). scripts\data\fm23car.py writes it for registry "rim_paint": "body".
#include "game/rim_paint.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cmath>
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
#include "game/color_settings.h"
#include "game/rim_paint_rules.h"
#include "game/guest_call.h"

REX_EXTERN(__imp__sub_82913460);  // a car model's paint record (model, kind, record, loading)
REX_EXTERN(__imp__sub_8240A3F8);  // a shader settings list gets its UI file appended (list std::string)
REX_EXTERN(sub_823395D8);         // std::string from a C string (string, text)
REX_EXTERN(sub_82334510);         // std::string append (string, other, position, count)
REX_EXTERN(sub_82334380);         // std::string release (string, 1, 0)
REX_EXTERN(__imp__sub_8295AB88);  // CCarPresentation slot 55: a paint change (presentation, kind, record, force, part group)
REX_EXTERN(sub_8295A878);         // CCarPresentation slot 75: re-record every draw group of the car

namespace fm4::rim_paint {
namespace {

constexpr uint32_t kModelInLoader = 0x940;  // the model inside its loader
constexpr uint32_t kLoaderConfig = 0x50;    // the configuration the model was loaded with
constexpr uint32_t kConfigWheel = 0x6A0;    // std::string: the fitted wheel's List_Wheels.MediaName
constexpr uint32_t kModelPaint = 0x520, kPaintStride = 0x90, kPaintSet = 0x20, kPaintColour = 0x30;
constexpr uint32_t kBody = 0, kRims = 4;
constexpr uint32_t kTyreSetLoading = 0xB90, kTyreSetShown = 0xB94, kTyreStride = 0x6F0;
constexpr uint32_t kRimTints[] = {0x1130, 0x1F10, 0x2CF0};  // the tyre models' +0x590 for set, set + 2, set + 4
constexpr uint32_t kTyreDefaultTint = 0x10;               // from a tint to the tyre model's default for it (+0x5A0)
constexpr uint32_t kMaxName = 64;
constexpr uint32_t kPresentationModel = 0x1588;  // CCarPresentation: its car model
constexpr uint32_t kGroupsAll = 3;               // slot 55's part-group argument that re-records everything itself

std::mutex g_mutex;
std::filesystem::path g_content;
std::unordered_map<std::string, Ask> g_wheels;  // lower-case MediaNames and what they ask for (under g_mutex)
std::unordered_set<std::string> g_logged;  // wheels whose first tint was logged (under g_mutex)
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

std::optional<Ask> ReadAsk(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return std::nullopt;
  std::stringstream ss;
  ss << in.rdbuf();
  return ParseRimPaint(ss.str());
}

// Every package's loose Media\Wheels\*\RimPaint.xml (under g_mutex).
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
          const std::filesystem::path file = wheel.path() / "RimPaint.xml";
          if (!std::filesystem::is_regular_file(file, ec)) continue;
          if (auto ask = ReadAsk(file)) g_wheels[Lower(fm4::PathText(wheel.path().filename()))] = std::move(*ask);
        }
      }
    }
  }
  g_scanned = std::chrono::steady_clock::now();
  g_any.store(!g_wheels.empty(), std::memory_order_relaxed);
}

// The model's fitted wheel (its loading configuration's WheelMediaName), lower case, or empty.
std::string FittedWheel(const uint8_t* base, uint32_t model) {
  if (model < 0x00100000u || model >= 0xE0000000u || (model & 0xF)) return {};
  const uint32_t s = model - kModelInLoader + kLoaderConfig + kConfigWheel;
  const uint32_t size = Load32(base, s + 0x10), capacity = Load32(base, s + 0x14);
  if (size == 0 || size > kMaxName || capacity < size) return {};
  const uint32_t text = capacity >= 0x10 ? Load32(base, s) : s;
  if (text < 0x00010000u || text >= 0xE0000000u) return {};
  return Lower(std::string(reinterpret_cast<const char*>(base + text), size));
}

// True when the model's fitted wheel's tint follows the body colour.
bool WheelAsks(const uint8_t* base, uint32_t model) {
  if (!g_any.load(std::memory_order_relaxed)) return false;
  const std::string wheel = FittedWheel(base, model);
  if (wheel.empty()) return false;
  std::lock_guard lock(g_mutex);
  return g_wheels.count(wheel) != 0;
}

float LoadFloat(const uint8_t* base, uint32_t a) {
  const uint32_t v = Load32(base, a);
  float f;
  std::memcpy(&f, &v, 4);
  return f;
}

void StoreFloat(uint8_t* base, uint32_t a, float f) {
  uint32_t v;
  std::memcpy(&v, &f, 4);
  v = __builtin_bswap32(v);
  std::memcpy(base + a, &v, 4);
}

// The body record's colour as the body's draws get it: FM4 hands the body PaintColor the record's colour converted from
// sRGB to linear (record (0.745, 0.125, 0.063), the body's c83 (0.515, 0.014, 0.005)), the rim
// tint the record's colour as it is; converted here so a tinted part matches the body.
float SrgbToLinear(float c) {
  if (!(c > 0.0f)) return 0.0f;
  if (c <= 0.04045f) return c / 12.92f;
  return std::pow((c + 0.055f) / 1.055f, 2.4f);
}

}  // namespace

void Initialize(const std::filesystem::path& content_packages) {
  std::lock_guard lock(g_mutex);
  g_content = content_packages;
  ScanLocked();
  std::string names;
  for (const auto& [w, ask] : g_wheels) names += (names.empty() ? "" : ", ") + w;
  REXLOG_INFO("[rim paint] {} wheel(s) follow the body paint{}{}", g_wheels.size(), names.empty() ? "" : ": ", names);
}

}  // namespace fm4::rim_paint

REX_HOOK_RAW(sub_82913460) {
  using namespace fm4::rim_paint;
  const uint32_t model = ctx.r3.u32, kind = ctx.r4.u32;
  const bool loading = (ctx.r6.u32 & 0xFF) != 0;
  const uint32_t caller = uint32_t(ctx.lr);
  __imp__sub_82913460(ctx, base);
  if (kind != kBody && kind != kRims) return;
  if (loading && kind == kBody) {
    std::lock_guard lock(g_mutex);
    if (std::chrono::steady_clock::now() - g_scanned > std::chrono::seconds(5)) ScanLocked();
  }
  if (!g_any.load(std::memory_order_relaxed)) return;
  const std::string wheel = FittedWheel(base, model);
  if (wheel.empty()) return;
  Ask ask;
  {
    std::lock_guard lock(g_mutex);
    const auto it = g_wheels.find(wheel);
    if (it == g_wheels.end()) return;
    ask = it->second;
  }
  const bool rims_painted = base[model + kModelPaint + kRims * kPaintStride + kPaintSet] != 0;
  const uint32_t body = model + kModelPaint + kBody * kPaintStride;
  const bool body_set = base[body + kPaintSet] != 0;
  const uint32_t set = Load32(base, model + (loading ? kTyreSetLoading : kTyreSetShown));
  const bool apply = !rims_painted && body_set && set <= 1;  // painted rims keep FM4's own colour
  auto f = [&](int i) { return LoadFloat(base, body + kPaintColour + 4 * i); };
  const std::optional<Colour> rim = ask.body ? std::nullopt : RimFor(ask, f(0), f(1), f(2));
  if (apply) {
    for (uint32_t tint : kRimTints) {
      const uint32_t at = model + set * kTyreStride + tint;
      if (ask.body) {
        for (int i = 0; i < 3; ++i) StoreFloat(base, at + 4 * i, SrgbToLinear(f(i)));
        StoreFloat(base, at + 12, f(3));
        continue;
      }
      // the paint's rim colour, or the wheel's own look back (the tyre model's default, what FM4 writes for unpainted rims)
      for (int i = 0; i < 4; ++i) StoreFloat(base, at + 4 * i, LoadFloat(base, at + kTyreDefaultTint + 4 * i));
      if (rim) {
        const uint8_t c[3] = {rim->r, rim->g, rim->b};
        for (int i = 0; i < 3; ++i) StoreFloat(base, at + 4 * i, SrgbToLinear(float(c[i]) / 255.0f));
      }
    }
  }
#if FM4EVER_DEV_TOOLS
  // Development builds: every call for a wheel that asks (loads and paint changes, not every frame), with its caller.
  REXLOG_INFO("[rim paint] {} model {:08X}: kind {} loading {} set {} body set {} ({:.3f} {:.3f} {:.3f}) rims painted {}"
              " -> {} (caller {:08X})",
              wheel, model, kind, loading ? 1 : 0, set, body_set ? 1 : 0, f(0), f(1), f(2), rims_painted ? 1 : 0,
              !apply ? "left" : ask.body ? "tinted" : rim ? "the paint's rim colour" : "the wheel's own colour", caller);
#else
  (void)caller;
  if (!apply || !ask.body) return;
  std::lock_guard lock(g_mutex);
  if (g_logged.insert(wheel).second) {
    REXLOG_INFO("[rim paint] {}: the body paint ({:.3f} {:.3f} {:.3f}) on the rims (kind {}, set {})", wheel, f(0), f(1),
                f(2), kind, set);
  }
#endif
}

// The presentation's paint change (the paint shop's and car select's live preview): FM4 re-records only the painted part's
// draw groups (sub_829596C0 over its groups: the body 0 / 0x12 / 0x13), so the wheels' rim tint and the cockpit trim keep
// the colour they were recorded with. For a car whose wheel follows the body paint, a body change ends with FM4's own
// re-record of every group (slot 75, sub_8295A878: sub_829596C0(presentation, 0, 16, 0, 63, 0, 6), what slot 55 itself
// does for its part group 3), so the tinted parts and the trim take the colour the model now holds.
//
// The same change brings the shader settings of the new factory colour; game\color_settings.cpp notes it here
// and has every part follow them once they are read in.
REX_HOOK_RAW(sub_8295AB88) {
  using namespace fm4::rim_paint;
  const uint32_t presentation = ctx.r3.u32, kind = ctx.r4.u32, groups = ctx.r7.u32;
  const fm4::color_settings::Settings before =
      kind == kBody ? fm4::color_settings::Before(base, presentation) : fm4::color_settings::Settings{};
  __imp__sub_8295AB88(ctx, base);
  if (kind == kBody) fm4::color_settings::After(base, presentation, before);
  if (kind != kBody || groups == kGroupsAll || !g_any.load(std::memory_order_relaxed)) return;
  const uint32_t model = Load32(base, presentation + kPresentationModel);
  if (!WheelAsks(base, model)) return;
  const uint64_t r3 = ctx.r3.u64;
  ctx.r3.u64 = presentation;
  sub_8295A878(ctx, base);
  ctx.r3.u64 = r3;
#if FM4EVER_DEV_TOOLS
  REXLOG_INFO("[rim paint] presentation {:08X} model {:08X}: the body paint changed, every draw group re-recorded",
              presentation, model);
#endif
}

// A wheel's shader settings in the menus: FM4 builds a wheel's list as Shared.zip's Tire\Normal.xml, then
// game:\media\Wheels\<WheelMediaName>\ShaderSettings.xml (sub_8240A4B0), and sub_8240A3F8 then appends Tire\ui.xml for the UI
// scenes, which wins: Quick Race car select's / the dealership's caps drew ui.xml's SpecularAmount 0.1 and FresnelScalar 0.2
// (F10 17574, ps 806961C8: "a satin finish"). For a wheel that asks for the body paint, the wheel's own file is appended
// again after ui.xml, so its settings hold in those views too. Every other list is left as built.
REX_HOOK_RAW(sub_8240A3F8) {
  using namespace fm4::rim_paint;
  const uint32_t list = ctx.r3.u32;
  __imp__sub_8240A3F8(ctx, base);
  if (!g_any.load(std::memory_order_relaxed) || list < 0x00010000u || list >= 0xE0000000u) return;
  const uint32_t size = Load32(base, list + 0x10), capacity = Load32(base, list + 0x14);
  if (size == 0 || size > 4096 || capacity < size) return;
  const uint32_t text = capacity >= 0x10 ? Load32(base, list) : list;
  if (text < 0x00010000u || text >= 0xE0000000u) return;
  const std::string all(reinterpret_cast<const char*>(base + text), size);
  const std::string lower = Lower(all);
  if (lower.find("\\tire\\ui.xml") == std::string::npos) return;
  const size_t at = lower.find("\\wheels\\");
  if (at == std::string::npos) return;
  const size_t from = at + 8, to = lower.find('\\', from);
  if (to == std::string::npos || to - from > kMaxName) return;
  const std::string wheel = lower.substr(from, to - from);
  {
    std::lock_guard lock(g_mutex);
    const auto it = g_wheels.find(wheel);
    if (it == g_wheels.end() || !it->second.body) return;
  }
  // the wheel's own file as the list names it (the same case), after ui.xml
  const size_t end = lower.find(".xml", to);
  if (end == std::string::npos) return;
  const size_t semicolon = lower.rfind(';', at);
  const size_t start = semicolon == std::string::npos ? 0 : semicolon + 1;
  const std::string again = ";" + all.substr(start, end + 4 - start);
  fm4::guest::Guest g(ctx, base);
  const uint32_t c_text = g.Alloc(uint32_t(again.size() + 1));
  std::memcpy(base + c_text, again.c_str(), again.size() + 1);
  const uint32_t other = g.Alloc(0x20);
  g.Call(sub_823395D8, {other, c_text});
  g.Call(sub_82334510, {list, other, 0, 0xFFFFFFFFu});
  g.Call(sub_82334380, {other, 1, 0});
#if FM4EVER_DEV_TOOLS
  REXLOG_INFO("[rim paint] {}: the wheel's shader settings again after Tire\\ui.xml ({})", wheel, again);
#endif
}
