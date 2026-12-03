#include "app/crash_handler.h"
#include "app/install_paths.h"

#include "fm4ever_version.h"
#include "game/guest_debug.h"
#include "app/path_text.h"

#include <atomic>
#include <csignal>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <string>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/system/thread.h>
#include <rex/system/thread_state.h>
#include <rex/system/xmemory.h>

#include <algorithm>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#if FM4EVER_DEV_TOOLS
// dbghelp.h needs windows.h first.
#include <dbghelp.h>
#endif
#elif defined(__linux__)
#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <signal.h>
#include <ucontext.h>
#include <unistd.h>

#include <ctime>

#include <SDL3/SDL.h>  // Fatal's message box

#include <rex/exception_handler.h>
#endif

REXCVAR_DECLARE(std::string, log_file);

namespace fm4::crash_handler {
namespace {

#if defined(_WIN32)

#if FM4EVER_DEV_TOOLS
// The development build's crash files (the end-user build writes the report into the
// log only): <log dir>\fm4-crash-<date>-<time>.txt and .dmp, the newest kKeptReports of each kept.
std::wstring g_report_stem;  // <log dir>\fm4-crash-  (time and extension appended at crash time)
constexpr size_t kKeptReports = 10;

// fm4-crash-yyyymmdd-hhmmss.txt / .dmp exactly: the files this handler makes, the only ones it
// deletes. Their names sort by time.
void PruneReports(const std::filesystem::path& dir) {
  for (const char* extension : {".txt", ".dmp"}) {
    std::vector<std::filesystem::path> reports;
    std::error_code ec;
    for (const auto& entry : fm4::FolderEntries(dir)) {
      const std::string name = fm4::PathText(entry.path().filename());
      const std::string ext(extension);
      if (name.size() != 25 + ext.size() || name.compare(0, 10, "fm4-crash-") != 0 ||
          name[18] != '-' || name.compare(25, ext.size(), ext) != 0) {
        continue;
      }
      bool digits = true;
      for (size_t i = 10; i < 25; ++i) {
        if (i != 18 && (name[i] < '0' || name[i] > '9')) digits = false;
      }
      if (digits && entry.is_regular_file(ec)) reports.push_back(entry.path());
    }
    if (reports.size() <= kKeptReports) continue;
    std::sort(reports.begin(), reports.end());
    for (size_t i = 0; i + kKeptReports < reports.size(); ++i) {
      std::filesystem::remove(reports[i], ec);
    }
  }
}
#endif

std::atomic<bool> g_reported{false};

std::string ModuleAndRva(uint64_t address) {
  HMODULE module = nullptr;
  if (!GetModuleHandleExW(
          GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          reinterpret_cast<LPCWSTR>(address), &module)) {
    return fmt::format("{:016X}", address);
  }
  wchar_t path[MAX_PATH];
  const DWORD n = GetModuleFileNameW(module, path, MAX_PATH);
  const std::string name = fm4::PathText(std::filesystem::path(std::wstring(path, n)).filename());
  return fmt::format("{}+0x{:X}", name, address - reinterpret_cast<uint64_t>(module));
}

// Host frames from `context` outward (x64 unwind data; frames without it are leaf functions).
std::string HostStack(CONTEXT context, int max_frames) {
  std::string out;
  for (int i = 0; i < max_frames && context.Rip; ++i) {
    out += fmt::format("\n    #{:02} {}", i, ModuleAndRva(context.Rip));
    DWORD64 image_base = 0;
    PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(context.Rip, &image_base, nullptr);
    if (!function) {
      context.Rip = *reinterpret_cast<DWORD64*>(context.Rsp);
      context.Rsp += 8;
      continue;
    }
    void* handler_data = nullptr;
    DWORD64 establisher_frame = 0;
    RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, context.Rip, function, &context,
                     &handler_data, &establisher_frame, nullptr);
  }
  return out;
}

std::string GuestThreadReport(uint64_t fault_address, bool have_fault_address) {
  auto* state = rex::runtime::ThreadState::Get();
  if (!state || !state->context()) return "\n  guest: not a guest thread";
  const PPCContext& c = *state->context();
  const uint8_t* base = state->memory()->virtual_membase();
  auto* thread = rex::runtime::Thread::GetCurrentThread();
  std::string out = fmt::format("\n  guest thread {:X} '{}'", state->thread_id(),
                                thread ? thread->thread_name() : std::string());
  if (have_fault_address) {
    const uint64_t offset = fault_address - reinterpret_cast<uint64_t>(base);
    if (fault_address >= reinterpret_cast<uint64_t>(base) && offset < 0x100000000ull) {
      out += fmt::format("\n  fault is guest address {:08X}", uint32_t(offset));
    }
  }
  out += fmt::format(
      "\n  lr={:08X} ctr={:08X} last_indirect={:08X} r1={:08X} r2={:08X} r13={:08X}"
      "\n  r3={:08X} r4={:08X} r5={:08X} r6={:08X} r7={:08X} r8={:08X} r9={:08X} r10={:08X}"
      "\n  r11={:08X} r12={:08X} r28={:08X} r29={:08X} r30={:08X} r31={:08X}"
      "\n  guest stack: {}",
      uint32_t(c.lr), c.ctr.u32, c.last_indirect_target, c.r1.u32, c.r2.u32, c.r13.u32, c.r3.u32,
      c.r4.u32, c.r5.u32, c.r6.u32, c.r7.u32, c.r8.u32, c.r9.u32, c.r10.u32, c.r11.u32, c.r12.u32,
      c.r28.u32, c.r29.u32, c.r30.u32, c.r31.u32, GuestCallStack(c, base, 16));
  return out;
}

void WriteReport(const std::string& text, EXCEPTION_POINTERS* pointers) {
#if !FM4EVER_DEV_TOOLS
  // The end-user build: the report goes into the log alone (written only when the player has the
  // log on, DIAGNOSTICS > DIAGNOSTIC LOG; error lines are flushed as they are written).
  (void)pointers;
  REXLOG_ERROR("[fm4] CRASH{}", text);
#else
  SYSTEMTIME t;
  GetLocalTime(&t);
  const std::wstring stem = g_report_stem + std::format(L"{:04}{:02}{:02}-{:02}{:02}{:02}", t.wYear,
                                                        t.wMonth, t.wDay, t.wHour, t.wMinute,
                                                        t.wSecond);
  // The report goes to its own file first: the logger may be the thing that crashed.
  HANDLE file = CreateFileW((stem + L".txt").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file != INVALID_HANDLE_VALUE) {
    DWORD written = 0;
    WriteFile(file, text.data(), DWORD(text.size()), &written, nullptr);
    CloseHandle(file);
  }
  HANDLE dump = CreateFileW((stem + L".dmp").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
  if (dump != INVALID_HANDLE_VALUE) {
    MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(), pointers, FALSE};
    MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), dump,
                      MINIDUMP_TYPE(MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules),
                      pointers ? &info : nullptr, nullptr, nullptr);
    CloseHandle(dump);
  }
  REXLOG_ERROR("[fm4] CRASH{}", text);
  REXLOG_ERROR("[fm4] crash report: {}.txt / .dmp", fm4::PathText(std::filesystem::path(stem)));
#endif
}

std::string Report(const char* what, const CONTEXT& context, uint64_t fault_address,
                   bool have_fault_address) {
  std::string text =
      fmt::format("\n  {}\n  {}\n  host stack:{}", FM4EVER_VERSION_LINE, what, HostStack(context, 32));
  text += GuestThreadReport(fault_address, have_fault_address);
  return text + "\n";
}

LONG WINAPI OnUnhandledException(EXCEPTION_POINTERS* pointers) {
  if (g_reported.exchange(true)) return EXCEPTION_CONTINUE_SEARCH;
  const EXCEPTION_RECORD& record = *pointers->ExceptionRecord;
  std::string what = fmt::format("unhandled exception {:08X} at {}", record.ExceptionCode,
                                 ModuleAndRva(uint64_t(record.ExceptionAddress)));
  bool have_fault_address = false;
  uint64_t fault_address = 0;
  if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2) {
    static constexpr const char* kOps[] = {"read", "write", "?", "?", "?", "?", "?", "?", "execute"};
    const uint64_t op = record.ExceptionInformation[0];
    fault_address = record.ExceptionInformation[1];
    have_fault_address = true;
    what += fmt::format(" ({} of {:016X})", op < 9 ? kOps[op] : "?", fault_address);
  }
  WriteReport(Report(what.c_str(), *pointers->ContextRecord, fault_address, have_fault_address),
              pointers);
  return EXCEPTION_CONTINUE_SEARCH;
}

void ReportHere(const char* what) {
  if (g_reported.exchange(true)) return;
  CONTEXT context{};
  RtlCaptureContext(&context);
  WriteReport(Report(what, context, 0, false), nullptr);
}

void OnAbort(int) {
  ReportHere("abort()");
}

void OnTerminate() {
  ReportHere("std::terminate");
  std::abort();
}

#elif defined(__linux__)

// The Linux build: the same report from signals. A fault the SDK's own handlers do not take (its MMIO and write
// watches, SDK exception_handler_posix.cpp) reaches OnException, installed after them (InstallAfterRuntime); the
// signals the SDK leaves alone (SIGBUS, SIGFPE) and anything before the runtime is up reach OnSignal directly. After
// the report the signal's default action ends the process, as Windows' search goes on to its own end.

#if FM4EVER_DEV_TOOLS
// The development build's crash files: <log dir>/fm4-crash-<date>-<time>.txt (no minidump on Linux), the newest
// kKeptReports kept.
std::string g_report_stem;  // <log dir>/fm4-crash-
constexpr size_t kKeptReports = 10;

// fm4-crash-yyyymmdd-hhmmss.txt exactly: the files this handler makes, the only ones it deletes.
void PruneReports(const std::filesystem::path& dir) {
  std::vector<std::filesystem::path> reports;
  std::error_code ec;
  for (const auto& entry : fm4::FolderEntries(dir)) {
    const std::string name = fm4::PathText(entry.path().filename());
    if (name.size() != 29 || name.compare(0, 10, "fm4-crash-") != 0 || name[18] != '-' ||
        name.compare(25, 4, ".txt") != 0) {
      continue;
    }
    bool digits = true;
    for (size_t i = 10; i < 25; ++i) {
      if (i != 18 && (name[i] < '0' || name[i] > '9')) digits = false;
    }
    if (digits && entry.is_regular_file(ec)) reports.push_back(entry.path());
  }
  if (reports.size() <= kKeptReports) return;
  std::sort(reports.begin(), reports.end());
  for (size_t i = 0; i + kKeptReports < reports.size(); ++i) std::filesystem::remove(reports[i], ec);
}
#endif

std::atomic<bool> g_reported{false};

std::string ModuleAndOffset(uint64_t address) {
  Dl_info info{};
  if (dladdr(reinterpret_cast<void*>(address), &info) && info.dli_fname && info.dli_fbase) {
    const std::string name = fm4::PathText(std::filesystem::path(info.dli_fname).filename());
    return fmt::format("{}+0x{:X}", name, address - reinterpret_cast<uint64_t>(info.dli_fbase));
  }
  return fmt::format("{:016X}", address);
}

// The faulting instruction first (when known), then the frames from here outward (glibc's unwinder, through the
// signal frame).
std::string HostStack(uint64_t pc, int max_frames) {
  std::string out;
  int i = 0;
  if (pc) out += fmt::format("\n    #{:02} {}", i++, ModuleAndOffset(pc));
  void* frames[64];
  const int n = backtrace(frames, std::min(max_frames, 64));
  for (int k = 0; k < n && i < max_frames; ++k) {
    out += fmt::format("\n    #{:02} {}", i++, ModuleAndOffset(reinterpret_cast<uint64_t>(frames[k])));
  }
  return out;
}

std::string GuestThreadReport(uint64_t fault_address, bool have_fault_address) {
  auto* state = rex::runtime::ThreadState::Get();
  if (!state || !state->context()) return "\n  guest: not a guest thread";
  const PPCContext& c = *state->context();
  const uint8_t* base = state->memory()->virtual_membase();
  auto* thread = rex::runtime::Thread::GetCurrentThread();
  std::string out = fmt::format("\n  guest thread {:X} '{}'", state->thread_id(),
                                thread ? thread->thread_name() : std::string());
  if (have_fault_address) {
    const uint64_t offset = fault_address - reinterpret_cast<uint64_t>(base);
    if (fault_address >= reinterpret_cast<uint64_t>(base) && offset < 0x100000000ull) {
      out += fmt::format("\n  fault is guest address {:08X}", uint32_t(offset));
    }
  }
  out += fmt::format(
      "\n  lr={:08X} ctr={:08X} last_indirect={:08X} r1={:08X} r2={:08X} r13={:08X}"
      "\n  r3={:08X} r4={:08X} r5={:08X} r6={:08X} r7={:08X} r8={:08X} r9={:08X} r10={:08X}"
      "\n  r11={:08X} r12={:08X} r28={:08X} r29={:08X} r30={:08X} r31={:08X}"
      "\n  guest stack: {}",
      uint32_t(c.lr), c.ctr.u32, c.last_indirect_target, c.r1.u32, c.r2.u32, c.r13.u32, c.r3.u32,
      c.r4.u32, c.r5.u32, c.r6.u32, c.r7.u32, c.r8.u32, c.r9.u32, c.r10.u32, c.r11.u32, c.r12.u32,
      c.r28.u32, c.r29.u32, c.r30.u32, c.r31.u32, GuestCallStack(c, base, 16));
  return out;
}

void WriteReport(const std::string& text) {
#if !FM4EVER_DEV_TOOLS
  // The end-user build: the report goes into the log alone (written only when the player has the log on,
  // DIAGNOSTICS > DIAGNOSTIC LOG).
  REXLOG_ERROR("[fm4] CRASH{}", text);
#else
  const std::time_t now = std::time(nullptr);
  std::tm t{};
  localtime_r(&now, &t);
  const std::string path = g_report_stem + fmt::format("{:04}{:02}{:02}-{:02}{:02}{:02}.txt", t.tm_year + 1900,
                                                       t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
  // The report goes to its own file first: the logger may be the thing that crashed.
  const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd >= 0) {
    for (size_t done = 0; done < text.size();) {
      const ssize_t n = write(fd, text.data() + done, text.size() - done);
      if (n <= 0) break;
      done += size_t(n);
    }
    close(fd);
  }
  REXLOG_ERROR("[fm4] CRASH{}", text);
  REXLOG_ERROR("[fm4] crash report: {}", path);
#endif
  rex::FlushLogging();
}

std::string Report(const char* what, uint64_t pc, uint64_t fault_address, bool have_fault_address) {
  std::string text = fmt::format("\n  {}\n  {}\n  host stack:{}", FM4EVER_VERSION_LINE, what, HostStack(pc, 32));
  text += GuestThreadReport(fault_address, have_fault_address);
  return text + "\n";
}

// The signal's own action from now on (the process ends when the instruction runs again, or at the raise).
void DefaultAction(int signal_number) {
  struct sigaction action{};
  action.sa_handler = SIG_DFL;
  sigemptyset(&action.sa_mask);
  sigaction(signal_number, &action, nullptr);
}

const char* SignalName(int signal_number) {
  switch (signal_number) {
    case SIGSEGV: return "SIGSEGV";
    case SIGILL: return "SIGILL";
    case SIGBUS: return "SIGBUS";
    case SIGFPE: return "SIGFPE";
    case SIGABRT: return "SIGABRT";
    default: return "signal";
  }
}

// A fault none of the SDK's handlers took (the last in its list).
bool OnException(rex::arch::Exception* ex, void*) {
  const bool access = ex->code() == rex::arch::Exception::Code::kAccessViolation;
  if (!g_reported.exchange(true)) {
    std::string what = fmt::format("unhandled {} at {}", access ? "access violation" : "illegal instruction",
                                   ModuleAndOffset(ex->pc()));
    if (access) {
      const auto op = ex->access_violation_operation();
      what += fmt::format(" ({} of {:016X})",
                          op == rex::arch::Exception::AccessViolationOperation::kWrite  ? "write"
                          : op == rex::arch::Exception::AccessViolationOperation::kRead ? "read"
                                                                                         : "?",
                          ex->fault_address());
    }
    WriteReport(Report(what.c_str(), ex->pc(), ex->fault_address(), access));
  }
  DefaultAction(access ? SIGSEGV : SIGILL);
  return false;
}

// Signals reaching FM4ever directly: SIGBUS and SIGFPE always, SIGSEGV / SIGILL before the SDK's handler is in.
void OnSignal(int signal_number, siginfo_t* info, void* context) {
  if (!g_reported.exchange(true)) {
    const auto* uc = static_cast<const ucontext_t*>(context);
    const uint64_t pc = uc ? uint64_t(uc->uc_mcontext.gregs[REG_RIP]) : 0;
    const uint64_t address = info ? reinterpret_cast<uint64_t>(info->si_addr) : 0;
    const std::string what = fmt::format("{} at {} (address {:016X})", SignalName(signal_number),
                                         ModuleAndOffset(pc), address);
    WriteReport(Report(what.c_str(), pc, address, signal_number == SIGSEGV || signal_number == SIGBUS));
  }
  DefaultAction(signal_number);
}

void ReportHere(const char* what) {
  if (g_reported.exchange(true)) return;
  WriteReport(Report(what, 0, 0, false));
}

void OnAbort(int) { ReportHere("abort()"); }

void OnTerminate() {
  ReportHere("std::terminate");
  std::abort();
}

// UTF-8 of a message (wchar_t is UTF-32 on Linux).
std::string Utf8(const std::wstring& wide) {
  std::string out;
  for (wchar_t c : wide) {
    const uint32_t cp = uint32_t(c);
    if (cp < 0x80) {
      out += char(cp);
    } else if (cp < 0x800) {
      out += char(0xC0 | (cp >> 6));
      out += char(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      out += char(0xE0 | (cp >> 12));
      out += char(0x80 | ((cp >> 6) & 0x3F));
      out += char(0x80 | (cp & 0x3F));
    } else {
      out += char(0xF0 | (cp >> 18));
      out += char(0x80 | ((cp >> 12) & 0x3F));
      out += char(0x80 | ((cp >> 6) & 0x3F));
      out += char(0x80 | (cp & 0x3F));
    }
  }
  return out;
}

#endif  // _WIN32 / __linux__

}  // namespace

void Install() {
#if defined(__linux__)
#if FM4EVER_DEV_TOOLS
  const std::filesystem::path dir = fm4::install_paths::LogsDir(REXCVAR_GET(log_file));
  g_report_stem = fm4::PathText(dir / "fm4-crash-");
  PruneReports(dir);
#endif
  // glibc loads its unwinder at the first backtrace: here, not inside a crash.
  void* warm[2];
  backtrace(warm, 2);
  struct sigaction action{};
  action.sa_sigaction = OnSignal;
  action.sa_flags = SA_SIGINFO;
  sigemptyset(&action.sa_mask);
  for (int s : {SIGSEGV, SIGILL, SIGBUS, SIGFPE}) sigaction(s, &action, nullptr);
  std::signal(SIGABRT, OnAbort);
  std::set_terminate(OnTerminate);
#if FM4EVER_DEV_TOOLS
  REXLOG_INFO("[fm4] crash reports go to {}", fm4::PathText(dir));
#endif
#endif
#if defined(_WIN32)
#if FM4EVER_DEV_TOOLS
  const std::filesystem::path dir = fm4::install_paths::LogsDir(REXCVAR_GET(log_file));
  g_report_stem = (dir / "fm4-crash-").wstring();
  PruneReports(dir);
#endif
  SetUnhandledExceptionFilter(OnUnhandledException);
  std::signal(SIGABRT, OnAbort);
  std::set_terminate(OnTerminate);
#if FM4EVER_DEV_TOOLS
  REXLOG_INFO("[fm4] crash reports go to {}", fm4::PathText(dir));
#endif
#endif
}

void Fatal(const char* what, const std::string& details, const std::wstring& message,
           unsigned exit_code, bool quiet) {
#if defined(_WIN32)
  if (!g_reported.exchange(true)) {
    CONTEXT context{};
    RtlCaptureContext(&context);
    WriteReport(Report(what, context, 0, false) + "  " + details + "\n", nullptr);
  }
  if (!quiet) {
    MessageBoxW(nullptr, message.c_str(), L"Forza Motorsport 4",
                MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
  }
  TerminateProcess(GetCurrentProcess(), exit_code);
#elif defined(__linux__)
  if (!g_reported.exchange(true)) WriteReport(Report(what, 0, 0, false) + "  " + details + "\n");
  if (!quiet) {
    // An SDL message box: Game Mode on the Steam Deck has no terminal to read.
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Forza Motorsport 4", Utf8(message).c_str(), nullptr);
  }
  _exit(int(exit_code));
#endif
  std::abort();
}

void InstallAfterRuntime() {
#if defined(__linux__)
  // After the SDK's own handlers (its memory's MMIO handler installs its own at the runtime's setup): only what they
  // leave reaches OnException.
  rex::arch::ExceptionHandler::Install(OnException, nullptr);
#endif
}

}  // namespace fm4::crash_handler
