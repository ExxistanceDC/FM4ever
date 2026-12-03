// FM4ever Setup: fm4setup/process.h.
#include "fm4setup/process.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>

#include "fm4setup/install_layout.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace fs = std::filesystem;

namespace fm4setup {

std::string QuoteCommand(const std::vector<std::string>& args) {
  std::string out;
  for (const std::string& a : args) {
    if (!out.empty()) out += ' ';
    if (!a.empty() && a.find_first_of(" \t\"") == std::string::npos) {
      out += a;
      continue;
    }
    // MSVC's command-line rules (CommandLineToArgvW): backslashes double only before a quote.
    out += '"';
    size_t slashes = 0;
    for (char c : a) {
      if (c == '\\') {
        ++slashes;
        continue;
      }
      if (c == '"') out.append(slashes * 2 + 1, '\\');
      else out.append(slashes, '\\');
      slashes = 0;
      out += c;
    }
    out.append(slashes * 2, '\\');
    out += '"';
  }
  return out;
}

Process::Process(Process&& other) noexcept { *this = std::move(other); }

Process& Process::operator=(Process&& other) noexcept {
  if (this != &other) {
    Kill();
    Reset();
#if defined(_WIN32)
    handle_ = other.handle_;
    other.handle_ = nullptr;
#else
    pid_ = other.pid_;
    other.pid_ = 0;
#endif
    exited_ = other.exited_;
    code_ = other.code_;
  }
  return *this;
}

Process::~Process() {
  Kill();
  Reset();
}

#if defined(_WIN32)

namespace {

std::wstring Wide(const std::string& s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring w(size_t(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
  return w;
}

std::string Narrow(const std::wstring& w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(size_t(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

std::string LastError() {
  const DWORD e = GetLastError();
  wchar_t* buf = nullptr;
  FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                 nullptr, e, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
  std::string msg = buf ? Narrow(buf) : std::string();
  if (buf) LocalFree(buf);
  while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r' || msg.back() == ' ')) msg.pop_back();
  return msg + " (" + std::to_string(e) + ")";
}

}  // namespace

bool Process::Start(const std::vector<std::string>& args, const fs::path& cwd, const fs::path& log,
                    const std::vector<std::pair<std::string, std::string>>& env_add, std::string* error,
                    const std::string& program) {
  Kill();
  Reset();
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE out = CreateFileW(log.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, &sa,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (out == INVALID_HANDLE_VALUE) {
    if (error) *error = "can't write " + PathToUtf8(log) + ": " + LastError();
    return false;
  }
  HANDLE in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
  // Only these two handles are inherited (several tools start at once).
  HANDLE inherit[2] = {out, in};
  SIZE_T attr_size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
  std::vector<char> attr_buf(attr_size);
  auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
  InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size);
  UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit,
                            in == INVALID_HANDLE_VALUE ? sizeof(HANDLE) : sizeof(inherit), nullptr, nullptr);
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof(si);
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  si.StartupInfo.hStdOutput = out;
  si.StartupInfo.hStdError = out;
  si.StartupInfo.hStdInput = in == INVALID_HANDLE_VALUE ? nullptr : in;
  si.lpAttributeList = attrs;

  // The environment: the parent's, with the additions.
  std::wstring env_block;
  if (!env_add.empty()) {
    std::map<std::wstring, std::wstring, bool (*)(const std::wstring&, const std::wstring&)> vars(
        [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    if (wchar_t* block = GetEnvironmentStringsW()) {
      for (const wchar_t* p = block; *p; p += wcslen(p) + 1) {
        std::wstring kv = p;
        const size_t eq = kv.find(L'=', 1);
        if (eq != std::wstring::npos) vars[kv.substr(0, eq)] = kv.substr(eq + 1);
      }
      FreeEnvironmentStringsW(block);
    }
    for (const auto& [k, v] : env_add) {
      if (k == "PATH+") {
        std::wstring& path = vars[L"PATH"];
        path = Wide(v) + (path.empty() ? L"" : L";" + path);
      } else {
        vars[Wide(k)] = Wide(v);
      }
    }
    for (const auto& [k, v] : vars) env_block += k + L"=" + v + L'\0';
    env_block += L'\0';
  }
  std::wstring cmd = Wide(QuoteCommand(args));
  PROCESS_INFORMATION pi{};
  const std::string exe = program.empty() ? args[0] : program;
  const BOOL ok = CreateProcessW(Wide(exe).c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                 CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                                 env_block.empty() ? nullptr : env_block.data(),
                                 cwd.empty() ? nullptr : cwd.wstring().c_str(), &si.StartupInfo, &pi);
  const std::string why = ok ? std::string() : LastError();
  DeleteProcThreadAttributeList(attrs);
  CloseHandle(out);
  if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
  if (!ok) {
    if (error) *error = "can't start " + exe + ": " + why;
    return false;
  }
  CloseHandle(pi.hThread);
  handle_ = pi.hProcess;
  return true;
}

bool Process::Poll(int* exit_code) {
  if (exited_) {
    if (exit_code) *exit_code = code_;
    return true;
  }
  if (!handle_) return true;
  if (WaitForSingleObject(handle_, 0) != WAIT_OBJECT_0) return false;
  DWORD code = 0;
  GetExitCodeProcess(handle_, &code);
  code_ = int(code);
  exited_ = true;
  if (exit_code) *exit_code = code_;
  return true;
}

int Process::Wait() {
  if (handle_ && !exited_) WaitForSingleObject(handle_, INFINITE);
  int code = -1;
  Poll(&code);
  return code;
}

void Process::Kill() {
  if (handle_ && !exited_) {
    TerminateProcess(handle_, 1);
    WaitForSingleObject(handle_, 10000);
    Poll(nullptr);
  }
}

bool Process::Running() const { return handle_ && !exited_; }

void Process::Reset() {
  if (handle_) CloseHandle(handle_);
  handle_ = nullptr;
  exited_ = false;
  code_ = -1;
}

#else  // POSIX

bool Process::Start(const std::vector<std::string>& args, const fs::path& cwd, const fs::path& log,
                    const std::vector<std::pair<std::string, std::string>>& env_add, std::string* error,
                    const std::string& program) {
  Kill();
  Reset();
  std::map<std::string, std::string> vars;
  for (char** e = environ; e && *e; ++e) {
    const char* eq = std::strchr(*e, '=');
    if (eq) vars[std::string(*e, size_t(eq - *e))] = eq + 1;
  }
  for (const auto& [k, v] : env_add) {
    if (k.size() > 1 && k.back() == '+') {
      // "NAME+": prepended to that list (PATH, LD_LIBRARY_PATH).
      std::string& path = vars[k.substr(0, k.size() - 1)];
      path = v + (path.empty() ? "" : ":" + path);
    } else {
      vars[k] = v;
    }
  }
  std::vector<std::string> env_strings;
  for (const auto& [k, v] : vars) env_strings.push_back(k + "=" + v);
  std::vector<char*> envp, argv;
  for (std::string& s : env_strings) envp.push_back(s.data());
  envp.push_back(nullptr);
  std::vector<std::string> args_copy = args;
  for (std::string& a : args_copy) argv.push_back(a.data());
  argv.push_back(nullptr);
  const int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) {
    if (error) *error = "can't write " + log.string();
    return false;
  }
  const std::string dir = cwd.string();
  const pid_t pid = fork();
  if (pid == 0) {
    const int nul = open("/dev/null", O_RDONLY);
    if (nul >= 0) dup2(nul, 0);
    dup2(fd, 1);
    dup2(fd, 2);
    if (!dir.empty() && chdir(dir.c_str()) != 0) _exit(127);
    execve(program.empty() ? argv[0] : program.c_str(), argv.data(), envp.data());
    _exit(127);
  }
  close(fd);
  if (pid < 0) {
    if (error) *error = "can't start " + args[0];
    return false;
  }
  pid_ = pid;
  return true;
}

bool Process::Poll(int* exit_code) {
  if (exited_ || !pid_) {
    if (exit_code) *exit_code = code_;
    return true;
  }
  int status = 0;
  const pid_t r = waitpid(pid_, &status, WNOHANG);
  if (r == 0) return false;
  exited_ = true;
  code_ = r < 0 ? -1 : WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
  if (exit_code) *exit_code = code_;
  return true;
}

int Process::Wait() {
  if (pid_ && !exited_) {
    int status = 0;
    if (waitpid(pid_, &status, 0) == pid_) {
      exited_ = true;
      code_ = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    }
  }
  return code_;
}

void Process::Kill() {
  if (pid_ && !exited_) {
    kill(pid_, SIGKILL);
    Wait();
  }
}

bool Process::Running() const { return pid_ && !exited_; }

void Process::Reset() {
  pid_ = 0;
  exited_ = false;
  code_ = -1;
}

#endif

bool ProcessRunningFrom(const fs::path& exe, bool exclude_self) {
#if defined(_WIN32)
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return false;
  const std::wstring name = exe.filename().wstring();
  const DWORD self = GetCurrentProcessId();
  bool running = false;
  PROCESSENTRY32W e = {};
  e.dwSize = sizeof(e);
  for (BOOL ok = Process32FirstW(snap, &e); ok && !running; ok = Process32NextW(snap, &e)) {
    if (_wcsicmp(e.szExeFile, name.c_str()) != 0) continue;
    if (exclude_self && e.th32ProcessID == self) continue;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID);
    if (!proc) {
      running = true;  // can't tell where it runs from: assume it is this one
      continue;
    }
    wchar_t image[MAX_PATH * 2];
    DWORD size = DWORD(sizeof(image) / sizeof(image[0]));
    std::error_code ec;
    if (!QueryFullProcessImageNameW(proc, 0, image, &size) || fs::equivalent(fs::path(image), exe, ec)) {
      running = true;
    }
    CloseHandle(proc);
  }
  CloseHandle(snap);
  return running;
#else
  // /proc/<pid>/exe names each process's program; one of another user can't be read, and then its name
  // (/proc/<pid>/comm, at most 15 characters) decides, as Windows does when it can't tell.
  const std::string name = exe.filename().string();
  const pid_t self = getpid();
  bool running = false;
  DIR* proc = opendir("/proc");
  if (!proc) return false;
  while (dirent* d = readdir(proc)) {
    char* end = nullptr;
    const long pid = std::strtol(d->d_name, &end, 10);
    if (pid <= 0 || !end || *end) continue;
    if (exclude_self && pid == self) continue;
    const std::string base = std::string("/proc/") + d->d_name;
    char target[4096];
    const ssize_t n = readlink((base + "/exe").c_str(), target, sizeof(target) - 1);
    if (n > 0) {
      std::string path(target, size_t(n));
      // A program replaced while it runs reads "<path> (deleted)": still this install's.
      if (path.size() > 10 && path.ends_with(" (deleted)")) path.resize(path.size() - 10);
      std::error_code ec;
      if (path == exe.string() || fs::equivalent(fs::path(path), exe, ec)) {
        running = true;
        break;
      }
      continue;
    }
    std::string comm;
    const int fd = open((base + "/comm").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) continue;
    char buf[64];
    const ssize_t got = read(fd, buf, sizeof(buf));
    close(fd);
    if (got > 0) comm.assign(buf, size_t(got));
    while (!comm.empty() && (comm.back() == '\n' || comm.back() == '\0')) comm.pop_back();
    if (!comm.empty() && comm == name.substr(0, 15)) {
      running = true;
      break;
    }
  }
  closedir(proc);
  return running;
#endif
}

bool AnyProcessNamed(const std::string& name) {
#if defined(_WIN32)
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return false;
  const std::wstring wide = Wide(name);
  bool running = false;
  PROCESSENTRY32W e = {};
  e.dwSize = sizeof(e);
  for (BOOL ok = Process32FirstW(snap, &e); ok && !running; ok = Process32NextW(snap, &e)) {
    running = _wcsicmp(e.szExeFile, wide.c_str()) == 0;
  }
  CloseHandle(snap);
  return running;
#else
  DIR* proc = opendir("/proc");
  if (!proc) return false;
  bool running = false;
  while (dirent* d = readdir(proc)) {
    char* end = nullptr;
    const long pid = std::strtol(d->d_name, &end, 10);
    if (pid <= 0 || !end || *end) continue;
    const std::string base = std::string("/proc/") + d->d_name;
    char target[4096];
    const ssize_t n = readlink((base + "/exe").c_str(), target, sizeof(target) - 1);
    if (n > 0) {
      std::string path(target, size_t(n));
      if (path.size() > 10 && path.ends_with(" (deleted)")) path.resize(path.size() - 10);
      if (fs::path(path).filename().string() == name) {
        running = true;
        break;
      }
      continue;
    }
    const int fd = open((base + "/comm").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) continue;
    char buf[64];
    const ssize_t got = read(fd, buf, sizeof(buf));
    close(fd);
    std::string comm = got > 0 ? std::string(buf, size_t(got)) : std::string();
    while (!comm.empty() && (comm.back() == '\n' || comm.back() == '\0')) comm.pop_back();
    if (!comm.empty() && comm == name.substr(0, 15)) {
      running = true;
      break;
    }
  }
  closedir(proc);
  return running;
#endif
}

std::string ExecInPlace(const std::vector<std::string>& args) {
  if (args.empty()) return "nothing to run";
#if defined(_WIN32)
  return "Windows has no exec in place";
#else
  std::vector<char*> argv;
  std::vector<std::string> copy = args;
  for (std::string& a : copy) argv.push_back(a.data());
  argv.push_back(nullptr);
  std::fflush(stdout);
  std::fflush(stderr);
  execv(argv[0], argv.data());
  return "couldn't run " + args[0] + ": " + std::strerror(errno);
#endif
}

bool SpawnDetached(const std::vector<std::string>& args, const fs::path& cwd, std::string* why) {
  if (args.empty()) {
    if (why) *why = "nothing to run";
    return false;
  }
#if defined(_WIN32)
  (void)cwd;
  if (why) *why = "not on Windows";
  return false;
#else
  std::vector<std::string> copy = args;
  std::vector<char*> argv;
  for (std::string& a : copy) argv.push_back(a.data());
  argv.push_back(nullptr);
  const std::string dir = cwd.string();
  std::fflush(stdout);
  std::fflush(stderr);
  // The first child starts a session and the program, and exits at once: the program is nobody's child here, so it
  // outlives this process and leaves no zombie. A pipe tells whether the exec happened (close-on-exec: it closes on
  // success, carries errno otherwise).
  int pipe_fds[2];
  if (pipe(pipe_fds) != 0) {
    if (why) *why = std::string("pipe: ") + std::strerror(errno);
    return false;
  }
  fcntl(pipe_fds[1], F_SETFD, FD_CLOEXEC);
  const pid_t first = fork();
  if (first < 0) {
    if (why) *why = std::string("fork: ") + std::strerror(errno);
    close(pipe_fds[0]);
    close(pipe_fds[1]);
    return false;
  }
  if (first == 0) {
    close(pipe_fds[0]);
    setsid();
    const pid_t second = fork();
    if (second == 0) {
      if (!dir.empty() && chdir(dir.c_str()) != 0) {
        const int e = errno;
        (void)!write(pipe_fds[1], &e, sizeof(e));
        _exit(127);
      }
      execv(argv[0], argv.data());
      const int e = errno;
      (void)!write(pipe_fds[1], &e, sizeof(e));
      _exit(127);
    }
    if (second < 0) {
      const int e = errno;
      (void)!write(pipe_fds[1], &e, sizeof(e));
    }
    _exit(0);
  }
  close(pipe_fds[1]);
  int status = 0;
  waitpid(first, &status, 0);
  int e = 0;
  const ssize_t got = read(pipe_fds[0], &e, sizeof(e));
  close(pipe_fds[0]);
  if (got == sizeof(e)) {
    if (why) *why = "couldn't run " + args[0] + ": " + std::strerror(e);
    return false;
  }
  return true;
#endif
}

}  // namespace fm4setup
