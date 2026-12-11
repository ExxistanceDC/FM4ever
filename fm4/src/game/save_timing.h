// The profile save's timing line: in every build, the player's too, one
// line a save with its time by stage, the rows it holds and the thread it ran on:
//
//   [garage] profile save: total 578.5 ms (change log 0.0 ms, tables copied 43.1 ms, serialise 1.1 ms, deflate
//     525.0 ms, encrypt and sign 7.7 ms, file write 0.6 ms, rest 1.0 ms); 417 cars, 8119 parts, 9700 change-log rows
//     (counted in 5.0 ms, before the save); database 263220 bytes; on the game thread
//   (a big garage on the development PC: the guest's own deflate is most of it)
//
// A save is the game's sub_8242CBA8 (the database: the change log marked, the tables copied into a temporary
// database, that file deflated, encrypted and signed into the PlayerDatabase slot, the change log handed on), most
// often followed at once by sub_82435128 (the ForzaProfile property file, then the content package's commit): the two
// make one line. The stages are hooks around the guest functions that do them (save_timing_math.h names them); each
// moment of the save goes to the innermost stage running, and what no stage covers is "rest". The row counts are three
// SELECT COUNT()s on the game's connection just before the save (game\garage.cpp), outside the times above; the line
// says what they took.
// Observe only: the hooks read a clock around the original functions and never touch their registers or memory, so
// the saved bytes are the game's own (the development build's fm4_debug_save_check / fm4_debug_save_timing_off
// compare them on a test profile; two saves of the same data never match whole, as the security stream draws a new
// IV and padding for each, so the check compares the deflated plaintext and reseals each save from it).
#pragma once

#include <cstdint>

#include "game/save_timing_math.h"

namespace fm4::save_timing {

// A stage that runs inside a save on this thread (none open: nothing), for game\garage.cpp's hooks of the file
// stream. Counts the stream's writes too (kWrite).
class Scope {
 public:
  explicit Scope(Stage stage);
  ~Scope();
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;

 private:
  bool open_ = false;
};

// The database file's saved size (game\garage.cpp's file-stream close: the payload end of a PlayerDatabase slot).
void NoteDatabaseBytes(uint64_t bytes);

// The GPU command thread, at every swap (game\stutter_log.cpp): writes the line of a database save whose profile file
// part did not follow within half a second (a database saved on its own).
void FlushPending();

// Development-build test aid: fm4_debug_save_timing_off makes every timing hook pass straight through (no clock, no
// line), so two runs from the same profile - one with it, one without - compare the saved bytes
// (fm4_debug_save_check, game\garage.cpp). The end-user build: always false.
bool TimingOff();

}  // namespace fm4::save_timing
