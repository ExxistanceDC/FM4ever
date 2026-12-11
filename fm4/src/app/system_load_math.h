// The [load] line's arithmetic and text (app\system_load.h): CPU and GPU use from two readings of
// cumulative counters, the parsers of what Windows' GPU performance counters and Linux's /proc and DRM fdinfo
// files hold, and the line itself. No system calls: app\system_load_test.cpp tests it all.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fm4::system_load {

// CPU time so far, summed over every logical processor, in one unit (100 ns on Windows, clock ticks on Linux):
// the whole PC's busy and total (busy + idle) time, and FM4ever's own.
struct CpuTimes {
  uint64_t busy = 0, total = 0;
  uint64_t process = 0;
};

// Percent of the whole PC (every logical processor) between two readings; -1 when unknown (no time passed, or a
// counter went back).
struct CpuUse {
  double system = -1.0, process = -1.0;
};

inline CpuUse CpuPercent(const CpuTimes& before, const CpuTimes& after) {
  CpuUse use;
  if (after.total <= before.total || after.busy < before.busy) return use;
  const double total = double(after.total - before.total);
  use.system = std::clamp(100.0 * double(after.busy - before.busy) / total, 0.0, 100.0);
  if (after.process >= before.process) {
    use.process = std::clamp(100.0 * double(after.process - before.process) / total, 0.0, 100.0);
  }
  return use;
}

// /proc/stat's first line, "cpu  user nice system idle iowait irq softirq steal guest guest_nice" (clock ticks,
// every CPU together): busy is everything but idle and iowait. guest time is already in user / nice.
inline bool ParseProcStatCpu(std::string_view line, uint64_t* busy, uint64_t* total) {
  if (line.substr(0, 4) != "cpu ") return false;
  uint64_t v[8] = {};
  size_t at = 4, n = 0;
  while (n < 8) {
    while (at < line.size() && line[at] == ' ') ++at;
    if (at >= line.size() || line[at] < '0' || line[at] > '9') break;
    uint64_t x = 0;
    while (at < line.size() && line[at] >= '0' && line[at] <= '9') x = x * 10 + uint64_t(line[at++] - '0');
    v[n++] = x;
  }
  if (n < 4) return false;
  uint64_t sum = 0;
  for (size_t i = 0; i < n; ++i) sum += v[i];
  const uint64_t idle = v[3] + v[4];  // idle + iowait
  *total = sum;
  *busy = sum - idle;
  return true;
}

// /proc/self/stat: "pid (comm) state ppid ... utime stime ...": utime + stime (fields 14 and 15, clock ticks). The
// command name may hold spaces and brackets, so the fields count from its last ')'.
inline bool ParseProcSelfStat(std::string_view text, uint64_t* ticks) {
  const size_t close = text.rfind(')');
  if (close == std::string_view::npos) return false;
  size_t at = close + 1;
  uint64_t utime = 0, stime = 0;
  for (int field = 3; field <= 15; ++field) {  // field 3 (state) is the first after the name
    while (at < text.size() && text[at] == ' ') ++at;
    const size_t start = at;
    while (at < text.size() && text[at] != ' ' && text[at] != '\n') ++at;
    if (start == at) return false;
    if (field == 14 || field == 15) {
      uint64_t x = 0;
      for (size_t i = start; i < at; ++i) {
        if (text[i] < '0' || text[i] > '9') return false;
        x = x * 10 + uint64_t(text[i] - '0');
      }
      (field == 14 ? utime : stime) = x;
    }
  }
  *ticks = utime + stime;
  return true;
}

// A Windows GPU performance counter's instance name: "pid_1234_luid_0x00000000_0x0000DDC8_phys_0_eng_3_engtype_3D"
// (GPU Engine), "pid_1234_luid_..._phys_0" (GPU Process Memory) or "luid_..._phys_0" (GPU Adapter Memory). adapter is
// the "luid_..._phys_N" part, engine the "eng_N" part (empty without one); pid 0 without "pid_".
struct GpuInstance {
  uint32_t pid = 0;
  std::string_view adapter, engine;
};

inline bool ParseGpuInstance(std::string_view name, GpuInstance* out) {
  *out = {};
  if (name.substr(0, 4) == "pid_") {
    size_t at = 4;
    uint64_t pid = 0;
    while (at < name.size() && name[at] >= '0' && name[at] <= '9') pid = pid * 10 + uint64_t(name[at++] - '0');
    if (at == 4 || at >= name.size() || name[at] != '_' || pid > 0xFFFFFFFFu) return false;
    out->pid = uint32_t(pid);
    name.remove_prefix(at + 1);
  }
  if (name.substr(0, 5) != "luid_") return false;
  const size_t eng = name.find("_eng_");
  out->adapter = name.substr(0, eng);
  if (out->adapter.find("_phys_") == std::string_view::npos) return false;
  if (eng != std::string_view::npos) {
    std::string_view engine = name.substr(eng + 1);  // "eng_3_engtype_3D"
    const size_t type = engine.find("_engtype");
    out->engine = engine.substr(0, type);
  }
  return true;
}

// One reading of a Windows GPU counter's instances: (instance name, value).
using CounterValues = std::vector<std::pair<std::string, double>>;

// The adapter FM4ever draws on: the one where it holds the most GPU memory (GPU Process Memory's Dedicated + Shared
// Usage, summed per adapter). Empty when FM4ever holds none.
inline std::string OurAdapter(const CounterValues& process_memory, uint32_t pid) {
  std::map<std::string, double, std::less<>> per_adapter;
  for (const auto& [name, value] : process_memory) {
    GpuInstance i;
    if (ParseGpuInstance(name, &i) && i.pid == pid) per_adapter[std::string(i.adapter)] += value;
  }
  std::string best;
  double most = 0.0;
  for (const auto& [adapter, bytes] : per_adapter) {
    if (bytes > most) {
      most = bytes;
      best = adapter;
    }
  }
  return best;
}

// GPU use as Task Manager counts it, from GPU Engine's Utilization Percentage on one adapter: an engine's use is the
// sum of every process's use of it (capped at 100), the GPU's the busiest engine's; FM4ever's the busiest engine's
// use by FM4ever. -1 when the adapter has no engines in the reading.
struct GpuBusy {
  double system = -1.0, process = -1.0;
};

inline GpuBusy EngineBusy(const CounterValues& engines, uint32_t pid, std::string_view adapter) {
  std::map<std::string, std::pair<double, double>, std::less<>> per_engine;  // engine -> (everyone, FM4ever)
  for (const auto& [name, value] : engines) {
    GpuInstance i;
    if (!ParseGpuInstance(name, &i) || i.engine.empty() || i.adapter != adapter) continue;
    auto& e = per_engine[std::string(i.engine)];
    e.first += value;
    if (i.pid == pid) e.second += value;
  }
  GpuBusy busy;
  if (per_engine.empty()) return busy;
  busy.system = busy.process = 0.0;
  for (const auto& [engine, use] : per_engine) {
    busy.system = std::max(busy.system, std::min(use.first, 100.0));
    busy.process = std::max(busy.process, std::min(use.second, 100.0));
  }
  return busy;
}

// The sum of one adapter's values (GPU Adapter Memory's), or of FM4ever's on it (GPU Process Memory's: pid set).
inline double AdapterSum(const CounterValues& values, std::string_view adapter, uint32_t pid = 0) {
  double sum = 0.0;
  for (const auto& [name, value] : values) {
    GpuInstance i;
    if (ParseGpuInstance(name, &i) && i.adapter == adapter && i.pid == pid) sum += value;
  }
  return sum;
}

// One DRM client as Linux's /proc/self/fdinfo/<fd> describes it (drm-usage-stats): its device, id, the busy time of
// each engine (ns), each engine's capacity (rings; 1 when not given) and its memory (KiB).
struct DrmClient {
  std::string driver, pdev;
  uint64_t id = 0;
  bool has_id = false;
  std::map<std::string, uint64_t> engine_ns, capacity;
  uint64_t vram_kib = 0, gtt_kib = 0;
  bool has_vram = false, has_gtt = false;
};

// "drm-memory-vram:\t1234 KiB" (older kernels) or "drm-resident-vram: ..." (newer; drm-memory-* first when both).
inline bool ParseDrmFdinfo(std::string_view text, DrmClient* out) {
  *out = {};
  bool resident_vram = false, resident_gtt = false;
  uint64_t r_vram = 0, r_gtt = 0;
  while (!text.empty()) {
    const size_t end = text.find('\n');
    std::string_view line = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos) continue;
    const std::string_view key = line.substr(0, colon);
    std::string_view value = line.substr(colon + 1);
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r')) value.remove_suffix(1);
    uint64_t number = 0;
    size_t digits = 0;
    while (digits < value.size() && value[digits] >= '0' && value[digits] <= '9') {
      number = number * 10 + uint64_t(value[digits++] - '0');
    }
    std::string_view unit = value.substr(digits);
    while (!unit.empty() && unit.front() == ' ') unit.remove_prefix(1);
    uint64_t kib = number;
    if (unit == "MiB") kib = number << 10;
    else if (unit == "GiB") kib = number << 20;
    else if (unit.empty()) kib = number >> 10;  // bytes
    if (key == "drm-driver") {
      out->driver = std::string(value);
    } else if (key == "drm-pdev") {
      out->pdev = std::string(value);
    } else if (key == "drm-client-id" && digits) {
      out->id = number;
      out->has_id = true;
    } else if (key.substr(0, 20) == "drm-engine-capacity-" && digits) {
      out->capacity[std::string(key.substr(20))] = number;
    } else if (key.substr(0, 11) == "drm-engine-" && digits) {
      out->engine_ns[std::string(key.substr(11))] = number;
    } else if (key == "drm-memory-vram" && digits) {
      out->vram_kib = kib;
      out->has_vram = true;
    } else if (key == "drm-memory-gtt" && digits) {
      out->gtt_kib = kib;
      out->has_gtt = true;
    } else if (key == "drm-resident-vram" && digits) {
      r_vram = kib;
      resident_vram = true;
    } else if (key == "drm-resident-gtt" && digits) {
      r_gtt = kib;
      resident_gtt = true;
    }
  }
  if (!out->has_vram && resident_vram) {
    out->vram_kib = r_vram;
    out->has_vram = true;
  }
  if (!out->has_gtt && resident_gtt) {
    out->gtt_kib = r_gtt;
    out->has_gtt = true;
  }
  return !out->driver.empty() || !out->pdev.empty();
}

// Busy ns per (client id, engine), one reading of FM4ever's DRM clients on its device.
using EngineTimes = std::map<std::pair<uint64_t, std::string>, uint64_t>;

// FM4ever's GPU use between two readings wall_ns apart: per engine, the busy time its clients added (a client new
// since the first reading counts from 0; one gone is left out) over the engine's capacity times the wall time; the
// busiest engine's. -1 with no engines or no time.
inline double DrmBusyPercent(const EngineTimes& before, const EngineTimes& after,
                             const std::map<std::string, uint64_t>& capacity, double wall_ns) {
  if (wall_ns <= 0.0 || after.empty()) return -1.0;
  std::map<std::string, double> per_engine;
  for (const auto& [key, ns] : after) {
    const auto it = before.find(key);
    const uint64_t was = it == before.end() ? 0 : it->second;
    per_engine[key.second] += ns >= was ? double(ns - was) : 0.0;
  }
  double busiest = 0.0;
  for (const auto& [engine, ns] : per_engine) {
    const auto c = capacity.find(engine);
    const double rings = c == capacity.end() || c->second == 0 ? 1.0 : double(c->second);
    busiest = std::max(busiest, std::min(100.0 * ns / (wall_ns * rings), 100.0));
  }
  return busiest;
}

// What one [load] line says; any value below 0 is unknown and left out.
struct Report {
  CpuUse cpu;
  GpuBusy gpu;
  // GPU memory in GB (2^30 bytes): dedicated (video memory) in use by everything, the card's total and FM4ever's;
  // shared (system memory the GPU uses) in use by everything and FM4ever's.
  double dedicated_used = -1.0, dedicated_total = -1.0, dedicated_ours = -1.0;
  double shared_used = -1.0, shared_ours = -1.0;
};

// A number as the line shows it: "85 %" (percent), "9.1" (GB).
inline std::string Number(const char* format, double value) {
  char text[32];
  std::snprintf(text, sizeof(text), format, value);
  return text;
}

// "system CPU 85 % (FM4ever 40 %), GPU 97 % (FM4ever 90 %), GPU memory 9.1 of 12.0 GB (FM4ever 2.0), shared 0.4 GB
// (FM4ever 0.1)". The whole PC's use first, FM4ever's in brackets; "-" for a whole-PC value not known when FM4ever's
// is. Empty when nothing is known.
inline std::string FormatLine(const Report& r) {
  std::vector<std::string> parts;
  auto pair = [](const char* name, double all, double ours, const std::string& all_text, const std::string& ours_text) {
    std::string s = std::string(name) + " " + (all >= 0.0 ? all_text : std::string("-"));
    if (ours >= 0.0) s += " (FM4ever " + ours_text + ")";
    return s;
  };
  if (r.cpu.system >= 0.0 || r.cpu.process >= 0.0) {
    parts.push_back(pair("system CPU", r.cpu.system, r.cpu.process, Number("%.0f %%", r.cpu.system),
                         Number("%.0f %%", r.cpu.process)));
  }
  if (r.gpu.system >= 0.0 || r.gpu.process >= 0.0) {
    parts.push_back(
        pair("GPU", r.gpu.system, r.gpu.process, Number("%.0f %%", r.gpu.system), Number("%.0f %%", r.gpu.process)));
  }
  if (r.dedicated_used >= 0.0 || r.dedicated_ours >= 0.0) {
    const std::string all = Number("%.1f", r.dedicated_used) +
                            (r.dedicated_total > 0.0 ? " of " + Number("%.1f", r.dedicated_total) : std::string()) +
                            " GB";
    parts.push_back(pair("GPU memory", r.dedicated_used, r.dedicated_ours, all, Number("%.1f", r.dedicated_ours)));
  }
  if (r.shared_used >= 0.0 || r.shared_ours >= 0.0) {
    parts.push_back(pair("shared", r.shared_used, r.shared_ours, Number("%.1f", r.shared_used) + " GB",
                         Number("%.1f", r.shared_ours)));
  }
  std::string line;
  for (const std::string& part : parts) line += (line.empty() ? "" : ", ") + part;
  return line;
}

}  // namespace fm4::system_load
