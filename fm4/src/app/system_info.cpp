// The PC in plain words; see system_info.h.
#include "app/system_info.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <intrin.h>  // __cpuid: the CPU's name

#include <dxgi1_6.h>
#include <wrl/client.h>
#else
#include <sys/utsname.h>

#include "app/win32_shim.h"
#endif

#include <bit>
#include <cstring>
#include <fstream>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <fmt/format.h>

namespace fm4::system_info {
namespace {

std::string Trim(std::string s) {
  s.erase(0, s.find_first_not_of(' '));
  s.erase(s.find_last_not_of(' ') + 1);
  return s;
}

// The CPU's own name (CPUID's brand string).
std::string CpuName() {
  std::string name;
  int regs[4];
  char brand[49] = {};
  __cpuid(regs, int(0x80000000));
  if (unsigned(regs[0]) >= 0x80000004u) {
    for (int i = 0; i < 3; ++i) {
      __cpuid(regs, int(0x80000002 + i));
      std::memcpy(brand + 16 * i, regs, 16);
    }
    name = Trim(brand);
  }
  return name.empty() ? std::string("unknown") : name;
}

#if defined(_WIN32)
using Microsoft::WRL::ComPtr;

std::string Narrow(const wchar_t* text) {
  std::string out;
  for (; text && *text; ++text) out += *text < 128 ? char(*text) : '?';
  return out;
}

std::wstring RegString(const wchar_t* name) {
  wchar_t value[128] = {};
  DWORD size = sizeof(value);
  if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", name,
                   RRF_RT_REG_SZ, nullptr, value, &size) != ERROR_SUCCESS) {
    return {};
  }
  return value;
}

// "Windows 11 Pro 24H2 (build 26100.4061)".
std::string Windows() {
  using RtlGetVersionFn = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
  RTL_OSVERSIONINFOW info{};
  info.dwOSVersionInfoSize = sizeof(info);
  const auto get = reinterpret_cast<RtlGetVersionFn>(
      reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
  if (!get || get(&info) != 0) return "unknown";
  // (ProductName says Windows 10 on Windows 11 too: the build tells them apart.)
  std::string text =
      info.dwMajorVersion == 10
          ? std::string(info.dwBuildNumber >= 22000 ? "Windows 11" : "Windows 10")
          : fmt::format("Windows {}.{}", info.dwMajorVersion, info.dwMinorVersion);
  const std::string edition = Narrow(RegString(L"EditionID").c_str());
  if (edition == "Professional") {
    text += " Pro";
  } else if (edition == "Core") {
    text += " Home";
  } else if (!edition.empty()) {
    text += " " + edition;
  }
  if (const std::string release = Narrow(RegString(L"DisplayVersion").c_str()); !release.empty()) {
    text += " " + release;
  }
  DWORD ubr = 0, size = sizeof(ubr);
  const bool has_ubr =
      RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR",
                   RRF_RT_REG_DWORD, nullptr, &ubr, &size) == ERROR_SUCCESS;
  text += has_ubr ? fmt::format(" (build {}.{})", info.dwBuildNumber, ubr)
                  : fmt::format(" (build {})", info.dwBuildNumber);
  return text;
}

// Wine's exports from its ntdll (Proton is a Wine): its version and build, and the system under it.
// Empty on Windows itself.
std::string Wine() {
  const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  if (!ntdll) return {};
  using TextFn = const char*(__cdecl*)();
  using HostFn = void(__cdecl*)(const char**, const char**);
  const auto version =
      reinterpret_cast<TextFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "wine_get_version")));
  if (!version) return {};
  const auto build =
      reinterpret_cast<TextFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "wine_get_build_id")));
  const auto host =
      reinterpret_cast<HostFn>(reinterpret_cast<void*>(GetProcAddress(ntdll, "wine_get_host_version")));
  std::string text = fmt::format("Wine {}", version() ? version() : "?");
  if (const char* id = build ? build() : nullptr; id && *id) text += fmt::format(" ({})", id);
  if (host) {
    const char* system = nullptr;
    const char* release = nullptr;
    host(&system, &release);
    if (system && *system) text += fmt::format(" on {} {}", system, release ? release : "");
  }
  return Trim(text);
}

Adapter Describe(IDXGIAdapter1* adapter) {
  Adapter a;
  DXGI_ADAPTER_DESC1 desc{};
  if (!adapter || FAILED(adapter->GetDesc1(&desc))) return a;
  a.found = true;
  a.name = Narrow(desc.Description);
  a.video_memory_gb = double(desc.DedicatedVideoMemory) / double(1ull << 30);
  // The driver's Windows version (a.b.c.d); NVIDIA's own number is the last five digits of c.d.
  LARGE_INTEGER version{};
  if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version))) {
    const unsigned w = HIWORD(version.HighPart), x = LOWORD(version.HighPart);
    const unsigned y = HIWORD(version.LowPart), z = LOWORD(version.LowPart);
    a.driver = fmt::format("{}.{}.{}.{}", w, x, y, z);
    if (desc.VendorId == 0x10DE) {
      const unsigned n = (y % 10) * 10000 + z;
      a.driver += fmt::format(" (NVIDIA {}.{:02})", n / 100, n % 100);
    }
  }
  return a;
}
#endif

}  // namespace

#if defined(_WIN32)
std::string Os() {
  const std::string windows = Windows();
  const std::string wine = Wine();
  return wine.empty() ? windows : fmt::format("{}, reporting {}", wine, windows);
}

std::string Cpu() {
  const std::string name = CpuName();
  int cores = 0, threads = 0;
  DWORD length = 0;
  GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &length);
  std::vector<char> buffer(length);
  if (length && GetLogicalProcessorInformationEx(
                    RelationProcessorCore,
                    reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buffer.data()),
                    &length)) {
    for (DWORD at = 0; at < length;) {
      const auto* info =
          reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data() + at);
      ++cores;
      for (WORD g = 0; g < info->Processor.GroupCount; ++g) {
        threads += std::popcount(uint64_t(info->Processor.GroupMask[g].Mask));
      }
      at += info->Size;
    }
  }
  return cores ? fmt::format("{} ({} cores, {} threads)", name, cores, threads) : name;
}

std::string Ram() {
  MEMORYSTATUSEX status{};
  status.dwLength = sizeof(status);
  if (!GlobalMemoryStatusEx(&status)) return "unknown";
  return fmt::format("{:.0f} GB", double(status.ullTotalPhys) / double(1ull << 30));
}

Adapter AdapterWithMostMemory() {
  ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return {};
  ComPtr<IDXGIAdapter1> best, adapter;
  DXGI_ADAPTER_DESC1 best_desc{};
  for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
    DXGI_ADAPTER_DESC1 desc;
    if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
    if (!best || desc.DedicatedVideoMemory > best_desc.DedicatedVideoMemory) {
      best = adapter;
      best_desc = desc;
    }
  }
  return Describe(best.Get());
}

Adapter AdapterByLuid(uint32_t luid_low, int32_t luid_high) {
  ComPtr<IDXGIFactory4> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return {};
  LUID luid;
  luid.LowPart = luid_low;
  luid.HighPart = luid_high;
  ComPtr<IDXGIAdapter1> adapter;
  if (FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)))) return {};
  return Describe(adapter.Get());
}
#else
// The distribution (/etc/os-release's PRETTY_NAME, e.g. "SteamOS"), the kernel, and the model on a
// Steam Deck (the firmware's board vendor and product name: no serial number).
std::string Os() {
  std::string text = "Linux";
  {
    std::ifstream file("/etc/os-release");
    for (std::string line; std::getline(file, line);) {
      if (line.rfind("PRETTY_NAME=", 0) != 0) continue;
      std::string value = line.substr(12);
      if (value.size() >= 2 && value.front() == '"' && value.back() == '"') value = value.substr(1, value.size() - 2);
      if (!value.empty()) text = value;
      break;
    }
  }
  utsname name{};
  if (uname(&name) == 0) text += fmt::format("; kernel {}", name.release);
  auto first_line = [](const char* path) {
    std::ifstream file(path);
    std::string line;
    std::getline(file, line);
    return Trim(line);
  };
  if (first_line("/sys/class/dmi/id/board_vendor") == "Valve") {
    text += fmt::format("; Steam Deck ({})", first_line("/sys/class/dmi/id/product_name"));
  }
  return text;
}

std::string Cpu() {
  const std::string name = CpuName();
  const long threads = sysconf(_SC_NPROCESSORS_ONLN);
  // Cores: the distinct (package, core) pairs /proc/cpuinfo lists.
  std::set<std::pair<std::string, std::string>> cores;
  {
    std::ifstream file("/proc/cpuinfo");
    std::string package = "0";
    for (std::string line; std::getline(file, line);) {
      const size_t colon = line.find(':');
      if (colon == std::string::npos) continue;
      std::string key = line.substr(0, colon);  // (padded with tabs)
      key.erase(key.find_last_not_of(" \t") + 1);
      const std::string value = Trim(line.substr(colon + 1));
      if (key == "physical id") package = value;
      if (key == "core id") cores.insert({package, value});
    }
  }
  if (threads <= 0) return name;
  if (cores.empty()) return fmt::format("{} ({} threads)", name, threads);
  return fmt::format("{} ({} cores, {} threads)", name, cores.size(), threads);
}

std::string Ram() {
  const long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGESIZE);
  if (pages <= 0 || page <= 0) return "unknown";
  return fmt::format("{:.0f} GB", double(pages) * double(page) / double(1ull << 30));
}
#endif

}  // namespace fm4::system_info
