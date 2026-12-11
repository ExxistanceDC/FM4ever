// The log's [load] line; see system_load.h.
#include "app/system_load.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <fmt/format.h>
#include <rex/logging.h>

#include "app/system_info.h"
#include "app/system_load_math.h"

namespace fm4::system_load {
namespace {

using Clock = std::chrono::steady_clock;
constexpr auto kWindow = std::chrono::seconds(10);
constexpr double kGiB = double(1ull << 30);

bool LogTakesInfo() {
  const auto* logger = rex::GetLoggerRaw(rex::log::core());
  return logger && logger->should_log(spdlog::level::info);
}

#if defined(_WIN32)

uint64_t Value(const FILETIME& t) { return uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime; }

bool ReadCpu(CpuTimes* t) {
  FILETIME idle, kernel, user, creation, exit, pkernel, puser;
  if (!GetSystemTimes(&idle, &kernel, &user)) return false;
  if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &pkernel, &puser)) return false;
  t->total = Value(kernel) + Value(user);  // (kernel time includes idle)
  t->busy = t->total - Value(idle);
  t->process = Value(pkernel) + Value(puser);
  return true;
}

class Sampler {
 public:
  ~Sampler() {
    if (query_) PdhCloseQuery(query_);
  }

  void Begin() {
    if (!opened_) Open();
    have_cpu_ = ReadCpu(&cpu_);
    if (query_) PdhCollectQueryData(query_);
  }

  void Tick() {}

  Report Read() {
    Report r;
    CpuTimes now;
    if (ReadCpu(&now)) {
      if (have_cpu_) r.cpu = CpuPercent(cpu_, now);
      cpu_ = now;
      have_cpu_ = true;
    }
    if (!query_ || PdhCollectQueryData(query_) != ERROR_SUCCESS) return r;
    const uint32_t pid = GetCurrentProcessId();
    CounterValues process_dedicated, process_shared;
    Values(process_dedicated_, &process_dedicated);
    Values(process_shared_, &process_shared);
    CounterValues both = process_dedicated;
    both.insert(both.end(), process_shared.begin(), process_shared.end());
    const std::string adapter = OurAdapter(both, pid);
    if (adapter.empty()) return r;
    CounterValues engines;
    if (Values(engine_, &engines)) r.gpu = EngineBusy(engines, pid, adapter);
    CounterValues adapter_dedicated, adapter_shared;
    if (Values(adapter_dedicated_, &adapter_dedicated)) {
      r.dedicated_used = AdapterSum(adapter_dedicated, adapter) / kGiB;
      r.dedicated_ours = AdapterSum(process_dedicated, adapter, pid) / kGiB;
      r.dedicated_total = CardGiB(adapter);
    }
    if (Values(adapter_shared_, &adapter_shared)) {
      r.shared_used = AdapterSum(adapter_shared, adapter) / kGiB;
      r.shared_ours = AdapterSum(process_shared, adapter, pid) / kGiB;
    }
    return r;
  }

  // Said once in the log, with the first line.
  std::string Note() const {
    return query_ ? "GPU from Windows' GPU performance counters"
                  : fmt::format("GPU use left out: {}", why_);
  }

 private:
  void Open() {
    opened_ = true;
    if (PdhOpenQueryW(nullptr, 0, &query_) != ERROR_SUCCESS) {
      query_ = nullptr;
      why_ = "Windows' performance counters can't be read";
      return;
    }
    // English names: the counters' own names follow Windows' language.
    const bool ok =
        PdhAddEnglishCounterW(query_, L"\\GPU Engine(*)\\Utilization Percentage", 0, &engine_) == ERROR_SUCCESS &&
        PdhAddEnglishCounterW(query_, L"\\GPU Process Memory(*)\\Dedicated Usage", 0, &process_dedicated_) ==
            ERROR_SUCCESS &&
        PdhAddEnglishCounterW(query_, L"\\GPU Process Memory(*)\\Shared Usage", 0, &process_shared_) ==
            ERROR_SUCCESS &&
        PdhAddEnglishCounterW(query_, L"\\GPU Adapter Memory(*)\\Dedicated Usage", 0, &adapter_dedicated_) ==
            ERROR_SUCCESS &&
        PdhAddEnglishCounterW(query_, L"\\GPU Adapter Memory(*)\\Shared Usage", 0, &adapter_shared_) ==
            ERROR_SUCCESS;
    if (!ok) {  // (Windows before 10 1709, Wine)
      PdhCloseQuery(query_);
      query_ = nullptr;
      why_ = "this system has no GPU performance counters";
    }
  }

  // Every instance's value, ASCII names (the instance names are).
  static bool Values(PDH_HCOUNTER counter, CounterValues* out) {
    out->clear();
    DWORD size = 0, count = 0;
    constexpr DWORD kFormat = PDH_FMT_DOUBLE | PDH_FMT_NOCAP100;
    if (PdhGetFormattedCounterArrayW(counter, kFormat, &size, &count, nullptr) != PDH_MORE_DATA) return false;
    std::vector<BYTE> buffer(size);
    auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data());
    if (PdhGetFormattedCounterArrayW(counter, kFormat, &size, &count, items) != ERROR_SUCCESS) return false;
    out->reserve(count);
    for (DWORD i = 0; i < count; ++i) {
      const PDH_FMT_COUNTERVALUE& v = items[i].FmtValue;
      if (v.CStatus != PDH_CSTATUS_VALID_DATA && v.CStatus != PDH_CSTATUS_NEW_DATA) continue;
      std::string name;
      for (const wchar_t* c = items[i].szName; c && *c; ++c) name += *c < 128 ? char(*c) : '?';
      out->emplace_back(std::move(name), v.doubleValue);
    }
    return true;
  }

  // The card's video memory (DXGI's DedicatedVideoMemory), from the adapter's "luid_0x<high>_0x<low>_phys_N".
  double CardGiB(const std::string& adapter) {
    if (const auto it = card_gib_.find(adapter); it != card_gib_.end()) return it->second;
    unsigned long high = 0, low = 0;
    double gib = -1.0;
    if (std::sscanf(adapter.c_str(), "luid_0x%lx_0x%lx", &high, &low) == 2) {
      const system_info::Adapter a = system_info::AdapterByLuid(uint32_t(low), int32_t(uint32_t(high)));
      if (a.found && a.video_memory_gb > 0.0) gib = a.video_memory_gb;
    }
    card_gib_[adapter] = gib;
    return gib;
  }

  bool opened_ = false;
  PDH_HQUERY query_ = nullptr;
  PDH_HCOUNTER engine_ = nullptr, process_dedicated_ = nullptr, process_shared_ = nullptr;
  PDH_HCOUNTER adapter_dedicated_ = nullptr, adapter_shared_ = nullptr;
  std::string why_;
  CpuTimes cpu_;
  bool have_cpu_ = false;
  std::map<std::string, double> card_gib_;
};

#else  // Linux

std::string ReadFile(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  std::ostringstream text;
  text << file.rdbuf();
  return text.str();
}

bool ReadNumber(const std::string& path, double* value) {
  std::ifstream file(path);
  double v = 0.0;
  if (!(file >> v)) return false;
  *value = v;
  return true;
}

bool ReadCpu(CpuTimes* t) {
  std::ifstream stat("/proc/stat");
  std::string line;
  if (!std::getline(stat, line) || !ParseProcStatCpu(line, &t->busy, &t->total)) return false;
  return ParseProcSelfStat(ReadFile("/proc/self/stat"), &t->process);
}

class Sampler {
 public:
  void Begin() {
    have_cpu_ = ReadCpu(&cpu_);
    ReadDrm(&engines_, nullptr);
    engines_time_ = Clock::now();
    busy_sum_ = 0.0;
    busy_count_ = 0;
  }

  // Each second: amdgpu's gpu_busy_percent is the GPU's use at the moment, so the line gives the average.
  void Tick() {
    double busy;
    if (!device_.empty() && ReadNumber(device_ + "/gpu_busy_percent", &busy)) {
      busy_sum_ += busy;
      ++busy_count_;
    }
  }

  Report Read() {
    Report r;
    CpuTimes now;
    if (ReadCpu(&now)) {
      if (have_cpu_) r.cpu = CpuPercent(cpu_, now);
      cpu_ = now;
      have_cpu_ = true;
    }
    if (busy_count_) r.gpu.system = std::min(busy_sum_ / busy_count_, 100.0);
    busy_sum_ = 0.0;
    busy_count_ = 0;
    EngineTimes engines;
    Memory ours;
    const Clock::time_point when = Clock::now();
    ReadDrm(&engines, &ours);
    r.gpu.process = DrmBusyPercent(engines_, engines, capacity_,
                                   std::chrono::duration<double, std::nano>(when - engines_time_).count());
    engines_ = std::move(engines);
    engines_time_ = when;
    double used, total, gtt;
    if (!device_.empty() && ReadNumber(device_ + "/mem_info_vram_used", &used)) {
      r.dedicated_used = used / kGiB;
      if (ReadNumber(device_ + "/mem_info_vram_total", &total)) r.dedicated_total = total / kGiB;
    }
    if (!device_.empty() && ReadNumber(device_ + "/mem_info_gtt_used", &gtt)) r.shared_used = gtt / kGiB;
    if (ours.has_vram) r.dedicated_ours = double(ours.vram_kib) / double(1u << 20);
    if (ours.has_gtt) r.shared_ours = double(ours.gtt_kib) / double(1u << 20);
    return r;
  }

  std::string Note() const {
    if (!device_.empty()) return "GPU from amdgpu's sysfs and FM4ever's DRM fdinfo";
    if (seen_drm_) return "GPU from FM4ever's DRM fdinfo (the whole GPU's use left out: the driver doesn't report it)";
    return "GPU use left out: the graphics driver doesn't report it";
  }

 private:
  struct Memory {
    uint64_t vram_kib = 0, gtt_kib = 0;
    bool has_vram = false, has_gtt = false;
  };

  // FM4ever's DRM clients (its open /dev/dri files; dup'd files share a client id): their engines' busy time and
  // memory, and the device they are on (its sysfs folder, when it reports gpu_busy_percent).
  void ReadDrm(EngineTimes* engines, Memory* memory) {
    engines->clear();
    std::map<uint64_t, bool> clients_seen;
    std::string pdev;
    if (DIR* dir = opendir("/proc/self/fd")) {
      while (const dirent* entry = readdir(dir)) {
        if (entry->d_name[0] == '.') continue;
        char target[256];
        const std::string link = std::string("/proc/self/fd/") + entry->d_name;
        const ssize_t n = readlink(link.c_str(), target, sizeof(target) - 1);
        if (n <= 0) continue;
        target[n] = 0;
        if (std::string_view(target).substr(0, 9) != "/dev/dri/") continue;
        DrmClient client;
        if (!ParseDrmFdinfo(ReadFile(std::string("/proc/self/fdinfo/") + entry->d_name), &client)) continue;
        seen_drm_ = true;
        if (!client.has_id || clients_seen.count(client.id)) continue;
        if (!client.engine_ns.empty() || client.has_vram) {
          if (pdev.empty()) pdev = client.pdev;
          if (!client.pdev.empty() && client.pdev != pdev) continue;  // (another GPU's: not the one drawing)
        }
        clients_seen[client.id] = true;
        for (const auto& [engine, ns] : client.engine_ns) (*engines)[{client.id, engine}] = ns;
        for (const auto& [engine, rings] : client.capacity) capacity_[engine] = rings;
        if (memory) {
          memory->vram_kib += client.vram_kib;
          memory->gtt_kib += client.gtt_kib;
          memory->has_vram |= client.has_vram;
          memory->has_gtt |= client.has_gtt;
        }
      }
      closedir(dir);
    }
    if (!device_checked_) {
      device_checked_ = true;
      FindDevice(pdev);
    }
  }

  // The GPU's sysfs folder: FM4ever's device, else the only card that reports gpu_busy_percent.
  void FindDevice(const std::string& pdev) {
    double busy;
    if (!pdev.empty()) {
      const std::string folder = "/sys/bus/pci/devices/" + pdev;
      if (ReadNumber(folder + "/gpu_busy_percent", &busy)) device_ = folder;
      return;
    }
    std::vector<std::string> found;
    if (DIR* dir = opendir("/sys/class/drm")) {
      while (const dirent* entry = readdir(dir)) {
        const std::string name = entry->d_name;
        if (name.rfind("card", 0) != 0 || name.find('-') != std::string::npos) continue;  // not card0-DP-1
        const std::string folder = "/sys/class/drm/" + name + "/device";
        if (ReadNumber(folder + "/gpu_busy_percent", &busy)) found.push_back(folder);
      }
      closedir(dir);
    }
    if (found.size() == 1) device_ = found[0];
  }

  CpuTimes cpu_;
  bool have_cpu_ = false;
  EngineTimes engines_;
  Clock::time_point engines_time_;
  std::map<std::string, uint64_t> capacity_;
  std::string device_;
  bool device_checked_ = false, seen_drm_ = false;
  double busy_sum_ = 0.0;
  int busy_count_ = 0;
};

#endif

// The last second's CPU use for the [stutter] line (game\stutter_log.h), in tenths of a percent; -1 unknown.
std::atomic<int32_t> g_second_system{-1}, g_second_process{-1};

void Run() {
  Sampler sampler;
  bool logging = false, noted = false;
  Clock::time_point window_start;
  CpuTimes second;
  bool have_second = false;
  for (;;) {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    if (!LogTakesInfo()) {
      logging = false;
      have_second = false;
      g_second_system.store(-1, std::memory_order_relaxed);
      g_second_process.store(-1, std::memory_order_relaxed);
      continue;
    }
    {
      CpuTimes now;
      if (ReadCpu(&now)) {
        if (have_second) {
          const CpuUse use = CpuPercent(second, now);
          g_second_system.store(use.system < 0 ? -1 : int32_t(use.system * 10.0 + 0.5), std::memory_order_relaxed);
          g_second_process.store(use.process < 0 ? -1 : int32_t(use.process * 10.0 + 0.5), std::memory_order_relaxed);
        }
        second = now;
        have_second = true;
      }
    }
    if (!logging) {  // a fresh window: no use from before the log was on
      logging = true;
      sampler.Begin();
      window_start = Clock::now();
      continue;
    }
    sampler.Tick();
    if (Clock::now() - window_start < kWindow) continue;
    window_start = Clock::now();
    const Report report = sampler.Read();
    if (!noted) {
      noted = true;
      REXLOG_INFO("[load] every 10 s: the whole PC's CPU and GPU use, FM4ever's in brackets; {}", sampler.Note());
    }
    const std::string line = FormatLine(report);
    if (!line.empty()) REXLOG_INFO("[load] {}", line);
  }
}

}  // namespace

bool LastSecondCpu(double* system_percent, double* process_percent) {
  const int32_t s = g_second_system.load(std::memory_order_relaxed);
  const int32_t p = g_second_process.load(std::memory_order_relaxed);
  if (s < 0) return false;
  *system_percent = double(s) / 10.0;
  *process_percent = p < 0 ? -1.0 : double(p) / 10.0;
  return true;
}

void Start() {
  static bool started = false;
  if (started) return;
  started = true;
  std::thread(Run).detach();
}

}  // namespace fm4::system_load
