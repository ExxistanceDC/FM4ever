// FM4ever Setup: building the game code on the player's
// PC. The code generator turns the player's own default.xex + title update (and the two facade
// modules) into C++, and Clang + lld alone build it into fm4_game.dll and the two facade DLLs in
// the program folder's bin\ (BinFolder, fm4setup/install_layout.h); FM4ever.exe holds only FM4ever's code. The same plan builds them in the dev build (the
// command-line tool fm4ever-gamebuild), so the player's DLLs are byte-identical to the ones
// tested for the release; setup checks them against those hashes.
//
// Portable: the commands and the runner have no platform calls of their own (fm4setup/process.h
// runs the tools). Two targets (GameBuildTarget): Windows DLLs (x86_64-pc-windows-msvc, lld-link) and,
// for the Linux build, ELF shared objects (x86_64-pc-linux-gnu, ld.lld) beside FM4ever.
// The dev build on Windows makes both, so the Linux kit's hashes come from the same plan.
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "fm4setup/cpu_level.h"

namespace fm4setup {

// What the game code is built as: Windows DLLs or Linux shared objects.
enum class GameBuildTarget { kWindows, kLinux };
#if defined(_WIN32)
inline constexpr GameBuildTarget kHostGameBuildTarget = GameBuildTarget::kWindows;
#define FM4SETUP_GAME_LIB(stem) stem ".dll"
#else
inline constexpr GameBuildTarget kHostGameBuildTarget = GameBuildTarget::kLinux;
#define FM4SETUP_GAME_LIB(stem) stem ".so"
#endif

// The three modules: the main one (with FM4ever's hook slots) and the two facade modules.
struct GameModule {
  const char* dir;      // its generated folder
  const char* dll;      // its file on this platform (fm4_game.dll / fm4_game.so)
  bool slots;           // fm4_game_slots.cpp is compiled into it
  uint32_t image_size;  // the tested build's image size (REX_IMAGE_SIZE): the title-update-patched module's
};
// Image sizes: the NTSC-U disc + title update 0.0.4.8 (fm4\generated\*\fm4_pch.h). The Rev 1 and
// Essentials prints' facades declare 0x2B0000 / 0x240000 for the same code (3).
inline constexpr GameModule kGameModules[] = {
    {"default", FM4SETUP_GAME_LIB("fm4_game"), true, 0xF50000},
    {"xmediafacade_default", FM4SETUP_GAME_LIB("fm4_XMediaFacade_default"), false, 0x360000},
    {"speechfacade_default", FM4SETUP_GAME_LIB("fm4_SpeechFacade_default"), false, 0x2F0000},
};

// A module's file for a target (the dev build on Windows also makes the Linux ones).
std::string GameModuleFile(const GameModule& m, GameBuildTarget target);

// What a build needs. The dev build passes the toolchain and SDK it builds with; setup the kit
// next to it (FindGameBuildKit).
struct GameBuildInputs {
  std::filesystem::path clang;          // clang(.exe)
  std::filesystem::path lld;            // lld-link(.exe); Linux: the lld program (run as ld.lld)
  std::filesystem::path clang_include;  // Clang's own headers (lib/clang/<version>/include)
  std::filesystem::path sdk_include;    // the SDK's freestanding headers (rex/..., simde/)
  std::filesystem::path runtime_lib;    // the runtime's import library (rexruntime.lib); Linux: librexruntime.so
  std::filesystem::path generated;      // holds default/, xmediafacade_default/, speechfacade_default/
  std::filesystem::path slots;          // fm4_game_slots.cpp (scripts\build\hook_slots.py)
  std::filesystem::path version_script; // Linux: fm4_game.map (hook_slots.py --elf), the main module's exports
  std::filesystem::path work;           // objects, logs and the linked DLLs
  // The CPU level the code is built for: x86-64-v3 where the PC runs it, else x86-64-v2.
  CpuLevel level = CpuLevel::kV2;
  GameBuildTarget target = kHostGameBuildTarget;
  // Linux: the default x86-64 code model (direct calls, RIP-relative data) instead of the large one the SDK builds a
  // recompiled module with (a test form for the Steam Deck; setup keeps the large model).
  bool linux_small_code_model = false;
};

// The image version a game DLL built for x86-64-v3 carries in its PE header (lld-link /version), so
// FM4ever.exe can tell the build apart before it calls the game code; an x86-64-v2 build has none (0.0).
inline constexpr int kGameDllV3ImageVersion = 3;

struct CompileStep {
  std::string module;
  std::filesystem::path source;
  std::string object;  // relative to the work folder (the tools run there)
  std::vector<std::string> args;
  uint64_t size = 0;  // the source's size: the big ones start first
};
struct LinkStep {
  std::string dll;
  std::string program;  // the linker to run; args[0] is only its name, which the debug file records
  std::vector<std::string> args;
  std::vector<size_t> compiles;  // its objects
};
struct GameBuildPlan {
  std::vector<CompileStep> compiles;
  std::vector<LinkStep> links;
  std::filesystem::path runtime_lib;  // copied beside the objects (a relative link input)
  std::filesystem::path version_script;  // Linux: copied beside them as fm4_game.map
  std::string error;  // set when the plan could not be made
};

// The fixed commands (flags, prefix maps, reproducible link) for every source the code generator
// listed in each module's sources.cmake.
GameBuildPlan PlanGameBuild(const GameBuildInputs& in);

struct GameBuildProgress {
  const char* phase = "";  // "compiling" / "linking"
  size_t done = 0, total = 0;
  // Compiling: the share of the source bytes compiled, with an estimate for the files compiling now (from the
  // bytes per second the finished ones took), so the bar moves between finished files. Never goes down.
  double fraction = 0;
};
struct GameBuildOutcome {
  bool ok = false;
  bool cancelled = false;
  std::string error;    // for the player
  std::string details;  // the tool's output and command
  size_t compiled = 0, reused = 0, linked = 0;
};

// Runs the plan in `work`, `jobs` compilers at a time. An object whose command and every input it
// read are unchanged (work/gamebuild.state, the compiler's dependency lists) is kept, so a new hook
// list rebuilds one file. cancel stops the running compilers and removes their unfinished objects.
// progress is called as files finish and about 4 times a second between; prior_bytes_per_second is
// one compiler's expected speed until the first file has finished (0: no estimate before that).
// budget (jobs.h): the slots and memory shared with the steps that run beside the build; each compiler and the
// linker take theirs from it (at most `jobs` compilers still), and wait while it is full. nullptr: `jobs` alone.
class JobBudget;
GameBuildOutcome RunGameBuild(const GameBuildPlan& plan, const std::filesystem::path& work, int jobs,
                              const std::atomic<bool>& cancel,
                              const std::function<void(const GameBuildProgress&)>& progress,
                              double prior_bytes_per_second = 0, JobBudget* budget = nullptr);

// Compilers at once: every logical core, as far as the free memory allows (about 600 MB each,
// 1 GB kept free; setup\native\fm4jobs.c, the rule the scripts use too).
int GameBuildJobs();
uint64_t AvailableMemory();

// Disk the build needs in its work folder (generated code, objects, debug files) and the DLLs.
inline constexpr uint64_t kGameBuildBytes = 1100ull << 20;

// The SHA-256 of each DLL of the tested build, one set per CPU level (expected.json:
// {"x86-64-v2": {"fm4_game.dll": "<hex>", ...}, "x86-64-v3": {...}}; a file of the older form, one flat
// set, holds the x86-64-v2 build's). A level the file has no set for reads as an error.
bool ReadExpectedHashes(const std::filesystem::path& file, CpuLevel level, std::map<std::string, std::string>& out,
                        std::string* error);
// The file for the DLLs in each level's folder.
std::string ExpectedHashesJson(const std::vector<std::pair<CpuLevel, std::filesystem::path>>& dll_dirs,
                               GameBuildTarget target = kHostGameBuildTarget);
// The DLLs in dir whose SHA-256 differs from (or is missing for) the expected ones.
std::vector<std::string> HashMismatches(const std::filesystem::path& dll_dir,
                                        const std::map<std::string, std::string>& expected,
                                        GameBuildTarget target = kHostGameBuildTarget);

// The files setup builds with, staged next to it by the build (scripts\build\stage_gamebuild.py):
// <exe>/gamebuild/{bin, lib/clang/<v>/include, include, lib, config, partition, ...}. Linux: bin/clang, bin/lld,
// rexglue, fm4_game.map; the runtime is the program's own.
struct GameBuildKit {
  std::filesystem::path root;
  std::filesystem::path codegen;        // bin/rexglue(.exe)
  std::filesystem::path clang, lld;     // bin/clang(.exe), bin/lld-link(.exe)
  std::filesystem::path clang_include;  // lib/clang/<version>/include
  std::filesystem::path sdk_include;    // include
  std::filesystem::path runtime_lib;    // lib/rexruntime.lib; Linux: the program folder's librexruntime.so
  std::filesystem::path config;         // config/ (functions/default.toml, rexcrt.toml, hooks.toml)
  std::filesystem::path partitions;     // partition/<module>.json
  std::filesystem::path slots;          // fm4_game_slots.cpp
  std::filesystem::path version_script; // Linux: fm4_game.map
  std::filesystem::path expected;       // expected.json
  std::string missing;                  // what is not there (empty: complete)
  bool ok() const { return missing.empty(); }
};
GameBuildKit FindGameBuildKit(const std::filesystem::path& exe_dir);

// Where setup builds (generated code and objects are kept for the next, smaller build).
std::filesystem::path GameBuildWork(const std::filesystem::path& exe_dir);

// Whether the DLLs in the program folder's bin\ are the tested ones for this PC's CPU level (all
// present, hashes equal): an install copied from a PC of the other level is built again. exe_dir is
// FM4ever.exe's folder.
bool GameCodeReady(const GameBuildKit& kit, const std::filesystem::path& exe_dir);

// Whether the work folder holds anything (an earlier run's generated code, objects or DLLs).
bool GameBuildWorkHasFiles(const std::filesystem::path& work);
// Empties setup's work folder (<install>/gamebuild/work: generated code, objects, DLLs; nothing else of the
// install) and makes it again, empty. Refuses any other folder. False + error when something stays.
bool EmptyGameBuildWork(const std::filesystem::path& work, std::string* error);

// How one run of the game-code build ended.
enum class GameCodeRunEnd {
  kDone,       // built and checked, or stopped by the player
  kFailed,     // an error other than the check
  kNotTested,  // built, but the DLLs are not the tested ones (expected.json)
};
// The game-code build's safety net: a run whose DLLs are not the tested ones, when the work folder held
// an earlier run's files, is run once more after empty_work, from the start, so nothing left from an earlier
// version can survive. Only once: the second run's end is the result. run(true) is that second run.
GameCodeRunEnd RunGameCodeWithCleanRetry(bool work_had_files, const std::function<GameCodeRunEnd(bool from_start)>& run,
                                         const std::function<void()>& empty_work);

// The code generator's input: work/fm4/fm4_manifest.toml naming the installed game, the kit's
// config and partition files copied beside it. Returns the command to run (in work/fm4): the generator
// always writes every module (--ignore-stamp), leaving files whose text is the same untouched.
// with_update: the game's three executables have the title update's .xexp files beside them (the prints
// that take the update; false for Rev 1 and the Essentials Edition, which have it built in).
bool PrepareCodegen(const GameBuildKit& kit, const std::filesystem::path& game_dir,
                    const std::filesystem::path& work, std::vector<std::string>* command, std::string* error,
                    bool with_update = true);
// After the code generator: each module's REX_IMAGE_SIZE (generated/<module>/fm4_pch.h) written up to
// kGameModules' size where the installed print declares a smaller image for the same code (the Rev 1 line's
// facades), so every print builds the tested DLLs; the runtime accepts a loaded XEX no larger than the
// DLL's image (SDK patch 99). A larger size is left (another program: the hash check refuses it). False +
// error when a header can't be read or written.
bool NormalizeGeneratedImageSizes(const std::filesystem::path& generated, std::string* error);
// A key of everything the generated code depends on (the game's executables, the kit's code
// generator, config and partitions): the code generator runs again only when it changes.
std::string CodegenKey(const GameBuildKit& kit, const std::filesystem::path& game_dir);

// The code generator's progress, 0..1, by time: its output lines are milestones whose times were measured
// on one PC, and between two the bar moves with the clock at this PC's speed (the
// last milestone's time against the measured one), so a long step (GapFill, two thirds of the run) moves
// the bar steadily instead of holding it. A step that runs past its estimate slows towards the next
// milestone without reaching it. Never goes down.
class CodegenProgress {
 public:
  // log_text: the whole log written so far; each complete line is read once. seconds: since the start.
  void Feed(const std::string& log_text, double seconds);
  double Fraction(double seconds) const;
  // This PC's seconds per measured second, once a milestone 5 s or more into the run is seen; 0 before.
  double SpeedFactor() const { return factor_; }

 private:
  size_t consumed_ = 0;
  size_t reached_ = 0;  // milestones passed
  double ref_ = 0;      // the last one's measured time
  double at_ = 0;       // when it was seen here
  double factor_ = 0;
};

// The inputs PlanGameBuild needs for the setup build, for this PC's CPU level.
GameBuildInputs SetupBuildInputs(const GameBuildKit& kit, const std::filesystem::path& work);

}  // namespace fm4setup
