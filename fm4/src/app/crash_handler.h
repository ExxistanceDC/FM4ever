// Host crash reporting. ReXGlue installs no handler of its own, so a fault in recompiled code ends
// the process without a trace. On an unhandled exception (Linux: a fault signal the SDK's handlers do
// not take), abort() or std::terminate this writes a report (FM4ever's and the SDK's versions,
// exception, host stack as module+RVA, the faulting guest thread's registers and call stack) to the
// log; the development build (FM4EVER_DEV_TOOLS) also to fm4-crash-<time>.txt next to the
// log file (on Windows with a minidump), the newest 10 kept. Host RVAs in FM4ever.exe resolve to
// recompiled functions (sub_XXXXXXXX) with llvm-symbolizer and the build's PDB.
#pragma once

#include <string>

namespace fm4::crash_handler {

// Installs the process-wide handlers; call once, after the config (log_file) is loaded.
void Install();

// Once the runtime is set up (Linux: after the SDK's own fault handlers, so only the faults they leave
// are reported; nothing on Windows, whose filter sees only unhandled exceptions anyway).
void InstallAfterRuntime();

// An error the game cannot continue from: writes the report (`what`, `details`, the host and guest
// stacks) as a crash does, shows `message` to the player unless `quiet`, and ends the
// process with `exit_code`.
[[noreturn]] void Fatal(const char* what, const std::string& details, const std::wstring& message,
                        unsigned exit_code, bool quiet = false);

}  // namespace fm4::crash_handler
