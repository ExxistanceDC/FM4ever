// Shader settings of one factory color on every part of the car, live. FM4 reads ColorShaderSettings<n>.xml with
// a car whose body has its factory color n (sub_82414F10 puts it at the end of the body record's list of settings files, only
// when the color is that one's). The settings belong to every part but the hood, the mirrors,
// the wing and the glass. The F50's seat centers are red in some colors and black in the others that way; the 458 Italia has
// a cockpit material in such a file of Turn 10's.
//
// The fault: when the paint changes on a car that is shown (car select, the dealership, the paint shop), the
// presentation's slot 55 (sub_8295AB88) hands the model the new list and has the body's draw groups alone
// recorded again. The other parts keep the numbers they were recorded with, so the seats behind the glass stayed
// red in a yellow F50 (F10 14404, the body yellow, the seat centers' PaintScale 0.5, which is a red color's).
//
// The new list is read in by the streamer, a moment after the change. So the change is noted, and in the car's own update
// (sub_82378370, each frame before anything is drawn) the settings are looked at: once they are in,
// and when the old or the new color has a file of its own, every group is recorded again (sub_8295A878, slot 75, as for the
// wheels). The game lets the settings go once it has used them: gone from the same model counts as in. A car without
// such files is left as it is where that can be told, and swatches passed quickly end in one recording.
//
// Never while the car is drawn: recording again frees the recorded lists, and those of an earlier view of the same
// frame are still to be run. Done in its Render (sub_82334DB0) it broke the command buffers and the wheels were
// gone. The update is where the game itself records a whole car again, when it changes the model (sub_82952ED0).
//
// A settings resource (vtable 0x8215176C, built by sub_8290EF20): its streaming state at +0x24 / +0x28 (4 / 4 in memory),
// its files at +0x98 / +0x9C (begin / end, 0x20 bytes each, the file at +0x1C; those not found are left out, sub_82910CC8),
// a file's path (std::string) at +0x68.
#include "game/color_settings.h"

#include <atomic>
#include <mutex>
#include <string>
#include <string_view>

#include <fmt/format.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/func.h>

#include "game/guest_call.h"

REX_EXTERN(__imp__sub_82378370);  // CCarPresentation update
REX_EXTERN(sub_8295A878);  // CCarPresentation slot 75: record every draw group of the car again

namespace fm4::color_settings {
namespace {

using fm4::guest::Load32;

constexpr uint32_t kPresentationModel = 0x1588;
constexpr uint32_t kModelFiles[] = {0x170, 0x16C};  // the model's part files, the top-detail one first (sub_828F8F40)
constexpr uint32_t kFileSettings = 0x4F0;  // -> the settings' slot, its handle at +0x1C (0x82913594)
constexpr uint32_t kSlotHandle = 0x1C, kHandleResource = 0x1C;
constexpr uint32_t kSettingsVtable = 0x8215176C;
constexpr uint32_t kStreamed = 0x24, kState = 0x28, kLoaded = 4;  // the first says whether it is in memory
constexpr uint32_t kFilesBegin = 0x98, kFilesEnd = 0x9C, kFileStride = 0x20, kMostFiles = 16;
constexpr uint32_t kFilePath = 0x68, kMostPath = 512;

std::mutex g_mutex;
Pending g_pending;               // under g_mutex
std::atomic<bool> g_any{false};  // something is in it

bool Address(uint32_t a) { return a >= 0x00010000u && a < 0xE0000000u; }

// The settings of the model's body record, as sub_828F8F40 finds them for kind 0.
Settings Now(const uint8_t* base, uint32_t presentation) {
  Settings s;
  const uint32_t model = Load32(base, presentation + kPresentationModel);
  if (!Address(model)) return s;
  s.model = model;
  uint32_t slot = 0;
  for (uint32_t at : kModelFiles) {
    const uint32_t file = Load32(base, model + at);
    if (Address(file)) slot = Load32(base, file + kFileSettings);
    if (slot) break;
  }
  const uint32_t resource = Address(slot) ? Load32(base, slot + kSlotHandle + kHandleResource) : 0;
  if (!Address(resource) || Load32(base, resource) != kSettingsVtable) return s;
  s.resource = resource;
  s.loaded = Load32(base, resource + kStreamed) == kLoaded;
  if (!s.loaded) return s;
  const uint32_t begin = Load32(base, resource + kFilesBegin), end = Load32(base, resource + kFilesEnd);
  if (!Address(begin) || end < begin || (end - begin) / kFileStride > kMostFiles) return s;
  for (uint32_t at = begin; at + kFileStride <= end; at += kFileStride) {
    const uint32_t file = Load32(base, at + kHandleResource);
    if (!Address(file)) continue;
    const uint32_t path = file + kFilePath, size = Load32(base, path + 0x10), capacity = Load32(base, path + 0x14);
    if (size == 0 || size > kMostPath || capacity < size) continue;
    const uint32_t text = capacity >= 0x10 ? Load32(base, path) : path;
    if (Address(text) && IsColorFile({reinterpret_cast<const char*>(base + text), size})) s.colored = true;
  }
  return s;
}

}  // namespace

#if FM4EVER_DEV_TOOLS
// For the log: the resource, its two state words, the files it found and whether a color file is among them.
std::string Text(const uint8_t* base, const Settings& s) {
  if (!s.resource) return "none";
  return fmt::format("{:08X} (state {}/{}, {} files{})", s.resource, Load32(base, s.resource + kStreamed),
                     Load32(base, s.resource + kState),
                     (Load32(base, s.resource + kFilesEnd) - Load32(base, s.resource + kFilesBegin)) / kFileStride,
                     s.colored ? ", a color file" : "");
}
#endif

Settings Before(const uint8_t* base, uint32_t presentation) { return Now(base, presentation); }

void After(const uint8_t* base, uint32_t presentation, const Settings& before) {
  const Settings now = Now(base, presentation);
  std::lock_guard lock(g_mutex);
  g_pending.Change(presentation, before, now.resource, now.model);
  g_any.store(!g_pending.Empty(), std::memory_order_relaxed);
#if FM4EVER_DEV_TOOLS
  REXLOG_INFO("[color settings] presentation {:08X}, model {:08X}: the body's paint changed, settings {:08X}{} -> {}",
              presentation, Load32(base, presentation + kPresentationModel), before.resource,
              before.colored ? " (a color file)" : "", Text(base, now));
#endif
}

// The car's update is done: a noted change finished once its settings are in.
static void OnUpdate(PPCContext& ctx, uint8_t* base, uint32_t presentation) {
  if (!g_any.load(std::memory_order_relaxed)) return;
  const Settings now = Now(base, presentation);
  bool record;
  {
    std::lock_guard lock(g_mutex);
    record = g_pending.Draw(presentation, now);
    g_any.store(!g_pending.Empty(), std::memory_order_relaxed);
  }
  if (record) fm4::guest::Guest(ctx, base).Call(sub_8295A878, {presentation});
#if FM4EVER_DEV_TOOLS
  if (record || now.loaded) {
    REXLOG_INFO("[color settings] presentation {:08X}: settings {} in: {}", presentation, Text(base, now),
                record ? "the whole car recorded again" : "nothing to do");
  }
#endif
}

}  // namespace fm4::color_settings

// CCarPresentation's update (presentation, time): each frame, before the frame is drawn.
REX_HOOK_RAW(sub_82378370) {
  const uint32_t presentation = ctx.r3.u32;
  __imp__sub_82378370(ctx, base);
  const uint64_t r3 = ctx.r3.u64;
  fm4::color_settings::OnUpdate(ctx, base, presentation);
  ctx.r3.u64 = r3;
}
