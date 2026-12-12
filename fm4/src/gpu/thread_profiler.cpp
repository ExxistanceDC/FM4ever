#include "gpu/thread_profiler.h"
#include "gpu/lock_report.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <condition_variable>
#include <cstdlib>
#include <ctime>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <fmt/format.h>

#include <rex/logging.h>

#include <windows.h>
// dbghelp.h, psapi.h and tlhelp32.h need windows.h first.
#include <dbghelp.h>
#include <psapi.h>
#include <tlhelp32.h>

namespace fm4::gpu {

namespace {

// A module's function table (.pdata), read once: the sampler unwinds without RtlLookupFunctionEntry,
// whose locks the suspended thread may hold.
struct ModuleTable {
  uint64_t base = 0, end = 0;
  const RUNTIME_FUNCTION* functions = nullptr;
  uint32_t count = 0;
};

std::vector<ModuleTable> LoadModuleTables() {
  std::vector<ModuleTable> tables;
  HMODULE modules[1024];
  DWORD needed = 0;
  if (!K32EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) return tables;
  for (DWORD i = 0; i < std::min<DWORD>(needed / sizeof(HMODULE), 1024); ++i) {
    MODULEINFO info;
    if (!K32GetModuleInformation(GetCurrentProcess(), modules[i], &info, sizeof(info))) continue;
    const auto base = reinterpret_cast<const uint8_t*>(info.lpBaseOfDll);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) continue;
    const IMAGE_DATA_DIRECTORY& pdata =
        nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    ModuleTable table;
    table.base = uint64_t(base);
    table.end = table.base + info.SizeOfImage;
    table.functions = reinterpret_cast<const RUNTIME_FUNCTION*>(base + pdata.VirtualAddress);
    table.count = pdata.VirtualAddress ? pdata.Size / sizeof(RUNTIME_FUNCTION) : 0;
    tables.push_back(table);
  }
  std::sort(tables.begin(), tables.end(),
            [](const ModuleTable& a, const ModuleTable& b) { return a.base < b.base; });
  return tables;
}

const ModuleTable* FindModule(const std::vector<ModuleTable>& tables, uint64_t address) {
  auto it = std::upper_bound(tables.begin(), tables.end(), address,
                             [](uint64_t a, const ModuleTable& t) { return a < t.base; });
  if (it == tables.begin()) return nullptr;
  --it;
  return address < it->end ? &*it : nullptr;
}

const RUNTIME_FUNCTION* FindFunction(const ModuleTable& table, uint64_t address) {
  const uint32_t rva = uint32_t(address - table.base);
  const RUNTIME_FUNCTION* first = table.functions;
  const RUNTIME_FUNCTION* last = table.functions + table.count;
  const RUNTIME_FUNCTION* it = std::upper_bound(
      first, last, rva, [](uint32_t r, const RUNTIME_FUNCTION& f) { return r < f.BeginAddress; });
  if (it == first) return nullptr;
  --it;
  if (rva >= it->EndAddress) return nullptr;
  // An entry pointing at another (a function fragment's primary entry).
  if (it->UnwindData & 1) {
    it = reinterpret_cast<const RUNTIME_FUNCTION*>(table.base + (it->UnwindData & ~1u));
  }
  return it;
}

// A thread's host call stack into `frames` (innermost first): suspend, read the context, unwind with
// the modules' .pdata, resume. Nothing is allocated while the thread is suspended (it may hold the
// heap's lock).
int CaptureStack(HANDLE thread, const std::vector<ModuleTable>& tables, uint64_t* frames,
                 int max_frames) {
  int n = 0;
  if (SuspendThread(thread) == DWORD(-1)) return 0;
  CONTEXT context = {};
  context.ContextFlags = CONTEXT_FULL;
  if (GetThreadContext(thread, &context)) {
    for (int i = 0; i < max_frames && context.Rip; ++i) {
      frames[n++] = context.Rip;
      // A return address is past the call: look up the call's function.
      const uint64_t lookup = i ? context.Rip - 1 : context.Rip;
      const ModuleTable* module = FindModule(tables, lookup);
      if (!module) break;  // code outside the modules loaded at the start
      const RUNTIME_FUNCTION* function = FindFunction(*module, lookup);
      if (!function) {
        if (i) break;
        // A leaf function (no unwind data): the return address is on top of the stack.
        context.Rip = *reinterpret_cast<const uint64_t*>(context.Rsp);
        context.Rsp += 8;
        continue;
      }
      void* handler_data = nullptr;
      DWORD64 establisher_frame = 0;
      RtlVirtualUnwind(UNW_FLAG_NHANDLER, module->base, context.Rip,
                       const_cast<PRUNTIME_FUNCTION>(function), &context, &handler_data,
                       &establisher_frame, nullptr);
    }
  }
  ResumeThread(thread);
  return n;
}

// DbgHelp is single-threaded: every call to it under this lock (the reports run on threads of their
// own, gpu\lock_report.cpp's too).
std::recursive_mutex g_dbghelp_mutex;

// Once per process (and again for modules loaded since): DbgHelp's search path gets the folder of
// every module of the process. The modules' debug records name their PDB without a folder
// (/pdbaltpath:%_PDB%), and DbgHelp, reading a loaded module, looks for it on its search path only -
// by default the working folder, out\fm4: FM4ever.pdb and rexruntime.pdb there were found, but not
// bin\fm4_game.pdb (the game code) or bin\rexgpu-xenos.pdb, so every game function was named after
// the nearest of fm4_game.dll's few hundred exports.
void PrepareSymbols() {
  static std::vector<std::wstring> folders;
  static bool initialized = false;
  const HANDLE process = GetCurrentProcess();
  HMODULE modules[1024];
  DWORD needed = 0;
  if (!K32EnumProcessModules(process, modules, sizeof(modules), &needed)) needed = 0;
  const DWORD count = std::min<DWORD>(needed / sizeof(HMODULE), 1024);
  bool new_folder = false;
  for (DWORD i = 0; i < count; ++i) {
    wchar_t file[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(modules[i], file, DWORD(std::size(file)));
    if (!n || n >= std::size(file)) continue;
    std::wstring folder(file, n);
    const size_t slash = folder.find_last_of(L"\\/");
    if (slash == std::wstring::npos) continue;
    folder.resize(slash);
    const bool known = std::any_of(folders.begin(), folders.end(), [&](const std::wstring& f) {
      return CompareStringOrdinal(f.c_str(), int(f.size()), folder.c_str(), int(folder.size()), TRUE) ==
             CSTR_EQUAL;
    });
    if (!known) {
      folders.push_back(folder);
      new_folder = true;
    }
  }
  std::wstring path = L".";
  for (const std::wstring& f : folders) path += L";" + f;
  if (!initialized) {
    initialized = true;
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_FAIL_CRITICAL_ERRORS);
    if (!SymInitializeW(process, path.c_str(), TRUE)) {
      // Initialized before (another tool in the process): the path, and every module read again
      // from it - one loaded with its exports only finds its PDB now.
      SymSetSearchPathW(process, path.c_str());
      SymRefreshModuleList(process);
      for (DWORD i = 0; i < count; ++i) {
        MODULEINFO info;
        wchar_t file[MAX_PATH * 2];
        if (!K32GetModuleInformation(process, modules[i], &info, sizeof(info))) continue;
        const DWORD n = GetModuleFileNameW(modules[i], file, DWORD(std::size(file)));
        if (!n || n >= std::size(file)) continue;
        SymUnloadModule64(process, DWORD64(info.lpBaseOfDll));
        SymLoadModuleExW(process, nullptr, file, nullptr, DWORD64(info.lpBaseOfDll), info.SizeOfImage,
                         nullptr, 0);
      }
    }
    // The game code's PDB, in the log: proof that its functions get their own names.
    if (const HMODULE game = GetModuleHandleW(L"fm4_game.dll")) {
      char buffer[sizeof(SYMBOL_INFO) + 256];
      auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
      symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
      symbol->MaxNameLen = 255;
      DWORD64 displacement = 0;
      SymFromAddr(process, DWORD64(game) + 0x1000, &displacement, symbol);
      IMAGEHLP_MODULEW64 module = {};
      module.SizeOfStruct = sizeof(module);
      if (SymGetModuleInfoW64(process, DWORD64(game), &module)) {
        std::string pdb;
        for (const wchar_t* c = module.LoadedPdbName; *c; ++c) pdb.push_back(*c < 128 ? char(*c) : '?');
        REXLOG_INFO("[profile] symbols of fm4_game.dll: {} ({})", pdb.empty() ? "none" : pdb,
                    module.SymType == SymPdb ? "its PDB: game functions by their own names"
                                             : "no PDB: game functions by the nearest export");
      }
    }
  } else if (new_folder) {
    SymSetSearchPathW(process, path.c_str());
    SymRefreshModuleList(process);
  } else {
    SymRefreshModuleList(process);
  }
}

// Names of code addresses with DbgHelp (the PDBs next to the modules), cached.
class Symbolizer {
 public:
  Symbolizer() {
    std::lock_guard lock(g_dbghelp_mutex);
    PrepareSymbols();
  }
  const std::string& operator()(uint64_t address) {
    std::lock_guard lock(g_dbghelp_mutex);
    auto [it, inserted] = names_.try_emplace(address);
    if (!inserted) return it->second;
    char buffer[sizeof(SYMBOL_INFO) + 512];
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
    symbol->MaxNameLen = 511;
    DWORD64 displacement = 0;
    IMAGEHLP_MODULE64 module = {};
    module.SizeOfStruct = sizeof(module);
    const std::string module_name =
        SymGetModuleInfo64(process_, address, &module) ? module.ModuleName : "?";
    if (SymFromAddr(process_, address, &displacement, symbol)) {
      it->second = module_name + "!" + std::string(symbol->Name, symbol->NameLen);
    } else {
      it->second = fmt::format("{}+0x{:X}", module_name, address - module.BaseOfImage);
    }
    return it->second;
  }
  // The source line of a code address (file name without its folders), from the PDB's line table;
  // "?" without one.
  const std::string& Line(uint64_t address) {
    std::lock_guard lock(g_dbghelp_mutex);
    auto [it, inserted] = lines_.try_emplace(address);
    if (!inserted) return it->second;
    IMAGEHLP_LINE64 line = {};
    line.SizeOfStruct = sizeof(line);
    DWORD displacement = 0;
    if (SymGetLineFromAddr64(process_, address, &displacement, &line) && line.FileName) {
      std::string file = line.FileName;
      if (const size_t slash = file.find_last_of("\\/"); slash != std::string::npos) {
        file.erase(0, slash + 1);
      }
      it->second = fmt::format("{}:{}", file, line.LineNumber);
    } else {
      it->second = "?";
    }
    return it->second;
  }

 private:
  HANDLE process_ = GetCurrentProcess();
  std::unordered_map<uint64_t, std::string> names_;
  std::unordered_map<uint64_t, std::string> lines_;
};

}  // namespace

struct ThreadProfiler::State {
  uint64_t start_frame = 0;
  double seconds = 0;
  std::vector<std::string> focus;  // name substrings
  uint64_t frames = 0;
  HANDLE target = nullptr;
  std::thread sampler;
  // Samples: a frame count, then that many return addresses (innermost first).
  std::vector<uint64_t> samples;
  uint32_t sample_count = 0;

  void Sample(const std::vector<ModuleTable>& tables);
  void Report();
};

ThreadProfiler::ThreadProfiler(uint64_t start_frame, double seconds, std::string focus)
    : state_(std::make_unique<State>()) {
  state_->start_frame = start_frame;
  state_->seconds = seconds;
  for (size_t start = 0; start < focus.size();) {
    const size_t end = std::min(focus.find(',', start), focus.size());
    if (end > start) state_->focus.push_back(focus.substr(start, end - start));
    start = end + 1;
  }
}

ThreadProfiler::~ThreadProfiler() {
  if (state_->sampler.joinable()) state_->sampler.join();
  if (state_->target) CloseHandle(state_->target);
}

void ThreadProfiler::OnSwap(const rex::system::GpuSwapInfo&) {
  if (++state_->frames != state_->start_frame) return;
  if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
                       &state_->target,
                       THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                       0)) {
    REXLOG_ERROR("[profile] cannot open the GPU thread");
    return;
  }
  REXLOG_INFO("[profile] sampling the GPU thread for {:.0f} s from frame {}", state_->seconds,
              state_->start_frame);
  State* state = state_.get();
  state_->sampler = std::thread([state] {
    const std::vector<ModuleTable> tables = LoadModuleTables();
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_ALL_ACCESS);
    const auto end = std::chrono::steady_clock::now() +
                     std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                         std::chrono::duration<double>(state->seconds));
    while (std::chrono::steady_clock::now() < end) {
      state->Sample(tables);
      LARGE_INTEGER due;
      due.QuadPart = -10000;  // 1 ms
      if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
        WaitForSingleObject(timer, INFINITE);
      } else {
        Sleep(1);
      }
    }
    if (timer) CloseHandle(timer);
    state->Report();
  });
}

void ThreadProfiler::State::Sample(const std::vector<ModuleTable>& tables) {
  constexpr int kMaxFrames = 64;
  uint64_t frames[kMaxFrames];
  const int n = CaptureStack(target, tables, frames, kMaxFrames);
  if (!n) return;
  samples.push_back(uint64_t(n));
  samples.insert(samples.end(), frames, frames + n);
  ++sample_count;
}

void ThreadProfiler::State::Report() {
  Symbolizer name_of;
  std::unordered_map<std::string, uint32_t> self, total, self_by_line, self_by_caller;
  std::unordered_set<std::string> seen;
  // Per focus: samples inside it, by the function it called (or "(self)"), and its own samples
  // (inlined code included) by source line.
  std::vector<std::unordered_map<std::string, uint32_t>> callees(focus.size());
  std::vector<std::unordered_map<std::string, uint32_t>> self_lines(focus.size());
  std::vector<uint32_t> focus_samples(focus.size());
  std::vector<const std::string*> stack;
  for (size_t i = 0; i < samples.size();) {
    const uint32_t n = uint32_t(samples[i++]);
    seen.clear();
    stack.clear();
    for (uint32_t k = 0; k < n; ++k) {
      // Return addresses: the call's function is at address - 1.
      const std::string& name = name_of(k ? samples[i + k] - 1 : samples[i + k]);
      stack.push_back(&name);
      if (!k) {
        ++self[name];
        ++self_by_line[name + " " + name_of.Line(samples[i])];
      } else if (k == 1) {
        // Who called the innermost function, and from which line.
        ++self_by_caller[*stack[0] + " <- " + name + " " + name_of.Line(samples[i + 1] - 1)];
      }
      if (seen.insert(name).second) ++total[name];
    }
    // The outermost frame of each focus function; its callee is the frame inside it.
    for (size_t f = 0; f < focus.size(); ++f) {
      for (size_t k = stack.size(); k-- > 0;) {
        if (stack[k]->find(focus[f]) == std::string::npos) continue;
        ++focus_samples[f];
        ++callees[f][k ? *stack[k - 1] : std::string("(self)")];
        // The line inside the focus function: where it was, or the call it was in.
        ++self_lines[f][name_of.Line(k ? samples[i + k] - 1 : samples[i + k])];
        break;
      }
    }
    i += n;
  }
  auto sorted = [](const std::unordered_map<std::string, uint32_t>& counts) {
    std::vector<std::pair<std::string, uint32_t>> v(counts.begin(), counts.end());
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    return v;
  };
  const double scale = sample_count ? 100.0 / sample_count : 0;
  REXLOG_INFO("[profile] GPU thread: {} samples over {:.0f} s", sample_count, seconds);
  REXLOG_INFO("[profile] by total (anywhere on the stack): total% self% function");
  size_t lines = 0;
  for (const auto& [name, count] : sorted(total)) {
    if (++lines > 70) break;
    REXLOG_INFO("[profile]   {:5.1f} {:5.1f} {}", count * scale, self[name] * scale, name);
  }
  REXLOG_INFO("[profile] by self (innermost frame): self% function");
  lines = 0;
  for (const auto& [name, count] : sorted(self)) {
    if (++lines > 40) break;
    REXLOG_INFO("[profile]   {:5.1f} {}", count * scale, name);
  }
  REXLOG_INFO("[profile] by self and source line (inlined code at its own line): self% function line");
  lines = 0;
  for (const auto& [name, count] : sorted(self_by_line)) {
    if (++lines > 60) break;
    REXLOG_INFO("[profile]   {:5.1f} {}", count * scale, name);
  }
  REXLOG_INFO("[profile] by self and its caller: self% function <- caller line");
  lines = 0;
  for (const auto& [name, count] : sorted(self_by_caller)) {
    if (++lines > 60) break;
    REXLOG_INFO("[profile]   {:5.1f} {}", count * scale, name);
  }
  for (size_t f = 0; f < focus.size(); ++f) {
    REXLOG_INFO("[profile] inside '{}' ({:.1f}% of all samples), by callee: % of all, function",
                focus[f], focus_samples[f] * scale);
    lines = 0;
    for (const auto& [name, count] : sorted(callees[f])) {
      if (++lines > 25) break;
      REXLOG_INFO("[profile]   {:5.1f} {}", count * scale, name);
    }
    REXLOG_INFO("[profile] inside '{}', by its source line (its own code and the calls it makes "
                "there): % of all, line",
                focus[f]);
    lines = 0;
    for (const auto& [name, count] : sorted(self_lines[f])) {
      if (++lines > 40) break;
      REXLOG_INFO("[profile]   {:5.1f} {}", count * scale, name);
    }
  }
}

namespace {

std::atomic<bool> g_process_profile_running{false};

// A close while sampling (FinishReportsAtClose): the samplers stop early and write what they have.
std::atomic<bool> g_finish{false};
std::mutex g_running_mutex;
std::condition_variable g_running_changed;
int g_running = 0;  // samplers whose report is not written yet

void SamplerStarted() {
  std::lock_guard lock(g_running_mutex);
  ++g_running;
}

void SamplerDone() {
  {
    std::lock_guard lock(g_running_mutex);
    --g_running;
  }
  g_running_changed.notify_all();
}

// The local time `seconds` from now, HH:MM:SS (for "the report follows at ...").
std::string ClockIn(double seconds) {
  const std::time_t at = std::time(nullptr) + std::time_t(seconds + 0.999);
  std::tm local{};
  localtime_s(&local, &at);
  char text[16] = {};
  std::strftime(text, sizeof(text), "%H:%M:%S", &local);
  return text;
}

uint64_t FileTimeTicks(const FILETIME& t) {  // 100 ns units
  return (uint64_t(t.dwHighDateTime) << 32) | t.dwLowDateTime;
}

uint64_t ThreadCpuTicks(HANDLE thread) {
  FILETIME creation, exit, kernel, user;
  if (!GetThreadTimes(thread, &creation, &exit, &kernel, &user)) return 0;
  return FileTimeTicks(kernel) + FileTimeTicks(user);
}

struct SampledThread {
  HANDLE handle = nullptr;
  std::string name;
  uint64_t cpu_start = 0;
  std::vector<uint64_t> samples;  // a frame count, then that many return addresses
  uint32_t sample_count = 0;
};

void ReportProcessProfile(std::map<DWORD, SampledThread>& threads, double seconds) {
  Symbolizer name_of;
  struct Row {
    DWORD id;
    SampledThread* thread;
    double cpu_ms;
    bool swaps;
  };
  std::vector<Row> rows;
  for (auto& [id, thread] : threads) {
    const uint64_t cpu_end = ThreadCpuTicks(thread.handle);
    const double cpu_ms = cpu_end > thread.cpu_start ? double(cpu_end - thread.cpu_start) / 1e4 : 0;
    bool swaps = false;
    for (size_t i = 0; i < thread.samples.size() && !swaps;) {
      const uint32_t n = uint32_t(thread.samples[i++]);
      for (uint32_t k = 0; k < n && !swaps; ++k) {
        swaps = name_of(k ? thread.samples[i + k] - 1 : thread.samples[i + k]).find("VdSwap") !=
                std::string::npos;
      }
      i += n;
    }
    rows.push_back({id, &thread, cpu_ms, swaps});
  }
  std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.cpu_ms > b.cpu_ms; });
  double total_ms = 0;
  for (const Row& row : rows) total_ms += row.cpu_ms;
  REXLOG_INFO("[profile] every thread over {:.0f} s: {} threads, {:.0f} ms CPU in all ({:.1f} cores)",
              seconds, rows.size(), total_ms, total_ms / (seconds * 1000));
  // FM4_DEBUG_PROFILE_ALL_THREADS=1 (test aid): every thread, idle ones too - what each waits in
  // (a hang).
  static const bool all = std::getenv("FM4_DEBUG_PROFILE_ALL_THREADS") != nullptr;
  for (size_t r = 0; r < rows.size(); ++r) {
    const Row& row = rows[r];
    // The threads using the most CPU, and the one that swaps frames whatever it uses.
    if (!all && r >= 10 && !row.swaps) continue;
    if (!all && row.cpu_ms < 1 && !row.swaps) continue;
    SampledThread& t = *row.thread;
    REXLOG_INFO("[profile] thread {} '{}'{}: {:.0f} ms CPU ({:.0f}% of a core), {} samples", row.id,
                t.name, row.swaps ? " (swaps frames)" : "", row.cpu_ms,
                row.cpu_ms / (seconds * 10), t.sample_count);
    std::unordered_map<std::string, uint32_t> self, total;
    std::unordered_set<std::string> seen;
    for (size_t i = 0; i < t.samples.size();) {
      const uint32_t n = uint32_t(t.samples[i++]);
      seen.clear();
      for (uint32_t k = 0; k < n; ++k) {
        const std::string& name = name_of(k ? t.samples[i + k] - 1 : t.samples[i + k]);
        if (!k) ++self[name];
        if (seen.insert(name).second) ++total[name];
      }
      i += n;
    }
    auto sorted = [](const std::unordered_map<std::string, uint32_t>& counts) {
      std::vector<std::pair<std::string, uint32_t>> v(counts.begin(), counts.end());
      std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
      return v;
    };
    const double scale = t.sample_count ? 100.0 / t.sample_count : 0;
    size_t lines = 0;
    for (const auto& [name, count] : sorted(self)) {
      if (++lines > 6) break;
      REXLOG_INFO("[profile]     self {:5.1f} {}", count * scale, name);
    }
    lines = 0;
    for (const auto& [name, count] : sorted(total)) {
      if (++lines > 14) break;
      REXLOG_INFO("[profile]     total {:5.1f} {}", count * scale, name);
    }
    // Its most frequent call stacks, innermost first, up to the first frames of the thread's own
    // code - for a waiting thread, what it waits in.
    std::unordered_map<std::string, uint32_t> stacks;
    for (size_t i = 0; i < t.samples.size();) {
      const uint32_t n = uint32_t(t.samples[i++]);
      std::string key;
      for (uint32_t k = 0; k < std::min(n, 14u); ++k) {
        if (k) key += " < ";
        std::string name = name_of(k ? t.samples[i + k] - 1 : t.samples[i + k]);
        if (const size_t bang = name.find('!'); bang != std::string::npos) name.erase(0, bang + 1);
        if (name.size() > 60) name.resize(60);
        key += name;
      }
      ++stacks[key];
      i += n;
    }
    lines = 0;
    for (const auto& [key, count] : sorted(stacks)) {
      if (++lines > 3) break;
      REXLOG_INFO("[profile]     stack {:5.1f} {}", count * scale, key);
    }
  }
}

}  // namespace

void StartProcessProfile(double seconds) {
  bool expected = false;
  if (!g_process_profile_running.compare_exchange_strong(expected, true)) {
    REXLOG_INFO("[profile] already sampling every thread");
    return;
  }
  // The report needs the samples first and then a few seconds for the names (the game code's PDB is
  // large); closing the game before then writes it at once (FinishReportsAtClose).
  REXLOG_INFO("[profile] sampling every thread for {:.0f} s; the report follows in this log at about "
              "{} (closing the game sooner ends the sampling there and writes it before the game "
              "quits)",
              seconds, ClockIn(seconds + 5));
  SamplerStarted();
  std::thread([seconds] {
    const std::vector<ModuleTable> tables = LoadModuleTables();
    const DWORD self_id = GetCurrentThreadId(), pid = GetCurrentProcessId();
    std::map<DWORD, SampledThread> threads;
    // New threads are picked up every quarter second.
    auto refresh = [&] {
      HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
      if (snapshot == INVALID_HANDLE_VALUE) return;
      THREADENTRY32 entry = {};
      entry.dwSize = sizeof(entry);
      for (BOOL ok = Thread32First(snapshot, &entry); ok; ok = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != pid || entry.th32ThreadID == self_id ||
            threads.contains(entry.th32ThreadID)) {
          continue;
        }
        HANDLE handle = OpenThread(
            THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
            entry.th32ThreadID);
        if (!handle) continue;
        SampledThread& t = threads[entry.th32ThreadID];
        t.handle = handle;
        t.cpu_start = ThreadCpuTicks(handle);
        PWSTR description = nullptr;
        if (SUCCEEDED(GetThreadDescription(handle, &description)) && description) {
          for (const wchar_t* c = description; *c; ++c) t.name.push_back(*c < 128 ? char(*c) : '?');
          LocalFree(description);
        }
      }
      CloseHandle(snapshot);
    };
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_ALL_ACCESS);
    const auto start = std::chrono::steady_clock::now();
    const auto end = start + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                 std::chrono::duration<double>(seconds));
    auto next_refresh = start;
    constexpr int kMaxFrames = 64;
    uint64_t frames[kMaxFrames];
    for (auto now = start; now < end && !g_finish.load(std::memory_order_relaxed);
         now = std::chrono::steady_clock::now()) {
      if (now >= next_refresh) {
        refresh();
        next_refresh = now + std::chrono::milliseconds(250);
      }
      for (auto& [id, t] : threads) {
        const int n = CaptureStack(t.handle, tables, frames, kMaxFrames);
        if (!n) continue;
        t.samples.push_back(uint64_t(n));
        t.samples.insert(t.samples.end(), frames, frames + n);
        ++t.sample_count;
      }
      LARGE_INTEGER due;
      due.QuadPart = -50000;  // 5 ms
      if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
        WaitForSingleObject(timer, INFINITE);
      } else {
        Sleep(5);
      }
    }
    if (timer) CloseHandle(timer);
    const double sampled =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (sampled + 0.5 < seconds) {
      REXLOG_INFO("[profile] the game is closing: the profile covers the first {:.0f} s", sampled);
    }
    ReportProcessProfile(threads, std::min(seconds, sampled));
    for (auto& [id, t] : threads) CloseHandle(t.handle);
    g_process_profile_running.store(false);
    SamplerDone();
  }).detach();
}

namespace {
std::atomic<bool> g_stack_dump_running{false};
}  // namespace

void StartStackDump(std::string path, double seconds,
                    std::vector<std::pair<uint32_t, std::string>> threads) {
  bool expected = false;
  if (!g_stack_dump_running.compare_exchange_strong(expected, true)) return;
  REXLOG_INFO("[profile] stack samples of {} threads for {:.0f} s into {}", threads.size(), seconds,
              path);
  SamplerStarted();
  std::thread([path = std::move(path), seconds, threads = std::move(threads)] {
    const std::vector<ModuleTable> tables = LoadModuleTables();
    struct Target {
      HANDLE handle;
      std::string label;
      // Per sample: its QPC time, a frame count, then that many return addresses.
      std::vector<uint64_t> samples;
    };
    std::vector<Target> targets;
    for (const auto& [id, label] : threads) {
      HANDLE handle = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                                 FALSE, id);
      if (handle) targets.push_back({handle, label, {}});
    }
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_ALL_ACCESS);
    const auto end = std::chrono::steady_clock::now() +
                     std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                         std::chrono::duration<double>(seconds));
    constexpr int kMaxFrames = 48;
    uint64_t frames[kMaxFrames];
    while (std::chrono::steady_clock::now() < end && !g_finish.load(std::memory_order_relaxed)) {
      for (Target& t : targets) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        const int n = CaptureStack(t.handle, tables, frames, kMaxFrames);
        if (!n) continue;
        t.samples.push_back(uint64_t(now.QuadPart));
        t.samples.push_back(uint64_t(n));
        t.samples.insert(t.samples.end(), frames, frames + n);
      }
      LARGE_INTEGER due;
      due.QuadPart = -10000;  // 1 ms
      if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
        WaitForSingleObject(timer, INFINITE);
      } else {
        Sleep(1);
      }
    }
    if (timer) CloseHandle(timer);
    // Functions by name, numbered in the order met.
    Symbolizer name_of;
    std::unordered_map<std::string, uint32_t> ids;
    std::vector<const std::string*> names;
    std::FILE* out = std::fopen(path.c_str(), "w");
    if (out) {
      std::fprintf(out, "# stack samples: s,<QPC ms>,<thread>,<function ids, innermost first>; "
                        "f,<id>,<function>\n");
      size_t count = 0;
      for (const Target& t : targets) {
        for (size_t i = 0; i < t.samples.size();) {
          const double ms = double(t.samples[i]) * 1000.0 / double(frequency.QuadPart);
          const uint32_t n = uint32_t(t.samples[i + 1]);
          i += 2;
          std::string line = fmt::format("s,{:.3f},{},", ms, t.label);
          for (uint32_t k = 0; k < n; ++k) {
            const std::string& name = name_of(k ? t.samples[i + k] - 1 : t.samples[i + k]);
            auto [it, inserted] = ids.try_emplace(name, uint32_t(names.size()));
            if (inserted) names.push_back(&it->first);
            line += fmt::format("{}{}", k ? ";" : "", it->second);
          }
          std::fprintf(out, "%s\n", line.c_str());
          i += n;
          ++count;
        }
      }
      for (size_t id = 0; id < names.size(); ++id) {
        std::fprintf(out, "f,%zu,%s\n", id, names[id]->c_str());
      }
      std::fclose(out);
      REXLOG_INFO("[profile] {} stack samples written to {}", count, path);
    } else {
      REXLOG_ERROR("[profile] cannot write {}", path);
    }
    for (Target& t : targets) CloseHandle(t.handle);
    g_stack_dump_running.store(false);
    SamplerDone();
  }).detach();
}

std::string CodeName(uint64_t address) {
  static Symbolizer* name_of = new Symbolizer;  // never destroyed: used until the process ends
  std::lock_guard lock(g_dbghelp_mutex);
  return (*name_of)(address);
}

std::string CodeModuleOffset(uint64_t address) {
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(address), &module) ||
      !module) {
    return fmt::format("0x{:X}", address);
  }
  wchar_t file[MAX_PATH * 2];
  const DWORD n = GetModuleFileNameW(module, file, DWORD(std::size(file)));
  std::string name;
  for (DWORD i = 0; i < n && i < std::size(file); ++i) name.push_back(file[i] < 128 ? char(file[i]) : '?');
  if (const size_t slash = name.find_last_of("\\/"); slash != std::string::npos) name.erase(0, slash + 1);
  return fmt::format("{}+0x{:X}", name, address - uint64_t(module));
}

std::string ThreadName(uint32_t thread_id) {
  static std::mutex mutex;
  static std::unordered_map<uint32_t, std::string> names;
  std::lock_guard lock(mutex);
  auto [it, inserted] = names.try_emplace(thread_id);
  if (!inserted && !it->second.empty()) return it->second;
  if (HANDLE handle = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, thread_id)) {
    PWSTR description = nullptr;
    if (SUCCEEDED(GetThreadDescription(handle, &description)) && description) {
      for (const wchar_t* c = description; *c; ++c) it->second.push_back(*c < 128 && *c != '\'' ? char(*c) : '?');
      LocalFree(description);
    }
    CloseHandle(handle);
  }
  return it->second;
}

void FinishReportsAtClose() {
  lock_report::Finish();
  g_finish.store(true, std::memory_order_relaxed);
  std::unique_lock lock(g_running_mutex);
  if (!g_running) return;
  REXLOG_INFO("[profile] the game is closing: writing the profile so far before it quits");
  // The names take a few seconds the first time (the game code's PDB); a stuck sampler is not
  // waited for longer than this.
  if (!g_running_changed.wait_for(lock, std::chrono::seconds(60), [] { return g_running == 0; })) {
    REXLOG_WARN("[profile] the profile was not written within 60 s; the game quits without it");
  }
}

}  // namespace fm4::gpu
