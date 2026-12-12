// The game's SQL statements timed. Development build only
// (FM4EVER_DEV_TOOLS): in the end-user build the switches are constants at off and nothing is timed.
//
// fm4_debug_sql_timing: every statement CDatabase::Query (sub_8285E4F0, game\benchmark.cpp's hook) runs is timed on
// its thread (the outermost one: a statement a statement starts counts in it). At each go-to-scene the statements
// since the previous one are logged, summed by their text with the numbers masked (the costliest first), each kind
// with the guest call stack of its first run:
//
//   [sql] scene CF -> EC: game thread 412 statements, 6123.4 ms; other threads 3, 1.2 ms
//   [sql]   5980.1 ms  417 x (max 19.8 ms) UPDATE Profile#_Career_Garage SET ... WHERE Id=#  <- 8240FFxx < ...
//
// fm4_debug_sql_slow_ms: every statement that takes at least that long, on its own line as it ends.
// fm4_debug_sql_report_s: the same summary also every that many seconds, for a scene that runs long (the
// manufacturer list's scroll), headed "[sql] scene <id>, the last <n> s".
// The game's deflate calls (the compressor's per-chunk functions, game\save_timing.cpp's hooks) are summed the same
// way, by guest call stack, and marked when they ran inside a statement.
// Observe only: a clock around the original call; the statement, its result and the database are the game's.
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace fm4::sql_probe {

// Around one CDatabase::Query call (r5 = the statement's text).
class Statement {
 public:
  Statement(const PPCContext& ctx, const uint8_t* base);
  ~Statement();
  Statement(const Statement&) = delete;
  Statement& operator=(const Statement&) = delete;

 private:
  bool on_ = false;
};

// Around one call of the game's deflate (sub_82CA7DB8 / sub_82C84238).
class Compression {
 public:
  Compression(const PPCContext& ctx, const uint8_t* base);
  ~Compression();
  Compression(const Compression&) = delete;
  Compression& operator=(const Compression&) = delete;

 private:
  bool on_ = false;
};

// Around one call of the race-time block store's page access (sub_828543D0) that brings a block in:
// the slot it takes, the written block in it packed again (sub_828542C0, timed by BlockPack) and the wanted block
// unpacked. Summed with the statements, game thread and others apart.
class BlockLoad {
 public:
  BlockLoad();
  ~BlockLoad();
  BlockLoad(const BlockLoad&) = delete;
  BlockLoad& operator=(const BlockLoad&) = delete;

 private:
  bool on_ = false;
};

// Around one call of the block store's packing of a block (sub_828542C0).
class BlockPack {
 public:
  BlockPack();
  ~BlockPack();
  BlockPack(const BlockPack&) = delete;
  BlockPack& operator=(const BlockPack&) = delete;

 private:
  bool on_ = false;
};

// The go-to-scene hook (the game thread): logs the statements since the last scene.
void OnScene(uint32_t scene);

// Logs the statements since the last summary under `head` and starts new sums (the one-off re-rate's
// statements on their own). Nothing when fm4_debug_sql_timing is off.
void Report(const char* head);

}  // namespace fm4::sql_probe
