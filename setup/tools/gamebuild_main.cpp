// fm4ever-gamebuild: the dev build's side of the game-code build. It builds fm4_game.dll and the
// two facade DLLs with the same plan FM4ever Setup uses on the player's PC (fm4setup/gamebuild.h), so
// both give byte-identical DLLs, and writes their hashes for setup to check against.
//
//   fm4ever-gamebuild --clang <clang> --lld <lld-link> --clang-include <dir> --sdk-include <dir>
//       --runtime-lib <rexruntime.lib> --generated <fm4/generated> --slots <fm4_game_slots.cpp>
//       --work <dir> [--work-v3 <dir>] [--dest <dir>] [--dest-level host|v2|v3]
//       [--levels both|host|v2|v3] [--expected-out <expected.json>] [--jobs <n>]
//       [--depfile <file> --depfile-target <output>]
//       [--target linux --version-script <fm4_game.map> [--code-model small]]
//
// --code-model small (a test form for the Steam Deck): the Linux game code with the default
// x86-64 code model (direct calls) instead of the large one setup builds it with.
//
// --target linux: the Linux build's ELF shared objects (fm4_game.so and the facades), with
// --lld naming ld.lld (or lld) and --runtime-lib the SDK's Linux librexruntime.so; from Windows, a cross build
// that gives the hashes of the Linux kit (scripts\build\linux\Build-LinuxSetup.ps1).
//
// Both CPU levels: --work holds the x86-64-v2 build, --work-v3 (when given) the x86-64-v3 one;
// expected.json gets the hashes of each level built. --dest receives the DLLs of the level this PC
// runs (--dest-level host, the default), as setup would put there, or the level named.
//
// --levels: which levels are built. both (the default): x86-64-v2, and x86-64-v3 when --work-v3 is given. host, v2
// or v3: that one level alone (host: this PC's), in its own folder (v2 in --work, v3 in --work-v3) with the same plan,
// so its DLLs are the bytes a build of both gives for it; expected.json then holds that level only, which is never a
// release kit's (a development tree's or a Steam Deck test's).
//
// --depfile: after the build, a Makefile dependency list naming --depfile-target, for the build system (ninja's
// DEPFILE): the sources and headers the compiles of the levels built read (their -MF lists), the compiler, the
// linker, the runtime library, the hook slots and the version script. The build system then runs this again when
// one of them changes.
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "fm4setup/gamebuild.h"
#include "fm4setup/install_layout.h"

namespace fs = std::filesystem;

namespace {

bool SameFile(const fs::path& a, const fs::path& b) {
  std::error_code ec;
  if (!fs::exists(b, ec) || fs::file_size(a, ec) != fs::file_size(b, ec)) return false;
  std::ifstream fa(a, std::ios::binary), fb(b, std::ios::binary);
  std::string ba(1 << 20, '\0'), bb(1 << 20, '\0');
  while (fa && fb) {
    fa.read(ba.data(), std::streamsize(ba.size()));
    fb.read(bb.data(), std::streamsize(bb.size()));
    if (fa.gcount() != fb.gcount() || std::memcmp(ba.data(), bb.data(), size_t(fa.gcount())) != 0) return false;
  }
  return true;
}

// The inputs of a clang -MD dependency file ("<object>: <input> <input> \ ..."): backslash-newline continues,
// "\ " and "\#" are a space and '#' in a name, "$$" is '$'.
void ReadDepfileInputs(const fs::path& file, std::vector<std::string>& out) {
  std::ifstream f(file, std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  const size_t start = text.find(": ");
  if (start == std::string::npos) return;
  std::string cur;
  for (size_t i = start + 2; i < text.size(); ++i) {
    const char c = text[i];
    const char n = i + 1 < text.size() ? text[i + 1] : '\0';
    if (c == '\\' && (n == '\n' || n == '\r')) {
      ++i;
      if (n == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
      if (!cur.empty()) out.push_back(cur), cur.clear();
    } else if (c == '\\' && (n == ' ' || n == '#')) {
      cur += n;
      ++i;
    } else if (c == '$' && n == '$') {
      cur += '$';
      ++i;
    } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
      if (!cur.empty()) out.push_back(cur), cur.clear();
    } else {
      cur += c;
    }
  }
  if (!cur.empty()) out.push_back(cur);
}

// A name as a Makefile dependency list writes it: forward slashes, spaces and '#' escaped, '$' doubled.
std::string DepfileName(const fs::path& p) {
  std::string out;
  for (char c : fm4setup::PathToUtf8(p.lexically_normal())) {
    if (c == '\\') c = '/';
    if (c == ' ' || c == '#') out += '\\';
    if (c == '$') out += '$';
    out += c;
  }
  return out;
}

bool Build(const fm4setup::GameBuildInputs& in, int jobs, std::set<std::string>* deps) {
  const char* level = fm4setup::CpuLevelName(in.level);
  const fm4setup::GameBuildPlan plan = fm4setup::PlanGameBuild(in);
  if (!plan.error.empty()) {
    std::fprintf(stderr, "fm4ever-gamebuild: %s\n", plan.error.c_str());
    return false;
  }
  std::atomic<bool> cancel{false};
  const char* last_phase = "";
  size_t last_step = size_t(-1);
  const fm4setup::GameBuildOutcome out =
      fm4setup::RunGameBuild(plan, in.work, jobs, cancel, [&](const fm4setup::GameBuildProgress& p) {
        // A line every 10%, and each phase change.
        const size_t step = p.total ? p.done * 10 / p.total : 0;
        if (std::strcmp(p.phase, last_phase) != 0 || step != last_step) {
          std::printf("fm4ever-gamebuild: %s %s %zu/%zu\n", level, p.phase, p.done, p.total);
          std::fflush(stdout);
          last_phase = p.phase;
          last_step = step;
        }
      });
  if (!out.ok) {
    std::fprintf(stderr, "fm4ever-gamebuild: %s: %s\n%s\n", level, out.error.c_str(), out.details.c_str());
    return false;
  }
  std::printf("fm4ever-gamebuild: %s: %zu compiled, %zu kept, %zu linked (%d jobs)\n", level, out.compiled,
              out.reused, out.linked, jobs);
  if (deps) {
    // Each compile's -MF list (relative to the work folder, where the tools run); its names likewise.
    std::vector<std::string> inputs;
    for (const fm4setup::CompileStep& c : plan.compiles) {
      for (size_t i = 0; i + 1 < c.args.size(); ++i) {
        if (c.args[i] != "-MF") continue;
        inputs.clear();
        ReadDepfileInputs(in.work / fs::path(reinterpret_cast<const char8_t*>(c.args[i + 1].c_str())), inputs);
        for (const std::string& d : inputs) {
          const fs::path p(reinterpret_cast<const char8_t*>(d.c_str()));
          deps->insert(DepfileName(p.is_absolute() ? p : in.work / p));
        }
      }
    }
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  fm4setup::GameBuildInputs in;
  fs::path dest, expected_out, work_v3, depfile;
  std::string dest_level = "host", levels = "both", depfile_target;
  int jobs = 0;
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string k = argv[i];
    const fs::path v(reinterpret_cast<const char8_t*>(argv[i + 1]));
    if (k == "--clang") in.clang = v;
    else if (k == "--lld") in.lld = v;
    else if (k == "--clang-include") in.clang_include = v;
    else if (k == "--sdk-include") in.sdk_include = v;
    else if (k == "--runtime-lib") in.runtime_lib = v;
    else if (k == "--generated") in.generated = v;
    else if (k == "--slots") in.slots = v;
    else if (k == "--work") in.work = v;
    else if (k == "--work-v3") work_v3 = v;
    else if (k == "--dest") dest = v;
    else if (k == "--dest-level") dest_level = argv[i + 1];
    else if (k == "--levels") levels = argv[i + 1];
    else if (k == "--expected-out") expected_out = v;
    else if (k == "--jobs") jobs = std::atoi(argv[i + 1]);
    else if (k == "--depfile") depfile = v;
    else if (k == "--depfile-target") depfile_target = argv[i + 1];
    else if (k == "--version-script") in.version_script = v;
    else if (k == "--code-model") {
      // Linux only: "small" for the default x86-64 code model; "large" is setup's.
      const std::string m = argv[i + 1];
      if (m != "small" && m != "large") {
        std::fprintf(stderr, "fm4ever-gamebuild: --code-model is small or large\n");
        return 2;
      }
      in.linux_small_code_model = m == "small";
    }
    else if (k == "--target") {
      const std::string t = argv[i + 1];
      if (t == "linux") in.target = fm4setup::GameBuildTarget::kLinux;
      else if (t == "windows") in.target = fm4setup::GameBuildTarget::kWindows;
      else {
        std::fprintf(stderr, "fm4ever-gamebuild: --target is windows or linux\n");
        return 2;
      }
    }
    else {
      std::fprintf(stderr, "fm4ever-gamebuild: unknown option %s\n", argv[i]);
      return 2;
    }
  }
  if (in.clang.empty() || in.lld.empty() || in.generated.empty() || in.work.empty()) {
    std::fprintf(stderr, "fm4ever-gamebuild: --clang, --lld, --generated and --work are required\n");
    return 2;
  }
  if (!depfile.empty() && depfile_target.empty()) {
    std::fprintf(stderr, "fm4ever-gamebuild: --depfile needs --depfile-target\n");
    return 2;
  }
  fm4setup::CpuLevel want;
  if (dest_level == "host") want = fm4setup::HostCpuLevel();
  else if (dest_level == "v2") want = fm4setup::CpuLevel::kV2;
  else if (dest_level == "v3") want = fm4setup::CpuLevel::kV3;
  else {
    std::fprintf(stderr, "fm4ever-gamebuild: --dest-level is host, v2 or v3\n");
    return 2;
  }
  // The levels to build, in this order.
  std::vector<fm4setup::CpuLevel> build;
  if (levels == "both") {
    build.push_back(fm4setup::CpuLevel::kV2);
    if (!work_v3.empty()) build.push_back(fm4setup::CpuLevel::kV3);
  } else if (levels == "host") {
    build.push_back(fm4setup::HostCpuLevel());
  } else if (levels == "v2") {
    build.push_back(fm4setup::CpuLevel::kV2);
  } else if (levels == "v3") {
    build.push_back(fm4setup::CpuLevel::kV3);
  } else {
    std::fprintf(stderr, "fm4ever-gamebuild: --levels is both, host, v2 or v3\n");
    return 2;
  }
  for (fm4setup::CpuLevel l : build) {
    if (l == fm4setup::CpuLevel::kV3 && work_v3.empty()) {
      std::fprintf(stderr, "fm4ever-gamebuild: building x86-64-v3 needs --work-v3\n");
      return 2;
    }
  }
  if (!dest.empty()) {
    bool built_want = false;
    for (fm4setup::CpuLevel l : build) built_want |= l == want;
    if (!built_want) {
      std::fprintf(stderr, "fm4ever-gamebuild: --dest-level %s is not among the --levels built\n",
                   fm4setup::CpuLevelName(want));
      return 2;
    }
  }
  if (jobs <= 0) jobs = fm4setup::GameBuildJobs();
  std::set<std::string> deps;
  std::vector<std::pair<fm4setup::CpuLevel, fs::path>> built;
  for (fm4setup::CpuLevel l : build) {
    fm4setup::GameBuildInputs level_in = in;
    level_in.level = l;
    if (l == fm4setup::CpuLevel::kV3) level_in.work = work_v3;
    if (!Build(level_in, jobs, depfile.empty() ? nullptr : &deps)) return 1;
    built.emplace_back(level_in.level, level_in.work);
  }
  if (!dest.empty()) {
    const fs::path from = want == fm4setup::CpuLevel::kV3 ? work_v3 : in.work;
    std::printf("fm4ever-gamebuild: %s into %s\n", fm4setup::CpuLevelName(want), fm4setup::PathToUtf8(dest).c_str());
    std::error_code ec;
    fs::create_directories(dest, ec);
    for (const fm4setup::GameModule& m : fm4setup::kGameModules) {
      const std::string file = fm4setup::GameModuleFile(m, in.target);
      const std::string stem = fs::path(file).stem().string();
      std::vector<std::string> files = {file};
      if (in.target == fm4setup::GameBuildTarget::kWindows) files.insert(files.end(), {stem + ".lib", stem + ".pdb"});
      for (const std::string& f : files) {
        if (SameFile(from / f, dest / f)) continue;
        fs::copy_file(from / f, dest / f, fs::copy_options::overwrite_existing, ec);
        if (ec) {
          std::fprintf(stderr, "fm4ever-gamebuild: can't copy %s: %s\n", f.c_str(), ec.message().c_str());
          return 1;
        }
      }
    }
  }
  if (!expected_out.empty()) {
    const std::string json = fm4setup::ExpectedHashesJson(built, in.target);
    std::ifstream old(expected_out, std::ios::binary);
    std::string prev((std::istreambuf_iterator<char>(old)), std::istreambuf_iterator<char>());
    old.close();
    if (prev != json) std::ofstream(expected_out, std::ios::binary | std::ios::trunc) << json;
  }
  if (!depfile.empty()) {
    for (const fs::path& p : {in.clang, in.lld, in.runtime_lib, in.slots, in.version_script}) {
      if (!p.empty()) deps.insert(DepfileName(fs::absolute(p)));
    }
    std::string text = depfile_target;
    for (char& c : text) c = c == '\\' ? '/' : c;
    text += ":";
    for (const std::string& d : deps) text += " \\\n  " + d;
    text += "\n";
    std::ofstream(depfile, std::ios::binary | std::ios::trunc) << text;
  }
  return 0;
}
