// FM4ever Setup: fm4setup/gamebuild.h.
#include "fm4setup/gamebuild.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string_view>
#include <thread>
#include <unordered_map>

#include "fm4jobs.h"
#include "fm4setup/install_layout.h"
#include "fm4setup/jobs.h"
#include "fm4setup/json.h"
#include "fm4setup/process.h"
#include "fm4setup/sha1.h"
#include "fm4setup/sha256.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace fm4setup {

namespace {

#if defined(_WIN32)
constexpr const char* kExe = ".exe";
#else
constexpr const char* kExe = "";
#endif
constexpr const char* kTarget = "--target=x86_64-pc-windows-msvc";
constexpr const char* kLinuxTarget = "--target=x86_64-pc-linux-gnu";

// An object's file name for the target.
std::string ObjectExt(GameBuildTarget target) { return target == GameBuildTarget::kLinux ? ".o" : ".obj"; }

// UTF-8 with forward slashes: what the tools get, and what the prefix maps match.
std::string U8(const fs::path& p) {
  const std::u8string s = p.generic_u8string();
  return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

std::string ReadText(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::string Sha1Hex(const std::string& text) {
  return ToHex(Sha1::Of(text.data(), text.size()));
}

std::string FileSha1(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return "missing";
  Sha1 sha;
  std::vector<char> buf(1 << 20);
  while (in) {
    in.read(buf.data(), std::streamsize(buf.size()));
    if (in.gcount() > 0) sha.Update(buf.data(), size_t(in.gcount()));
  }
  return ToHex(sha.Final());
}

// The sources the code generator listed: ${CMAKE_CURRENT_LIST_DIR}/<file>.cpp lines.
std::vector<std::string> ReadSourcesCmake(const fs::path& file) {
  std::vector<std::string> out;
  std::istringstream in(ReadText(file));
  std::string line;
  const std::string key = "${CMAKE_CURRENT_LIST_DIR}/";
  while (std::getline(in, line)) {
    const size_t at = line.find(key);
    if (at == std::string::npos) continue;
    std::string name = line.substr(at + key.size());
    while (!name.empty() && (name.back() == '\r' || name.back() == ' ' || name.back() == ')')) name.pop_back();
    if (name.size() > 4 && name.ends_with(".cpp")) out.push_back(name);
  }
  return out;
}

// A Makefile dependency list as clang -MD writes it: the inputs after "<object>: ".
std::vector<std::string> ReadDepfile(const fs::path& file) {
  std::string text = ReadText(file);
  std::vector<std::string> deps;
  if (text.empty()) return deps;
  size_t start = text.find(": ");
  if (start == std::string::npos) return deps;
  std::string cur;
  for (size_t i = start + 2; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '\\' && i + 1 < text.size()) {
      const char n = text[i + 1];
      if (n == '\n' || n == '\r') {
        ++i;
        if (n == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
        if (!cur.empty()) deps.push_back(cur), cur.clear();
        continue;
      }
      if (n == ' ' || n == '#') {
        cur += n;
        ++i;
        continue;
      }
      cur += c;
      continue;
    }
    if (c == '$' && i + 1 < text.size() && text[i + 1] == '$') {
      cur += '$';
      ++i;
      continue;
    }
    if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
      if (!cur.empty()) deps.push_back(cur), cur.clear();
      continue;
    }
    cur += c;
  }
  if (!cur.empty()) deps.push_back(cur);
  return deps;
}

struct StateEntry {
  std::string args;  // the command's hash
  std::string deps;  // the digest of its inputs
};

std::map<std::string, StateEntry> LoadState(const fs::path& file) {
  std::map<std::string, StateEntry> st;
  std::istringstream in(ReadText(file));
  std::string line;
  while (std::getline(in, line)) {
    const size_t a = line.find('\t');
    const size_t b = a == std::string::npos ? a : line.find('\t', a + 1);
    if (b == std::string::npos) continue;
    st[line.substr(0, a)] = {line.substr(a + 1, b - a - 1), line.substr(b + 1)};
  }
  return st;
}

void SaveState(const fs::path& file, const std::map<std::string, StateEntry>& st) {
  fs::path tmp = file;
  tmp += ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    for (const auto& [k, v] : st) out << k << '\t' << v.args << '\t' << v.deps << '\n';
  }
  std::error_code ec;
  fs::rename(tmp, file, ec);
}

class HashCache {
 public:
  const std::string& Of(const std::string& path) {
    auto it = cache_.find(path);
    if (it != cache_.end()) return it->second;
    const fs::path p = fs::path(std::u8string(reinterpret_cast<const char8_t*>(path.data()), path.size()));
    return cache_[path] = FileSha1(p);
  }

 private:
  std::unordered_map<std::string, std::string> cache_;
};

// An object's dependency list (the plans' -MF): its name with ".d" for the extension - x.obj (Windows) or x.o (Linux).
// (Cutting four characters fitted .obj only: on Linux it named a file that is never there, so no object counted as
// up to date and every build compiled everything again.)
std::string DepfileOf(const std::string& object) {
  const size_t dot = object.find_last_of('.');
  const size_t slash = object.find_last_of('/');
  return (dot == std::string::npos || (slash != std::string::npos && dot < slash) ? object : object.substr(0, dot)) + ".d";
}

std::string DepsDigest(const std::vector<std::string>& deps, HashCache& hashes) {
  std::string all;
  for (const std::string& d : deps) all += d + '\0' + hashes.Of(d) + '\n';
  return Sha1Hex(all);
}

std::string JoinArgs(const std::vector<std::string>& args) {
  std::string all;
  for (const std::string& a : args) all += a + '\n';
  return Sha1Hex(all);
}

std::string LogTail(const fs::path& log, size_t max_lines) {
  std::istringstream in(ReadText(log));
  std::vector<std::string> lines;
  std::string line;
  while (std::getline(in, line)) lines.push_back(line);
  std::string out;
  for (size_t i = 0; i < lines.size() && i < max_lines; ++i) out += lines[i] + "\n";
  if (lines.size() > max_lines) out += "(" + std::to_string(lines.size() - max_lines) + " more lines)\n";
  return out;
}

// The Linux plan: the same freestanding code as ELF shared objects, as the SDK builds a
// recompiled module on Linux (rexglue_apply_target_settings: -mcmodel=large, linked --no-relax), position
// independent. The main module exports only what FM4ever calls (fm4_game.map, from hook_slots.py --elf), so the
// game code's own calls bind inside it; the facades build with hidden symbols and export their two entry points.
// The C library names the compiler calls (memset, fma, ...) stay undefined and bind to the C library FM4ever has
// loaded. Reproducible: no build id, relative objects, the prefix maps; argv[0] is "ld.lld" (lld picks its ELF
// linker by that name), whatever the program's own file is called.
GameBuildPlan PlanLinuxGameBuild(const GameBuildInputs& in) {
  GameBuildPlan plan;
  plan.runtime_lib = in.runtime_lib;
  if (in.version_script.empty()) {
    plan.error = "no version script for the main module (fm4_game.map)";
    return plan;
  }
  const std::string gen = U8(in.generated), sdk = U8(in.sdk_include), clang_inc = U8(in.clang_include);
  const std::string slots_dir = U8(in.slots.parent_path());
  const std::string runtime_name = U8(in.runtime_lib.filename());
  for (const GameModule& m : kGameModules) {
    const fs::path dir = in.generated / m.dir;
    std::vector<std::string> names = ReadSourcesCmake(dir / "sources.cmake");
    if (names.empty()) {
      plan.error = "no generated code for " + std::string(m.dir) + " (" + U8(dir / "sources.cmake") + ")";
      return plan;
    }
    std::vector<fs::path> sources;
    for (const std::string& n : names) sources.push_back(dir / n);
    if (m.slots) sources.push_back(in.slots);
    LinkStep link;
    link.dll = GameModuleFile(m, GameBuildTarget::kLinux);
    for (const fs::path& src : sources) {
      CompileStep c;
      c.module = m.dir;
      c.source = src;
      c.object = std::string(m.dir) + "/" + U8(src.stem()) + ".o";
      std::error_code ec;
      c.size = fs::file_size(src, ec);
      c.args = {U8(in.clang), kLinuxTarget, "-std=gnu++23", "-O3", "-DNDEBUG"};
      if (in.level == CpuLevel::kV3) {
        c.args.push_back("-march=x86-64-v3");
      } else {
        c.args.insert(c.args.end(), {"-march=x86-64-v2", "-msse4.1"});
      }
      c.args.insert(c.args.end(), {"-ffreestanding", "-fno-exceptions", "-fno-rtti", "-fasynchronous-unwind-tables",
                                   "-fno-math-errno", "-ffp-contract=off", "-fPIC"});
      if (!in.linux_small_code_model) c.args.push_back("-mcmodel=large");
      // The facades export only their entry points (REX_MODULE_EXPORT); the main module's exports are the
      // version script's, which can't export a hidden symbol.
      if (!m.slots) c.args.push_back("-fvisibility=hidden");
      c.args.insert(c.args.end(), {"-nostdinc", "-isystem", clang_inc, "-I" + sdk, "-I" + U8(dir),
                                   "-gline-tables-only", "-fdebug-compilation-dir=.", "-MD", "-MF",
                                   std::string(m.dir) + "/" + U8(src.stem()) + ".d", "-c", U8(src), "-o", c.object});
      std::vector<std::pair<std::string, std::string>> maps = {
          {gen, "gen"}, {sdk, "sdk"}, {clang_inc, "clang"}, {slots_dir, "slots"}};
#if defined(_WIN32)
      // The cross build on Windows (the dev build's hashes for the Linux kit): Clang there joins a header search
      // folder and the header's own path with a backslash ("sdk\rex/ppc" in the line tables), where Linux writes
      // "sdk/rex/ppc". The folder with a backslash after it maps to its name with a slash, so both write the same.
      // (No argument reaches the objects, so the extra maps change nothing else.)
      for (size_t i = 0, n = maps.size(); i < n; ++i) maps.push_back({maps[i].first + "\\", maps[i].second + "/"});
#endif
      std::stable_sort(maps.begin(), maps.end(),
                       [](const auto& a, const auto& b) { return a.first.size() < b.first.size(); });
      auto at = std::find(c.args.begin(), c.args.end(), "-MD");
      for (const auto& [from, to] : maps) at = c.args.insert(at, "-ffile-prefix-map=" + from + "=" + to) + 1;
      link.compiles.push_back(plan.compiles.size());
      plan.compiles.push_back(std::move(c));
    }
    link.program = U8(in.lld);
    link.args = {"ld.lld", "-shared", "-m", "elf_x86_64"};
    if (!in.linux_small_code_model) link.args.push_back("--no-relax");
    link.args.insert(link.args.end(), {"--eh-frame-hdr", "--hash-style=gnu", "--build-id=none", "-z", "noexecstack",
                                       "-z", "relro", "-soname", link.dll, "-rpath", "$ORIGIN", "-o", link.dll});
    // The main module's version script sits beside the objects too (a relative input).
    if (m.slots) link.args.push_back("--version-script=fm4_game.map");
    for (size_t i : link.compiles) link.args.push_back(plan.compiles[i].object);
    link.args.push_back(runtime_name);
    plan.links.push_back(std::move(link));
  }
  return plan;
}

}  // namespace

std::string GameModuleFile(const GameModule& m, GameBuildTarget target) {
  return fs::path(m.dll).stem().string() + (target == GameBuildTarget::kLinux ? ".so" : ".dll");
}

GameBuildPlan PlanGameBuild(const GameBuildInputs& in) {
  if (in.target == GameBuildTarget::kLinux) {
    GameBuildPlan plan = PlanLinuxGameBuild(in);
    plan.version_script = in.version_script;
    return plan;
  }
  GameBuildPlan plan;
  plan.runtime_lib = in.runtime_lib;
  const std::string gen = U8(in.generated), sdk = U8(in.sdk_include), clang_inc = U8(in.clang_include);
  const std::string slots_dir = U8(in.slots.parent_path());
  for (const GameModule& m : kGameModules) {
    const fs::path dir = in.generated / m.dir;
    std::vector<std::string> names = ReadSourcesCmake(dir / "sources.cmake");
    if (names.empty()) {
      plan.error = "no generated code for " + std::string(m.dir) + " (" + U8(dir / "sources.cmake") + ")";
      return plan;
    }
    std::vector<fs::path> sources;
    for (const std::string& n : names) sources.push_back(dir / n);
    if (m.slots) sources.push_back(in.slots);
    LinkStep link;
    link.dll = GameModuleFile(m, GameBuildTarget::kWindows);
    for (const fs::path& src : sources) {
      CompileStep c;
      c.module = m.dir;
      c.source = src;
      c.object = std::string(m.dir) + "/" + U8(src.stem()) + ".obj";
      std::error_code ec;
      c.size = fs::file_size(src, ec);
      // One command for every PC of a CPU level: no absolute path reaches the object (prefix maps, a
      // relative object and compilation folder), no timestamp, no command line in the debug info.
      c.args = {U8(in.clang), kTarget, "-std=gnu++23", "-O3", "-DNDEBUG"};
      // The CPU level: x86-64-v3 gives the 360's fused
      // multiply-adds (std::fma) an instruction instead of a call to the runtime and VEX forms to
      // SIMDe; the results are the same bits as the x86-64-v2 build's.
      if (in.level == CpuLevel::kV3) {
        c.args.push_back("-march=x86-64-v3");
      } else {
        c.args.insert(c.args.end(), {"-march=x86-64-v2", "-msse4.1"});
      }
      c.args.insert(c.args.end(), {
                "-ffreestanding",
                "-fno-exceptions",
                "-fno-rtti",
                // Unwind tables (.pdata) for every function: the C runtime's longjmp walks the
                // guest frames, and crash reports and debuggers need them (-ffreestanding drops them).
                "-fasynchronous-unwind-tables",
                "-fno-math-errno",
                // No multiply-add Clang makes up: the 360 rounds a separate fmul and fadd
                // twice, and where the CPU has FMA (x86-64-v3) Clang would otherwise fuse a * b + c
                // written in one expression. The guest's own fused instructions are std::fma.
                "-ffp-contract=off",
                "-nostdinc",
                "-isystem",
                clang_inc,
                "-I" + sdk,
                "-I" + U8(dir),
                "-gline-tables-only",
                "-gcodeview",
                "-mno-incremental-linker-compatible",
                "-gno-codeview-command-line",
                "-fdebug-compilation-dir=.",
                "-MD",
                "-MF",
                std::string(m.dir) + "/" + U8(src.stem()) + ".d",
                "-c",
                U8(src),
                "-o",
                c.object});
      // The prefix maps, the shortest first: Clang applies the last one that matches, so a folder
      // inside another (setup's kit holds the headers and its work folder) gets its own name.
      std::vector<std::pair<std::string, std::string>> maps = {
          {gen, "gen"}, {sdk, "sdk"}, {clang_inc, "clang"}, {slots_dir, "slots"}};
      std::stable_sort(maps.begin(), maps.end(),
                       [](const auto& a, const auto& b) { return a.first.size() < b.first.size(); });
      auto at = std::find(c.args.begin(), c.args.end(), "-MD");
      for (const auto& [from, to] : maps) at = c.args.insert(at, "-ffile-prefix-map=" + from + "=" + to) + 1;
      link.compiles.push_back(plan.compiles.size());
      plan.compiles.push_back(std::move(c));
    }
    const std::string stem = U8(fs::path(link.dll).stem());
    // The linker by its name alone: the debug file records argv[0] (under /pdbsourcepath), so a
    // full path would make the player's DLL differ from the tested build's.
    link.program = U8(in.lld);
    link.args = {U8(in.lld.filename()), "/dll", "/nodefaultlib", "/noentry", "/machine:x64", "/debug", "/opt:ref",
                 "/opt:icf", "/Brepro", "/pdbaltpath:%_PDB%", "/pdbsourcepath:C:\\fm4ever",
                 "/out:" + link.dll, "/pdb:" + stem + ".pdb", "/implib:" + stem + ".lib"};
    // The x86-64-v3 build says so in its header, which FM4ever.exe reads before it calls the game
    // code (an install copied to a PC without v3); the v2 build's header is as it always was.
    if (in.level == CpuLevel::kV3) link.args.push_back("/version:" + std::to_string(kGameDllV3ImageVersion) + ".0");
    for (size_t i : link.compiles) link.args.push_back(plan.compiles[i].object);
    link.args.push_back("rexruntime.lib");
    plan.links.push_back(std::move(link));
  }
  return plan;
}

GameBuildOutcome RunGameBuild(const GameBuildPlan& plan, const fs::path& work, int jobs,
                              const std::atomic<bool>& cancel,
                              const std::function<void(const GameBuildProgress&)>& progress,
                              double prior_bytes_per_second, JobBudget* budget) {
  GameBuildOutcome out;
  std::error_code ec;
  fs::create_directories(work, ec);
  for (const GameModule& m : kGameModules) fs::create_directories(work / m.dir, ec);
  const fs::path state_file = work / "gamebuild.state";
  std::map<std::string, StateEntry> state = LoadState(state_file);
  HashCache hashes;

  // Which objects are up to date.
  std::vector<size_t> todo;
  for (size_t i = 0; i < plan.compiles.size(); ++i) {
    const CompileStep& c = plan.compiles[i];
    const fs::path obj = work / c.object;
    auto it = state.find(c.object);
    bool fresh = fs::exists(obj, ec) && it != state.end() && it->second.args == JoinArgs(c.args);
    if (fresh) {
      const std::vector<std::string> deps = ReadDepfile(work / DepfileOf(c.object));
      fresh = !deps.empty() && DepsDigest(deps, hashes) == it->second.deps;
    }
    if (fresh) ++out.reused;
    else todo.push_back(i);
  }
  std::stable_sort(todo.begin(), todo.end(),
                   [&](size_t a, size_t b) { return plan.compiles[a].size > plan.compiles[b].size; });
  const size_t total = plan.compiles.size();
  size_t done = out.reused;

  struct Running {
    size_t index;
    Process proc;
    std::chrono::steady_clock::time_point started;
  };
  // The bar by source bytes: the finished files, and the running ones at the speed the finished ones took
  // (bytes over compiler-seconds), at most 90 % of each until it finishes.
  using Clock = std::chrono::steady_clock;
  uint64_t total_bytes = 0, done_bytes = 0, timed_bytes = 0;
  double timed_seconds = 0, reported = 0;
  for (size_t i = 0; i < plan.compiles.size(); ++i) total_bytes += plan.compiles[i].size;
  for (size_t i = 0; i < plan.compiles.size(); ++i) {
    if (std::find(todo.begin(), todo.end(), i) == todo.end()) done_bytes += plan.compiles[i].size;
  }
  Clock::time_point last_report = Clock::now();
  auto report = [&](const std::vector<Running>& now_running) {
    if (!progress) return;
    const double rate = timed_seconds > 0 ? double(timed_bytes) / timed_seconds : prior_bytes_per_second;
    double bytes = double(done_bytes);
    for (const Running& r : now_running) {
      const double size = double(plan.compiles[r.index].size);
      const double secs = std::chrono::duration<double>(Clock::now() - r.started).count();
      bytes += std::min(0.9 * size, secs * rate);
    }
    const double f = total_bytes ? bytes / double(total_bytes) : double(done) / double(std::max<size_t>(total, 1));
    reported = std::max(reported, std::min(1.0, f));
    progress({"compiling", done, total, reported});
    last_report = Clock::now();
  };
  report({});
  std::vector<Running> running;
  size_t next = 0;
  bool failed = false;
  jobs = std::max(1, jobs);
  auto remove_partial = [&](size_t i) {
    const std::string& o = plan.compiles[i].object;
    fs::remove(work / o, ec);
    fs::remove(work / DepfileOf(o), ec);
    state.erase(o);
  };
  // A compiler's slot in the shared budget: taken before it starts, given back when it ends.
  auto give_back = [&] {
    if (budget) budget->Release(kCompileJobBytes);
  };
  while ((next < todo.size() && !failed && !cancel) || !running.empty()) {
    while (!failed && !cancel && next < todo.size() && int(running.size()) < jobs) {
      if (budget && !budget->TryAcquire(kCompileJobBytes)) break;  // full: the steps beside the build have it
      const size_t i = todo[next++];
      const CompileStep& c = plan.compiles[i];
      remove_partial(i);
      Running r{i, Process(), Clock::now()};
      std::string err;
      if (!r.proc.Start(c.args, work, work / (c.object + ".log"), {}, &err)) {
        give_back();
        failed = true;
        out.error = "The compiler could not start.";
        out.details = err + "\n" + QuoteCommand(c.args);
        break;
      }
      running.push_back(std::move(r));
    }
    if (cancel || failed) {
      for (Running& r : running) {
        r.proc.Kill();
        remove_partial(r.index);
        give_back();
      }
      running.clear();
      break;
    }
    bool any = false;
    for (size_t k = 0; k < running.size();) {
      int code = 0;
      if (!running[k].proc.Poll(&code)) {
        ++k;
        continue;
      }
      any = true;
      give_back();
      const CompileStep& c = plan.compiles[running[k].index];
      if (code != 0) {
        failed = true;
        out.error = "A part of the game code did not compile.";
        out.details = c.object + " (exit code " + std::to_string(code) + "):\n" +
                      LogTail(work / (c.object + ".log"), 60) + "\n" + QuoteCommand(c.args);
        remove_partial(running[k].index);
      } else {
        const std::vector<std::string> deps =
            ReadDepfile(work / DepfileOf(c.object));
        state[c.object] = {JoinArgs(c.args), DepsDigest(deps, hashes)};
        fs::remove(work / (c.object + ".log"), ec);
        ++out.compiled;
        ++done;
        done_bytes += c.size;
        timed_bytes += c.size;
        timed_seconds += std::chrono::duration<double>(Clock::now() - running[k].started).count();
        if (out.compiled % 16 == 0) SaveState(state_file, state);
      }
      running.erase(running.begin() + std::ptrdiff_t(k));
    }
    if (any || Clock::now() - last_report >= std::chrono::milliseconds(250)) report(running);
    if (!any) std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  SaveState(state_file, state);
  if (cancel) {
    out.cancelled = true;
    return out;
  }
  if (failed) return out;

  // The import library of the runtime sits beside the objects (a relative input), and on Linux the main
  // module's version script.
  const fs::path runtime_copy = work / plan.runtime_lib.filename();
  std::vector<std::pair<fs::path, fs::path>> beside = {{plan.runtime_lib, runtime_copy}};
  if (!plan.version_script.empty()) beside.push_back({plan.version_script, work / "fm4_game.map"});
  for (const auto& [from, to] : beside) {
    if (FileSha1(from) == FileSha1(to)) continue;
    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    if (ec) {
      out.error = "The game code could not be linked.";
      out.details = "can't copy " + U8(from) + ": " + ec.message();
      return out;
    }
  }
  for (size_t li = 0; li < plan.links.size(); ++li) {
    if (cancel) {
      out.cancelled = true;
      return out;
    }
    const LinkStep& l = plan.links[li];
    if (progress) progress({"linking", li, plan.links.size()});
    std::string key_text = JoinArgs(l.args) + hashes.Of(U8(runtime_copy));
    if (!plan.version_script.empty()) key_text += hashes.Of(U8(work / "fm4_game.map"));
    for (size_t i : l.compiles) {
      auto it = state.find(plan.compiles[i].object);
      key_text += it == state.end() ? std::string("?") : it->second.args + it->second.deps;
    }
    const std::string key = Sha1Hex(key_text);
    const std::string state_key = "link:" + l.dll;
    auto it = state.find(state_key);
    if (fs::exists(work / l.dll, ec) && it != state.end() && it->second.args == key) continue;
    fs::remove(work / l.dll, ec);
    if (budget && !budget->Acquire(kLinkJobBytes, &cancel)) {
      out.cancelled = true;
      return out;
    }
    struct Slot {
      JobBudget* b;
      ~Slot() {
        if (b) b->Release(kLinkJobBytes);
      }
    } slot{budget};
    Process p;
    std::string err;
    const fs::path log = work / (l.dll + ".log");
    if (!p.Start(l.args, work, log, {}, &err, l.program)) {
      out.error = "The linker could not start.";
      out.details = err + "\n" + QuoteCommand(l.args);
      return out;
    }
    while (!p.Poll(nullptr)) {
      if (cancel) {
        p.Kill();
        fs::remove(work / l.dll, ec);
        out.cancelled = true;
        return out;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    int code = 0;
    p.Poll(&code);
    if (code != 0) {
      out.error = "The game code could not be linked.";
      out.details = l.dll + " (exit code " + std::to_string(code) + "):\n" + LogTail(log, 60) + "\n" +
                    QuoteCommand(l.args);
      fs::remove(work / l.dll, ec);
      return out;
    }
    fs::remove(log, ec);
    state[state_key] = {key, "-"};
    SaveState(state_file, state);
    ++out.linked;
  }
  if (progress) progress({"linking", plan.links.size(), plan.links.size()});
  out.ok = true;
  return out;
}

uint64_t AvailableMemory() {
#if defined(_WIN32)
  MEMORYSTATUSEX m{};
  m.dwLength = sizeof(m);
  if (GlobalMemoryStatusEx(&m)) return m.ullAvailPhys;
  return 0;
#elif defined(__linux__)
  // MemAvailable: free memory plus the file cache the kernel gives back on demand. MemFree alone (_SC_AVPHYS_PAGES)
  // is small right after the game files were copied (the cache holds them), which ran one compiler at a time.
  if (std::FILE* f = std::fopen("/proc/meminfo", "r")) {
    char line[256];
    unsigned long long kb = 0;
    bool found = false;
    while (std::fgets(line, sizeof(line), f)) {
      if (std::sscanf(line, "MemAvailable: %llu kB", &kb) == 1) {
        found = true;
        break;
      }
    }
    std::fclose(f);
    if (found) return uint64_t(kb) * 1024;
  }
  return uint64_t(sysconf(_SC_AVPHYS_PAGES)) * uint64_t(sysconf(_SC_PAGESIZE));
#elif defined(_SC_AVPHYS_PAGES)
  return uint64_t(sysconf(_SC_AVPHYS_PAGES)) * uint64_t(sysconf(_SC_PAGESIZE));
#else
  return uint64_t(sysconf(_SC_PHYS_PAGES)) * uint64_t(sysconf(_SC_PAGESIZE)) / 2;
#endif
}

int GameBuildJobs() {
  // the rule the scripts use too (native/fm4jobs.c)
  return fm4jobs_count(int(std::thread::hardware_concurrency()), AvailableMemory(), kCompileJobBytes,
                       FM4JOBS_KEEP_BYTES, 0);
}

bool ReadExpectedHashes(const fs::path& file, CpuLevel level, std::map<std::string, std::string>& out,
                        std::string* error) {
  JsonValue v;
  if (!ParseJson(ReadText(file), v, error)) return false;
  if (!v.IsObject()) {
    if (error) *error = "not an object";
    return false;
  }
  out.clear();
  const JsonValue* set = &v;
  bool flat = false;
  for (const auto& [k, val] : v.object) flat = flat || val.IsString();
  if (flat) {
    // The form earlier: the x86-64-v2 build's hashes alone.
    if (level != CpuLevel::kV2) {
      if (error) *error = std::string("no hashes for ") + CpuLevelName(level);
      return false;
    }
  } else {
    set = v.Find(CpuLevelName(level));
    if (!set || !set->IsObject()) {
      if (error) *error = std::string("no hashes for ") + CpuLevelName(level);
      return false;
    }
  }
  for (const auto& [k, val] : set->object) {
    if (val.IsString()) out[k] = val.string;
  }
  return true;
}

std::string ExpectedHashesJson(const std::vector<std::pair<CpuLevel, fs::path>>& dll_dirs, GameBuildTarget target) {
  std::string j = "{";
  bool first_level = true;
  for (const auto& [level, dir] : dll_dirs) {
    j += std::string(first_level ? "\n" : ",\n") + "  \"" + CpuLevelName(level) + "\": {\n";
    first_level = false;
    bool first = true;
    for (const GameModule& m : kGameModules) {
      const std::string file = GameModuleFile(m, target);
      j += std::string(first ? "" : ",\n") + "    \"" + file + "\": \"" + Sha256File(dir / file) + "\"";
      first = false;
    }
    j += "\n  }";
  }
  return j + "\n}\n";
}

std::vector<std::string> HashMismatches(const fs::path& dll_dir, const std::map<std::string, std::string>& expected,
                                        GameBuildTarget target) {
  std::vector<std::string> bad;
  for (const GameModule& m : kGameModules) {
    const std::string file = GameModuleFile(m, target);
    auto it = expected.find(file);
    if (it == expected.end() || it->second.empty() || Sha256File(dll_dir / file) != it->second) bad.push_back(file);
  }
  return bad;
}

GameBuildKit FindGameBuildKit(const fs::path& exe_dir) {
  GameBuildKit k;
  k.root = exe_dir / "gamebuild";
  k.codegen = k.root / "bin" / (std::string("rexglue") + kExe);
  k.clang = k.root / "bin" / (std::string("clang") + kExe);
#if defined(_WIN32)
  k.lld = k.root / "bin" / (std::string("lld-link") + kExe);
#else
  k.lld = k.root / "bin" / "lld";  // run as ld.lld
#endif
  std::error_code ec;
  // (Explicit increments with an error code: a range-for's ++ throws when the listing fails.)
  for (fs::directory_iterator it(k.root / "lib" / "clang", ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code e_ec;
    if (it->is_directory(e_ec) && fs::exists(it->path() / "include", e_ec)) {
      k.clang_include = it->path() / "include";
      break;
    }
  }
  k.sdk_include = k.root / "include";
#if defined(_WIN32)
  k.runtime_lib = k.root / "lib" / "rexruntime.lib";
#else
  // Linux: the program's own runtime beside it, linked against directly (no import library), and the main
  // module's exports.
  k.runtime_lib = exe_dir / "librexruntime.so";
  k.version_script = k.root / "fm4_game.map";
#endif
  k.config = k.root / "config";
  k.partitions = k.root / "partition";
  k.slots = k.root / "fm4_game_slots.cpp";
  k.expected = k.root / "expected.json";
  for (const fs::path& p : {k.codegen, k.clang, k.lld, k.sdk_include / "rex" / "ppc" / "guest_runtime.h", k.runtime_lib,
                            k.config / "hooks.toml", k.partitions / "default.json", k.slots, k.expected,
                            k.version_script.empty() ? k.expected : k.version_script}) {
    if (!fs::exists(p, ec)) {
      k.missing = U8(p);
      return k;
    }
  }
  if (k.clang_include.empty()) k.missing = U8(k.root / "lib" / "clang");
  return k;
}

fs::path GameBuildWork(const fs::path& exe_dir) { return exe_dir / "gamebuild" / "work"; }

bool GameCodeReady(const GameBuildKit& kit, const fs::path& exe_dir) {
  std::map<std::string, std::string> expected;
  if (!ReadExpectedHashes(kit.expected, HostCpuLevel(), expected, nullptr)) return false;
  return HashMismatches(GameCodeFolder(exe_dir), expected).empty();
}

namespace {

// The game's executables the code generator reads (Disc 1's, patched by the title update's .xexp; the
// prints with the update built in have no .xexp).
const char* const kGameExecutables[] = {"default.xex",              "default.xexp",
                                        "XMediaFacade_default.xex", "XMediaFacade_default.xexp",
                                        "SpeechFacade_default.xex", "SpeechFacade_default.xexp"};

bool IsPatchFile(const char* name) { return std::string_view(name).ends_with(".xexp"); }

void CopyTree(const fs::path& from, const fs::path& to, std::error_code& ec) {
  fs::create_directories(to, ec);
  fs::copy(from, to, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
}

}  // namespace

bool PrepareCodegen(const GameBuildKit& kit, const fs::path& game_dir, const fs::path& work,
                    std::vector<std::string>* command, std::string* error, bool with_update) {
  std::error_code ec;
  const fs::path proj = work / "fm4";
  fs::create_directories(proj, ec);
  fs::remove_all(proj / "config", ec);
  CopyTree(kit.config, proj / "config", ec);
  if (ec) {
    if (error) *error = "can't copy the code generator's config: " + ec.message();
    return false;
  }
  // FM4ever's partition (which file each function goes to): the generated code is then the one the release was built from.
  for (const GameModule& m : kGameModules) {
    fs::create_directories(proj / "generated" / m.dir, ec);
    fs::copy_file(kit.partitions / (std::string(m.dir) + ".json"), proj / "generated" / m.dir / "codegen.partition.json",
                  fs::copy_options::overwrite_existing, ec);
    if (ec) {
      if (error) *error = "can't copy the partition of " + std::string(m.dir) + ": " + ec.message();
      return false;
    }
  }
  for (const char* f : kGameExecutables) {
    if (IsPatchFile(f) && !with_update) continue;
    if (!fs::exists(game_dir / f, ec)) {
      if (error) *error = "the installed game has no " + std::string(f);
      return false;
    }
  }
  // The game folder inside TOML basic strings: '\' and '"' escaped (a Linux folder name may hold
  // them; on Windows the generic form has neither).
  std::string g;
  for (const char c : U8(game_dir)) {
    if (c == '\\' || c == '"') g += '\\';
    g += c;
  }
  std::string m = "[project]\nname = \"fm4\"\nsdk_version = \"0.10.0\"\ngame_root = \"" + g +
                  "\"\nfreestanding = true\n\n[entrypoint]\nfile_path = \"" + g +
                  "/default.xex\"\nout_directory_path = \"generated/default\"\n"
                  "includes = [\"config/functions/default.toml\", \"config/rexcrt.toml\", \"config/hooks.toml\"]\n\n"
                  "[[modules]]\nguest_path = \"xmediafacade_default.xex\"\nfile_path = \"" + g +
                  "/XMediaFacade_default.xex\"\nout_directory_path = \"generated/xmediafacade_default\"\nincludes = []\n\n"
                  "[[modules]]\nguest_path = \"speechfacade_default.xex\"\nfile_path = \"" + g +
                  "/SpeechFacade_default.xex\"\nout_directory_path = \"generated/speechfacade_default\"\nincludes = []\n";
  std::ofstream(proj / "fm4_manifest.toml", std::ios::binary | std::ios::trunc) << m;
  // --ignore-stamp: the generator's own per-module skip (codegen.stamp) covers the .xex, the manifest and
  // the module's includes, not the partition file copied above nor the generator's build, so a module without
  // includes (the facades) kept sources written with an older partition. Setup already runs the generator only when
  // CodegenKey changes; the generator still leaves a file whose text is the same untouched, and RunGameBuild keeps
  // objects by the content of their sources and headers, so nothing more is compiled.
  if (command) *command = {U8(kit.codegen), "codegen", "--ignore-stamp", U8(proj / "fm4_manifest.toml")};
  return true;
}

bool GameBuildWorkHasFiles(const fs::path& work) {
  std::error_code ec;
  fs::directory_iterator it(LongPath(work), ec);
  return !ec && it != fs::directory_iterator();
}

bool EmptyGameBuildWork(const fs::path& work, std::string* error) {
  // Only setup's own build folder, never a folder handed in by mistake: <install>/gamebuild/work.
  if (work.filename() != "work" || work.parent_path().filename() != "gamebuild") {
    if (error) *error = "not a game-build work folder: " + U8(work);
    return false;
  }
  std::error_code ec;
  fs::remove_all(LongPath(work), ec);
  if (ec) {
    if (error) *error = "can't empty " + U8(work) + ": " + ec.message();
    return false;
  }
  fs::create_directories(work, ec);
  if (ec) {
    if (error) *error = "can't make " + U8(work) + ": " + ec.message();
    return false;
  }
  return true;
}

GameCodeRunEnd RunGameCodeWithCleanRetry(bool work_had_files, const std::function<GameCodeRunEnd(bool)>& run,
                                         const std::function<void()>& empty_work) {
  const GameCodeRunEnd first = run(false);
  if (first != GameCodeRunEnd::kNotTested || !work_had_files) return first;
  empty_work();
  return run(true);
}

bool NormalizeGeneratedImageSizes(const fs::path& generated, std::string* error) {
  static const std::string kDefine = "#define REX_IMAGE_SIZE ";
  for (const GameModule& m : kGameModules) {
    const fs::path pch = generated / m.dir / "fm4_pch.h";
    std::string text = ReadText(pch);
    const size_t at = text.find(kDefine);
    if (at == std::string::npos) {
      if (error) *error = "no REX_IMAGE_SIZE in " + U8(pch);
      return false;
    }
    const size_t from = at + kDefine.size();
    const size_t end = text.find_first_of("\r\n", from);
    const std::string value = text.substr(from, end == std::string::npos ? std::string::npos : end - from);
    const unsigned long long size = std::strtoull(value.c_str(), nullptr, 16);
    if (size == 0 || size >= m.image_size) continue;
    char want[32];
    std::snprintf(want, sizeof(want), "0x%llXull", static_cast<unsigned long long>(m.image_size));
    text.replace(from, value.size(), want);
    std::ofstream out(pch, std::ios::binary | std::ios::trunc);
    out << text;
    if (!out) {
      if (error) *error = "can't write " + U8(pch);
      return false;
    }
  }
  return true;
}

std::string CodegenKey(const GameBuildKit& kit, const fs::path& game_dir) {
  std::string all = "fm4 codegen 1\n" + U8(game_dir) + "\n";
  for (const char* f : kGameExecutables) all += std::string(f) + " " + FileSha1(game_dir / f) + "\n";
  all += "rexglue " + FileSha1(kit.codegen) + "\n";
  std::vector<fs::path> files;
  std::error_code ec;
  for (const fs::path& root : {kit.config, kit.partitions}) {
    ec.clear();
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
      std::error_code e_ec;
      if (it->is_regular_file(e_ec)) files.push_back(it->path());
    }
  }
  std::sort(files.begin(), files.end());
  for (const fs::path& p : files) all += U8(p.lexically_relative(kit.root)) + " " + FileSha1(p) + "\n";
  return Sha1Hex(all);
}

namespace {

// The code generator's log lines (spaces collapsed) and when each appeared in a fresh run on a Ryzen 7 5800X3D,
// 8.5 s in all with SDK patch 0139 (76.7 s before it). GapFill of default.xex is
// 3 s of it, the C++ written on every core 2.2 s.
struct CodegenMilestone {
  const char* line_start;
  double seconds;
};
constexpr CodegenMilestone kCodegenMilestones[] = {
    {"phase default.xex: Register", 0.43},
    {"phase default.xex: Scan", 0.46},
    {"phase default.xex: Discover", 0.47},
    {"phase default.xex: GapFill", 1.68},
    {"phase default.xex: Merge", 4.74},
    {"phase XMediaFacade_default.xex: Register", 4.83},
    {"phase SpeechFacade_default.xex: Register", 5.36},
    {"phase default.xex: Write", 5.64},
    {"done default.xex", 7.86},
    {"done XMediaFacade_default.xex", 8.16},
    {"done SpeechFacade_default.xex", 8.45},
    {"Codegen summary", 8.54},
};
constexpr double kCodegenSeconds = 8.54;
// The speed factor is taken from a milestone this far in (Discover's end; a smaller one is mostly start-up).
constexpr double kSpeedFromSeconds = 1.0;

}  // namespace

void CodegenProgress::Feed(const std::string& log_text, double seconds) {
  while (true) {
    const size_t nl = log_text.find('\n', consumed_);
    if (nl == std::string::npos) break;
    std::string line;
    for (size_t i = consumed_; i < nl; ++i) {
      const char c = log_text[i];
      const bool space = c == ' ' || c == '\t' || c == '\r';
      if (space && (line.empty() || line.back() == ' ')) continue;
      line += space ? ' ' : c;
    }
    while (!line.empty() && line.back() == ' ') line.pop_back();
    consumed_ = nl + 1;
    // A milestone ahead of the last one (a run that finds modules up to date skips some).
    for (size_t k = reached_; k < std::size(kCodegenMilestones); ++k) {
      if (!line.starts_with(kCodegenMilestones[k].line_start)) continue;
      reached_ = k + 1;
      ref_ = std::max(ref_, kCodegenMilestones[k].seconds);
      at_ = seconds;
      if (ref_ >= kSpeedFromSeconds) factor_ = std::max(0.1, seconds / ref_);
      break;
    }
  }
}

double CodegenProgress::Fraction(double seconds) const {
  if (ref_ >= kCodegenSeconds) return 1.0;
  double next = kCodegenSeconds;
  for (size_t k = reached_; k < std::size(kCodegenMilestones); ++k) {
    if (kCodegenMilestones[k].seconds > ref_) {
      next = kCodegenMilestones[k].seconds;
      break;
    }
  }
  const double span = next - ref_;
  // Along the step with the clock up to 85 % of it at the estimated speed, then slower and slower.
  const double x = std::max(0.0, seconds - at_) / (span * (factor_ > 0 ? factor_ : 1.0));
  const double g = x <= 0.85 ? x : 0.85 + 0.15 * (1.0 - std::exp(-(x - 0.85) / 1.5));
  return (ref_ + span * g) / kCodegenSeconds;
}

GameBuildInputs SetupBuildInputs(const GameBuildKit& kit, const fs::path& work) {
  GameBuildInputs in;
  in.clang = kit.clang;
  in.lld = kit.lld;
  in.clang_include = kit.clang_include;
  in.sdk_include = kit.sdk_include;
  in.runtime_lib = kit.runtime_lib;
  in.generated = work / "fm4" / "generated";
  in.slots = kit.slots;
  in.version_script = kit.version_script;
  in.work = work;
  in.level = HostCpuLevel();
  return in;
}

}  // namespace fm4setup
