// GPU survey probes: pass-through hooks on candidate XDK D3D / engine render functions that count
// calls per frame and record who calls them. Used to identify the functions the native renderer
// will tap (Phase 3); candidates come from development tools (Vd* import callers, PM4 scans).
//
// Off by default (fm4_gpu_survey). When on, every fm4_gpu_survey_frames frames (counted by the
// swap) each probe logs its calls, calls per frame, guest threads, top callers (LR; map to
// functions with a development tool), a histogram of r4 and a few sample argument sets (r3-r10).
//
// fm4_gpu_survey_device_frame = N additionally snapshots the D3D device (r3 of the draw calls) at
// every draw of frame N and writes out\logs\gpu-device-frame<N>.txt: every dword of the device
// that changed between draws, how often and to which values, plus what the unchanged dwords look
// like (code pointers, heap pointers, floats...). That is the raw material for the device layout.
//
// A probe never changes what the guest does.
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory/utils.h>
#include <rex/system/thread_state.h>

#include "game/aspect.h"
#include "app/dev_tools.h"
#include "app/install_paths.h"
#include "app/path_text.h"

FM4_DEV_CVAR_BOOL(fm4_gpu_survey, false, "FM4", "Count calls to candidate GPU functions and log them");
FM4_DEV_CVAR_INT32(fm4_gpu_survey_frames, 600, "FM4", "Frames between GPU survey reports");
FM4_DEV_CVAR_INT32(fm4_gpu_survey_device_frame, 0, "FM4",
                   "Snapshot the D3D device at every draw of this frame (0 = off)");
FM4_DEV_CVAR_INT32(fm4_gpu_survey_device_bytes, 0x10000, "FM4",
                   "Bytes of the D3D device captured per draw by fm4_gpu_survey_device_frame");

REXCVAR_DECLARE(std::string, log_file);

namespace {

constexpr size_t kSamplesPerReport = 4;
constexpr size_t kMaxHistogramKeys = 24;

class Probe {
 public:
  // r4_object_dwords > 0: also dump that many dwords of the object r4 points to (first calls of
  // each report).
  Probe(const char* label, uint32_t address, uint32_t r4_object_dwords = 0)
      : label_(label), address_(address), r4_object_dwords_(r4_object_dwords) {
    All().push_back(this);
  }

  static std::vector<Probe*>& All() {
    static std::vector<Probe*> probes;
    return probes;
  }

  void Hit(const PPCContext& ctx, const uint8_t* base) {
    const auto* state = rex::runtime::ThreadState::Get();
    std::lock_guard lock(mutex_);
    if (r4_object_dwords_ && objects_.size() < kSamplesPerReport && ctx.r4.u32 >= 0x10000) {
      std::string text = fmt::format("{:08X}:", ctx.r4.u32);
      for (uint32_t i = 0; i < r4_object_dwords_; ++i) {
        text += fmt::format(" {:08X}", rex::memory::load_and_swap<uint32_t>(base + ctx.r4.u32 + i * 4));
      }
      objects_.push_back(std::move(text));
    }
    ++calls_;
    ++callers_[static_cast<uint32_t>(ctx.lr)];
    if (state) threads_.insert(state->thread_id());
    auto r4 = r4_histogram_.find(ctx.r4.u32);
    if (r4 != r4_histogram_.end()) {
      ++r4->second;
    } else if (r4_histogram_.size() < kMaxHistogramKeys) {
      r4_histogram_.emplace(ctx.r4.u32, 1);
    } else {
      ++r4_other_;
    }
    if (samples_.size() < kSamplesPerReport) {
      samples_.push_back({ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32, ctx.r8.u32,
                          ctx.r9.u32, ctx.r10.u32});
    }
  }

  // Logs and resets the counters for the last `frames` frames.
  void Report(uint64_t frames) {
    std::lock_guard lock(mutex_);
    if (!calls_) {
      REXLOG_INFO("[survey] {:08X} {:<22} 0", address_, label_);
      return;
    }
    std::vector<std::pair<uint32_t, uint64_t>> top(callers_.begin(), callers_.end());
    std::sort(top.begin(), top.end(), [](auto& a, auto& b) { return a.second > b.second; });
    std::string callers;
    for (size_t i = 0; i < top.size() && i < 6; ++i) {
      callers += fmt::format(" {:08X}x{}", top[i].first, top[i].second);
    }
    std::string threads;
    for (uint32_t t : threads_) threads += fmt::format(" {:X}", t);
    REXLOG_INFO("[survey] {:08X} {:<22} {} ({:.1f}/frame) callers={}{} threads:{}", address_,
                label_, calls_, double(calls_) / double(frames ? frames : 1), top.size(), callers,
                threads);

    std::vector<std::pair<uint32_t, uint64_t>> r4(r4_histogram_.begin(), r4_histogram_.end());
    std::sort(r4.begin(), r4.end(), [](auto& a, auto& b) { return a.second > b.second; });
    std::string hist;
    for (auto& [value, count] : r4) hist += fmt::format(" {:X}x{}", value, count);
    if (r4_other_) hist += fmt::format(" other x{}", r4_other_);
    REXLOG_INFO("[survey]          r4:{}", hist);
    for (const auto& s : samples_) {
      REXLOG_INFO("[survey]          r3-r10: {:08X} {:08X} {:08X} {:08X} {:08X} {:08X} {:08X} {:08X}",
                  s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7]);
    }
    for (const auto& o : objects_) REXLOG_INFO("[survey]          *r4 {}", o);
    objects_.clear();
    calls_ = 0;
    callers_.clear();
    threads_.clear();
    r4_histogram_.clear();
    r4_other_ = 0;
    samples_.clear();
  }

 private:
  const char* label_;
  uint32_t address_;
  uint32_t r4_object_dwords_;
  std::vector<std::string> objects_;
  std::mutex mutex_;
  uint64_t calls_ = 0;
  std::unordered_map<uint32_t, uint64_t> callers_;
  std::unordered_set<uint32_t> threads_;
  std::unordered_map<uint32_t, uint64_t> r4_histogram_;
  uint64_t r4_other_ = 0;
  std::vector<std::array<uint32_t, 8>> samples_;
};

std::atomic<uint64_t> g_frames{0};

// --- device snapshots ------------------------------------------------------------------------

struct DeviceCapture {
  std::mutex mutex;
  uint32_t device = 0;
  std::vector<std::vector<uint32_t>> draws;  // big-endian dwords as read, one vector per draw
  std::vector<std::string> labels;           // which draw function, per draw
};
DeviceCapture g_capture;

bool CapturingThisFrame() {
  const int32_t frame = REXCVAR_GET(fm4_gpu_survey_device_frame);
  return frame > 0 && g_frames.load() + 1 == uint64_t(frame);
}

void CaptureDevice(const PPCContext& ctx, const uint8_t* base, const char* label) {
  const uint32_t device = ctx.r3.u32;
  const uint32_t bytes = uint32_t(std::clamp(REXCVAR_GET(fm4_gpu_survey_device_bytes), 0x100, 0x100000));
  std::lock_guard lock(g_capture.mutex);
  if (g_capture.device && g_capture.device != device) return;  // one device only
  g_capture.device = device;
  std::vector<uint32_t> words(bytes / 4);
  for (size_t i = 0; i < words.size(); ++i) {
    words[i] = rex::memory::load_and_swap<uint32_t>(base + device + i * 4);
  }
  g_capture.draws.push_back(std::move(words));
  g_capture.labels.emplace_back(label);
}

const char* Kind(uint32_t v) {
  if (v == 0) return "zero";
  if (v >= 0x822A0000 && v < 0x82D4D000 && !(v & 3)) return "code";
  if (v >= 0x82000000 && v < 0x82F00000) return "image";
  if (v >= 0x40000000 && v < 0x80000000) return "heap";
  if (v >= 0xA0000000) return "phys";
  const uint32_t exponent = (v >> 23) & 0xFF;
  if (exponent >= 0x60 && exponent <= 0x9F) return "float";
  return "int";
}

std::string Value(uint32_t v) {
  const char* kind = Kind(v);
  if (!std::strcmp(kind, "float")) return fmt::format("{:08X}({:g})", v, std::bit_cast<float>(v));
  return fmt::format("{:08X}", v);
}

void WriteDeviceReport(uint64_t frame) {
  std::lock_guard lock(g_capture.mutex);
  const auto& draws = g_capture.draws;
  if (draws.empty()) {
    REXLOG_WARN("[survey] device snapshot: no draws in frame {}", frame);
    return;
  }
  const std::filesystem::path path =
      fm4::install_paths::LogsDir(REXCVAR_GET(log_file)) /
      fmt::format("gpu-device-frame{}.txt", frame);
  std::ofstream out(path);
  const size_t words = draws[0].size();
  out << fmt::format("device {:08X}, frame {}, {} draws, {} bytes per snapshot\n",
                     g_capture.device, frame, draws.size(), words * 4);
  std::map<std::string, size_t> per_label;
  for (const auto& l : g_capture.labels) ++per_label[l];
  for (const auto& [l, n] : per_label) out << fmt::format("  {} x{}\n", l, n);

  out << "\n== dwords that change between draws: offset kind changes distinct values(first..)\n";
  size_t changing = 0;
  for (size_t i = 0; i < words; ++i) {
    size_t changes = 0;
    std::vector<uint32_t> distinct{draws[0][i]};
    for (size_t d = 1; d < draws.size(); ++d) {
      if (draws[d][i] == draws[d - 1][i]) continue;
      ++changes;
      if (distinct.size() < 64 &&
          std::find(distinct.begin(), distinct.end(), draws[d][i]) == distinct.end()) {
        distinct.push_back(draws[d][i]);
      }
    }
    if (!changes) continue;
    ++changing;
    std::string values;
    for (size_t k = 0; k < distinct.size() && k < 8; ++k) values += " " + Value(distinct[k]);
    out << fmt::format("+{:05X} {:<5} {:4} {:3}{}{}\n", i * 4, Kind(draws[0][i]), changes,
                       distinct.size() >= 64 ? std::string(">=64") : std::to_string(distinct.size()),
                       values, distinct.size() > 8 ? " ..." : "");
  }

  out << "\n== all dwords at the first draw, as runs of one kind: offset..end kind count "
         "(values of short runs)\n";
  size_t i = 0;
  while (i < words) {
    const char* kind = Kind(draws[0][i]);
    size_t j = i + 1;
    while (j < words && !std::strcmp(Kind(draws[0][j]), kind)) ++j;
    std::string values;
    if (std::strcmp(kind, "zero") && j - i <= 4) {
      for (size_t k = i; k < j; ++k) values += " " + Value(draws[0][k]);
    }
    out << fmt::format("+{:05X}..+{:05X} {:<5} {:5}{}\n", i * 4, j * 4, kind, j - i, values);
    i = j;
  }
  REXLOG_INFO("[survey] device snapshot: {} draws, {} changing dwords -> {}", draws.size(),
              changing, fm4::PathText(path));
  g_capture.draws.clear();
  g_capture.labels.clear();
}

void OnFrame() {
  const uint64_t frames = ++g_frames;
  const int32_t device_frame = REXCVAR_GET(fm4_gpu_survey_device_frame);
  if (device_frame > 0 && frames == uint64_t(device_frame)) WriteDeviceReport(frames);
  const int32_t every = std::max(1, REXCVAR_GET(fm4_gpu_survey_frames));
  if (frames % uint64_t(every)) return;
  REXLOG_INFO("[survey] ---- {} frames (total {}) ----", every, frames);
  for (Probe* p : Probe::All()) p->Report(uint64_t(every));
}

}  // namespace

// Pass-through probe on sub_<addr>; the optional third argument dumps that many dwords of *r4.
#define FM4_SURVEY_PROBE(addr, label, ...)                             \
  REX_EXTERN(__imp__sub_##addr);                                       \
  namespace {                                                          \
  Probe g_probe_##addr{label, 0x##addr __VA_OPT__(, ) __VA_ARGS__};    \
  }                                                                    \
  REX_HOOK_RAW(sub_##addr) {                                           \
    if (REXCVAR_GET(fm4_gpu_survey)) g_probe_##addr.Hit(ctx, base);    \
    __imp__sub_##addr(ctx, base);                                      \
  }

// Probe on a draw function: also feeds the device snapshot.
#define FM4_SURVEY_DRAW_PROBE(addr, label)                             \
  REX_EXTERN(__imp__sub_##addr);                                       \
  namespace {                                                          \
  Probe g_probe_##addr{label, 0x##addr};                               \
  }                                                                    \
  REX_HOOK_RAW(sub_##addr) {                                           \
    if (REXCVAR_GET(fm4_gpu_survey)) {                                 \
      g_probe_##addr.Hit(ctx, base);                                   \
      if (CapturingThisFrame()) CaptureDevice(ctx, base, label);       \
    }                                                                  \
    __imp__sub_##addr(ctx, base);                                      \
  }

// Frame tick: calls VdGetSystemCommandBuffer and VdSwap.
REX_EXTERN(__imp__sub_8237F598);
namespace {
Probe g_probe_swap{"swap", 0x8237F598};
}
REX_HOOK_RAW(sub_8237F598) {
  fm4::aspect::OnRenderSwap();
  const bool on = REXCVAR_GET(fm4_gpu_survey);
  if (on) g_probe_swap.Hit(ctx, base);
  __imp__sub_8237F598(ctx, base);
  if (on) OnFrame();
}

// DRAW_INDX (+ EVENT_WRITE_EXT / SET_BIN_MASK: draws under predicated tiling). 4 dwords = indexed.
FM4_SURVEY_DRAW_PROBE(82310B30, "draw indexed")
FM4_SURVEY_DRAW_PROBE(8234D600, "draw indexed b?")
FM4_SURVEY_DRAW_PROBE(8233A718, "draw non-indexed")
FM4_SURVEY_DRAW_PROBE(8234CD90, "draw non-indexed b?")
FM4_SURVEY_PROBE(826EE420, "draw imm-shader?")
// SET_BIN_MASK / SET_BIN_SELECT / SET_CONSTANT2 emitters (tiling, state).
FM4_SURVEY_PROBE(8230FFE0, "binmask+const2?")
FM4_SURVEY_PROBE(823102C8, "run cmdbuf? (r4 dump)", 24)
FM4_SURVEY_PROBE(82370E10, "binselect+ext b?")
FM4_SURVEY_PROBE(82382590, "binselect lo/hi?")
FM4_SURVEY_PROBE(823614E8, "binmask+const2 b?")
FM4_SURVEY_PROBE(822A7F40, "zpd+binmask?")
// Shader / constant loading.
FM4_SURVEY_PROBE(82343170, "shader flush")
FM4_SURVEY_PROBE(823430C0, "alu constant upload")
FM4_SURVEY_PROBE(823488E0, "im_load_imm+wait?")
// INDIRECT_BUFFER emitters: command-buffer replay candidates (most race draws run from IBs).
FM4_SURVEY_PROBE(822DA868, "ib+ib_pfd (run cmdbuf?)")
FM4_SURVEY_PROBE(826F8D20, "ib b?")
FM4_SURVEY_PROBE(824AC438, "ib c?")
FM4_SURVEY_PROBE(826F91C0, "binselect+ib (run cmdbuf?)")
FM4_SURVEY_PROBE(826F9350, "mem_write+ib")
FM4_SURVEY_PROBE(826F3470, "ib x2 caller")
FM4_SURVEY_PROBE(826EA340, "ib caller (ring?)")
// Queries, fences.
FM4_SURVEY_PROBE(826EE778, "viz_query a")
FM4_SURVEY_PROBE(826EE858, "viz_query b")
FM4_SURVEY_PROBE(822A8108, "mem_write+wait?")
