// FM4ever Setup: running a tool and waiting for it without blocking, for the game-code build
// (the code generator, the compiler and the linker, several at a time). Output goes to a log file,
// never through a pipe, so a chatty tool can't stall. Windows (CreateProcessW) and POSIX
// (posix_spawn) behind one interface; no SDL here, so the command-line builder uses it too.
#pragma once

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace fm4setup {

class Process {
 public:
  Process() = default;
  Process(Process&& other) noexcept;
  Process& operator=(Process&& other) noexcept;
  Process(const Process&) = delete;
  Process& operator=(const Process&) = delete;
  ~Process();  // kills a process still running

  // args[0] is the program (a full path). The child's stdout and stderr go to `log` (created or
  // truncated); `env_add` entries are added to (or replace in) the parent's environment, and a
  // "PATH+" key prepends its value to PATH (POSIX: any "NAME+", e.g. "LD_LIBRARY_PATH+"). False + error when it
  // could not start.
  // program: the file to run when args[0] is only the name the tool sees as its own (empty: args[0]).
  bool Start(const std::vector<std::string>& args, const std::filesystem::path& cwd,
             const std::filesystem::path& log,
             const std::vector<std::pair<std::string, std::string>>& env_add, std::string* error,
             const std::string& program = {});
  // Non-blocking: true once it has exited (exit_code filled).
  bool Poll(int* exit_code);
  // Blocks until it exits.
  int Wait();
  void Kill();
  bool Running() const;

 private:
  void Reset();
#if defined(_WIN32)
  void* handle_ = nullptr;
#else
  int pid_ = 0;
#endif
  bool exited_ = false;
  int code_ = -1;
};

// The command line as the shell would show it (for logs and error details).
std::string QuoteCommand(const std::vector<std::string>& args);

// Whether a process is running from exactly this file (a copy elsewhere doesn't count). One whose path can't be
// read counts as this file's. exclude_self: not this process. Windows: the process list; Linux: /proc.
bool ProcessRunningFrom(const std::filesystem::path& exe, bool exclude_self = false);

// Whether any process of this program name runs, from any folder (Windows: case-insensitive, with .exe; Linux:
// the file name of /proc/<pid>/exe, or its 15-character name where that can't be read).
bool AnyProcessNamed(const std::string& name);

// POSIX: runs args[0] (a full path) with args in this process's place, its environment and open
// descriptors as they are (those made close-on-exec close). stdout and stderr are flushed first. Returns only when it
// couldn't, with why. Windows has no such thing: returns at once, why says so.
std::string ExecInPlace(const std::vector<std::string>& args);

// POSIX: starts args[0] in a session of its own that outlives this process (a double fork, as SDL's background
// processes), nothing waited for. False + why when it couldn't. Windows: false.
bool SpawnDetached(const std::vector<std::string>& args, const std::filesystem::path& cwd, std::string* why);

}  // namespace fm4setup
